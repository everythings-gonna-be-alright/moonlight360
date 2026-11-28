#include "stream/rumble.h"

#include <string.h>

typedef struct {
    uint16_t low, high;
} Speeds;

static struct {
    RumbleSet set;
    int limit;
    bool muted;
    unsigned passed, refusals, given_up;
    uint64_t passed_us;   /* when the limit last let a command through */
    int next;             /* the pad the limit serves first next time */
    struct {
        Speeds wanted, told;
        uint64_t asked_us;    /* when the host last asked anything of the pad */
        uint64_t tried_us;    /* when the pad was last told, or refused */
        bool pending;         /* wanted is still to be told it */
        int refused;          /* times it has refused that so far */
        bool unknown;         /* given up on: what it is doing may not be what it was last told */
        int repeats;          /* times left to tell it the same again */
    } pad[RUMBLE_PADS];
} r;

static bool same(Speeds a, Speeds b)
{
    return a.low == b.low && a.high == b.high;
}

static bool still(Speeds s)
{
    return !s.low && !s.high;
}

/* Tells the pad what is wanted of it, if that is still to be done. Returns whether the pad took it. */
static bool tell(int i, uint64_t now)
{
    if (!r.pad[i].pending)
        return false;
    const Speeds v = r.pad[i].wanted;
    const uint32_t result = r.set(i, v.low, v.high);
    r.pad[i].tried_us = now;
    if (result != RUMBLE_TOLD && result != RUMBLE_NO_PAD) {
        r.refusals++;
        if (++r.pad[i].refused > RUMBLE_RETRIES) {
            /* Given up on. What the pad does now may not be what was asked: the next thing asked of it is told
             * it even if it is the same again. */
            r.given_up++;
            r.pad[i].pending = false;
            r.pad[i].unknown = true;
            r.pad[i].refused = 0;
        }
        return false;   /* rumble_tick tries again, while it is pending */
    }
    r.pad[i].told = v;
    r.pad[i].pending = r.pad[i].unknown = false;
    r.pad[i].refused = 0;
    /* Told again shortly, unless there is no pad or each command is one too many (a limit). */
    r.pad[i].repeats = result == RUMBLE_TOLD && r.limit == RUMBLE_ALL ? RUMBLE_REPEATS : 0;
    r.passed++;
    return true;
}

static void want(int i, Speeds v)
{
    r.pad[i].wanted = v;
    r.pad[i].refused = 0;
    r.pad[i].pending = r.pad[i].unknown || !same(r.pad[i].told, v);
    if (r.pad[i].pending)
        r.pad[i].repeats = 0;
}

void rumble_init(RumbleSet set)
{
    memset(&r, 0, sizeof r);
    r.set = set;
    r.limit = RUMBLE_ALL;
}

unsigned rumble_passed(void)
{
    return r.passed;
}

unsigned rumble_refusals(void)
{
    return r.refusals;
}

unsigned rumble_given_up(void)
{
    return r.given_up;
}

void rumble_stop(uint64_t now)
{
    for (int i = 0; i < RUMBLE_PADS; i++) {
        want(i, (Speeds){ 0, 0 });
        tell(i, now);   /* a pad that refuses is told again by rumble_tick */
    }
}

void rumble_command(int i, uint16_t low, uint16_t high, uint64_t now)
{
    if (i < 0 || i >= RUMBLE_PADS || r.muted || r.limit == 0)
        return;
    want(i, (Speeds){ low, high });
    r.pad[i].asked_us = now;
    if (r.limit == RUMBLE_ALL)
        tell(i, now);   /* at once; under a limit rumble_tick passes it on when its turn comes */
}

void rumble_set_limit(int per_second, uint64_t now)
{
    const bool off = per_second == 0 && r.limit != 0;
    r.limit = per_second;
    if (off)
        rumble_stop(now);
}

void rumble_set_muted(bool muted, uint64_t now)
{
    const bool stop = muted && !r.muted;
    r.muted = muted;
    if (stop)
        rumble_stop(now);
}

unsigned rumble_tick(uint64_t now)
{
    unsigned timed_out = 0;
    for (int k = 0; k < RUMBLE_PADS; k++) {
        const int i = (r.next + k) % RUMBLE_PADS;
        if (!still(r.pad[i].wanted) && now - r.pad[i].asked_us > RUMBLE_TIMEOUT_US) {
            want(i, (Speeds){ 0, 0 });
            timed_out |= 1u << i;
        }
        if (!r.pad[i].pending) {
            /* Nothing new for it: the same once more, in case the pad missed it. */
            if (r.pad[i].repeats > 0 && now - r.pad[i].tried_us >= RUMBLE_REPEAT_US) {
                r.pad[i].repeats--;
                r.pad[i].tried_us = now;
                r.set(i, r.pad[i].told.low, r.pad[i].told.high);
            }
            continue;
        }
        if (r.pad[i].refused && now - r.pad[i].tried_us < ((uint64_t)RUMBLE_RETRY_US << (r.pad[i].refused - 1)))
            continue;
        /* A stop goes at once whatever the limit; anything else as often as the limit allows. */
        const bool stop = still(r.pad[i].wanted);
        if (!stop && r.limit > 0 && now - r.passed_us < 1000000ULL / (uint64_t)r.limit)
            continue;
        if (tell(i, now) && !stop && r.limit > 0) {
            r.passed_us = now;
            r.next = i + 1;
        }
    }
    return timed_out;
}
