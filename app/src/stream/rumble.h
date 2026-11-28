/* What the host asks of the pads' motors, and what the pads are told: the logic alone, with the clock and the pad
 * passed in, so it runs the same in tests/ on a PC as on the console. input.c holds a lock around it and gives it
 * XamInputSetState.
 *
 * A pad was sometimes left shaking after the game had stopped asking (2026-11-28). The console refuses a command
 * now and then: in a test stream that day XamInputSetState turned down the first command and, when the stream menu
 * opened, the stop, and took each when asked again 21 ms later. Its result used to go unread, so a refused "stop"
 * was lost, and a host sends rumble only when it changes: the pad shook until the game's next change. So:
 *  - a command the console refuses is tried again, RUMBLE_RETRIES times at most (the user's limit, 2026-11-28);
 *  - the state a burst of commands ends on is told twice more, in case the pad itself missed it (not seen yet);
 *  - rumble stops when a menu takes the controller or the stream ends, and nothing is passed on meanwhile;
 *  - a pad the host has said nothing to for RUMBLE_TIMEOUT_US is stopped. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
    RUMBLE_PADS = 4,
    RUMBLE_ALL = -1,                    /* rumble_set_limit: every command at once */
    RUMBLE_TOLD = 0,                    /* RumbleSet's results: the pad took it, */
    RUMBLE_NO_PAD = 0x48F,              /* there is no pad (ERROR_DEVICE_NOT_CONNECTED); anything else: refused */
    RUMBLE_TIMEOUT_US = 10 * 1000000,   /* a steady rumble a game holds longer than this is cut short too */
    RUMBLE_RETRIES = 3,                 /* times a refused command is tried again, */
    RUMBLE_RETRY_US = 20000,            /* the first this long after, each next after twice as long (20, 40, 80 ms) */
    RUMBLE_REPEATS = 2,                 /* times a burst's last state is told again, */
    RUMBLE_REPEAT_US = 150000,          /* this far apart */
};

/* Tells a pad its motors' speeds. */
typedef uint32_t (*RumbleSet)(int pad, uint16_t low, uint16_t high);

/* Starts over: every pad still, no limit, not muted. */
void rumble_init(RumbleSet set);
/* The host's command for a pad. Dropped while muted or the limit is 0. */
void rumble_command(int pad, uint16_t low, uint16_t high, uint64_t now_us);
/* How commands reach the pads: RUMBLE_ALL, each as it comes; 0, none (pads are stopped); or at most that many a
 * second, the newest strengths, and nothing told twice (on Wi-Fi each command risks the console's network). */
void rumble_set_limit(int per_second, uint64_t now_us);
/* Muted: the controller isn't the game's (a menu over the stream, or no stream). Pads are stopped and the host's
 * commands dropped until it is unmuted. */
void rumble_set_muted(bool muted, uint64_t now_us);
/* Stops every pad. */
void rumble_stop(uint64_t now_us);
/* Every few milliseconds: refused commands again, the limit's next one, repeats, and the timeout. Returns the pads
 * (a bit each) it stopped for the host's silence, for the caller's log. */
unsigned rumble_tick(uint64_t now_us);
/* Commands that reached a pad since rumble_init, repeats left out. */
unsigned rumble_passed(void);
/* Times a pad refused a command since rumble_init, and commands given up on after RUMBLE_RETRIES more refusals. A
 * pad given up on may be doing something else than asked: whatever is asked of it next is told it, the same or not. */
unsigned rumble_refusals(void);
unsigned rumble_given_up(void);
