/* stream/rumble.c: what reaches a pad's motors, with a pad that can refuse and a clock the test moves. */
#include "stream/rumble.h"
#include "test.h"

enum { MS = 1000, BUSY = 170 };   /* ERROR_BUSY: the console's "not now" */

/* The pad: every call recorded; the next `refusals` calls are refused; `no_pad` says nothing is plugged in. */
static struct {
    int calls, refusals;
    bool no_pad;
    int last_pad;
    uint16_t low[RUMBLE_PADS], high[RUMBLE_PADS];   /* what each pad's motors are doing */
} pad;

static uint32_t set(int i, uint16_t low, uint16_t high)
{
    pad.calls++;
    pad.last_pad = i;
    if (pad.no_pad)
        return RUMBLE_NO_PAD;
    if (pad.refusals > 0) {
        pad.refusals--;
        return BUSY;
    }
    pad.low[i] = low;
    pad.high[i] = high;
    return RUMBLE_TOLD;
}

static void start(void)
{
    memset(&pad, 0, sizeof pad);
    rumble_init(set);
}

/* Time passing: a tick every 2 ms, as the input thread makes them. Returns the pads timed out on the way. */
static unsigned run(uint64_t from, uint64_t to)
{
    unsigned timed_out = 0;
    for (uint64_t t = from; t <= to; t += 2 * MS)
        timed_out |= rumble_tick(t);
    return timed_out;
}

