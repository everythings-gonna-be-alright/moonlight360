/* The console, played by a PC (console.c): the calls the app's stream code makes to xsdk and the kernel, done with
 * pthreads and the heap, a sound device that plays in real time into a counter, and a controller the test drives.
 * The declarations are xsdk's own (third_party/xsdk/include): the app's code builds unchanged. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* What the stand-in saw. */
typedef struct {
    unsigned audio_frames;      /* sound frames the "speakers" took (256 samples each) */
    unsigned audio_loud_frames; /* of them, frames with sound in them */
    unsigned audio_silent;      /* frames the speakers came for and found nothing queued: the feeder was behind */
    unsigned pad_reads;         /* times the controller was read */
    unsigned rumble_commands;   /* times its motors were told something */
    uint16_t rumble_low, rumble_high;   /* what they are doing now */
} ConsoleSeen;

void console_seen(ConsoleSeen *seen);
/* Controller 1's state from now on: buttons (INPUT_GAMEPAD_ bits) and the left stick. Not connected until set. */
void console_pad(uint16_t buttons, int16_t lx, int16_t ly);
/* The console refuses the next n rumble commands, as it sometimes does. */
void console_refuse_rumble(int n);