int main(void)
{
    /* A command reaches its pad at once, and only that pad. */
    start();
    rumble_command(1, 300, 200, 1000 * MS);
    CHECK_INT(pad.low[1], 300);
    CHECK_INT(pad.high[1], 200);
    CHECK_INT(pad.low[0], 0);
    CHECK_INT(pad.calls, 1);
    CHECK_INT(rumble_passed(), 1);

    /* The same asked again isn't told again at once... */
    rumble_command(1, 300, 200, 1001 * MS);
    CHECK_INT(pad.calls, 1);
    /* ...but a burst's last state is told twice more, in case the pad missed it, and then no more. */
    run(1002 * MS, 2000 * MS);
    CHECK_INT(pad.calls, 1 + RUMBLE_REPEATS);
    CHECK_INT(rumble_passed(), 1);

    /* THE BUG: the game's "stop" refused by the console. It used to be lost and the pad shook on. */
    start();
    rumble_command(0, 40000, 0, 1000 * MS);
    pad.refusals = 3;
    rumble_command(0, 0, 0, 1100 * MS);
    CHECK_INT(pad.low[0], 40000);          /* refused: still shaking */
    run(1100 * MS, 1300 * MS);
    CHECK_INT(pad.low[0], 0);              /* tried again until it took */
    CHECK_INT(pad.refusals, 0);

    CHECK_INT(pad.calls, 1 + 1 + 3);   /* the first command, the stop, and the stop three times more */
    CHECK_INT(rumble_refusals(), 3);
    CHECK_INT(rumble_given_up(), 0);

    /* A refused command is tried again RUMBLE_RETRIES times and no more: a pad that keeps refusing isn't hammered. */
    start();
    pad.refusals = 1000000;
    rumble_command(0, 500, 0, 1000 * MS);
    run(1000 * MS, 5000 * MS);
    CHECK_INT(pad.calls, 1 + RUMBLE_RETRIES);
    CHECK_INT(rumble_given_up(), 1);
    /* The tries come 20, 40 and 80 ms apart: all done within 150 ms, none sooner than 20 ms after the last. */
    start();
    pad.refusals = 1000000;
    rumble_command(0, 500, 0, 1000 * MS);
    CHECK_INT(pad.calls, 1);
    run(1000 * MS, 1018 * MS);
    CHECK_INT(pad.calls, 1);
    run(1020 * MS, 1058 * MS);
    CHECK_INT(pad.calls, 2);
    run(1060 * MS, 1138 * MS);
    CHECK_INT(pad.calls, 3);
    run(1140 * MS, 1150 * MS);
    CHECK_INT(pad.calls, 4);

    /* A stop given up on leaves the pad shaking, and that is known: the next stop is tried afresh, though the pad
     * was "told" to stop already, and so is a command the same as the one before. */
    start();
    rumble_command(0, 40000, 0, 1000 * MS);
    pad.refusals = 1 + RUMBLE_RETRIES;
    rumble_command(0, 0, 0, 1100 * MS);
    run(1100 * MS, 2000 * MS);
    CHECK_INT(pad.low[0], 40000);                          /* given up: still shaking */
    CHECK_INT(rumble_given_up(), 1);
    rumble_set_muted(true, 3000 * MS);                     /* the stream menu opens */
    CHECK_INT(pad.low[0], 0);

    /* No pad plugged in: counted as told, with no second try and nothing repeated. */
    start();
    pad.no_pad = true;
    rumble_command(2, 500, 500, 1000 * MS);
    run(1000 * MS, 3000 * MS);
    CHECK_INT(pad.calls, 1);

    /* A pad the host goes quiet on is stopped after RUMBLE_TIMEOUT_US, and the caller hears which. */
    start();
    rumble_command(3, 20000, 20000, 1000 * MS);
    CHECK_INT(run(1000 * MS, 1000 * MS + RUMBLE_TIMEOUT_US - 100 * MS), 0);
    CHECK_INT(pad.low[3], 20000);
    CHECK_INT(run(1000 * MS + RUMBLE_TIMEOUT_US - 100 * MS, 1000 * MS + RUMBLE_TIMEOUT_US + 100 * MS), 1u << 3);
    CHECK_INT(pad.low[3], 0);
    CHECK_INT(pad.high[3], 0);
    /* A game that keeps talking keeps its rumble, however long. */
    start();
    for (uint64_t t = 1000 * MS; t < 1000 * MS + 3 * RUMBLE_TIMEOUT_US; t += 500 * MS) {
        rumble_command(0, (uint16_t)(1000 + t / (500 * MS) % 2), 0, t);
        CHECK_INT(run(t, t + 498 * MS), 0);
    }
    CHECK(pad.low[0] >= 1000);

    /* A menu takes the controller: the pads stop, and what the host sends meanwhile is dropped. */
    start();
    rumble_command(0, 30000, 30000, 1000 * MS);
    rumble_command(1, 30000, 0, 1000 * MS);
    rumble_set_muted(true, 1100 * MS);
    CHECK_INT(pad.low[0], 0);
    CHECK_INT(pad.high[0], 0);
    CHECK_INT(pad.low[1], 0);
    rumble_command(0, 30000, 30000, 1200 * MS);
    run(1200 * MS, 1400 * MS);
    CHECK_INT(pad.low[0], 0);
    /* The game has the controller again: its next command passes. */
    rumble_set_muted(false, 2000 * MS);
    CHECK_INT(pad.low[0], 0);              /* nothing is brought back from before */
    rumble_command(0, 111, 222, 2100 * MS);
    CHECK_INT(pad.low[0], 111);
    CHECK_INT(pad.high[0], 222);

    /* The setting off: nothing passes, and turning it off stops a pad that shakes. */
    start();
    rumble_command(0, 9000, 0, 1000 * MS);
    rumble_set_limit(0, 1100 * MS);
    CHECK_INT(pad.low[0], 0);
    rumble_command(0, 9000, 0, 1200 * MS);
    run(1200 * MS, 1500 * MS);
    CHECK_INT(pad.low[0], 0);

    /* A limit (Wi-Fi): the newest strengths, at most so many a second, and nothing told twice. */
    start();
    rumble_set_limit(2, 0);
    int before = pad.calls;
    for (uint64_t t = 10000 * MS; t < 11000 * MS; t += 10 * MS) {   /* a second of 100 commands */
        rumble_command(0, (uint16_t)(1 + (t / (10 * MS)) % 1000), 0, t);
        run(t, t + 8 * MS);
    }
    CHECK(pad.calls - before >= 2 && pad.calls - before <= 3);
    CHECK(pad.low[0] != 0);
    /* A stop doesn't wait for the limit. */
    before = pad.calls;
    rumble_stop(11001 * MS);
    CHECK_INT(pad.low[0], 0);
    run(11001 * MS, 12000 * MS);
    CHECK_INT(pad.calls - before, 1);

    /* A stop the console refuses is told again too. */
    start();
    rumble_command(0, 5000, 0, 1000 * MS);
    pad.refusals = 2;
    rumble_stop(1100 * MS);
    CHECK_INT(pad.low[0], 5000);
    run(1100 * MS, 1300 * MS);
    CHECK_INT(pad.low[0], 0);

    /* A pad number the console doesn't have is ignored. */
    start();
    rumble_command(7, 1, 1, 1000 * MS);
    rumble_command(-1, 1, 1, 1000 * MS);
    CHECK_INT(pad.calls, 0);
    return test_result();
}
