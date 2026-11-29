/* Now playing: a phone's music over AirPlay (not mirroring). When a track starts, a card with its cover, title and
 * artist shows for a few seconds in the top right corner, over the menu or a game. Drawing thread only. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "stream/input.h"

/* The card, while a new track's is due. in_game: over a stream (higher up: no header there). visible false: the
 * track is noted but nothing drawn (popups off during games), so it doesn't pop up later over the menu. */
void nowplaying_draw_popup(bool in_game, bool visible, bool pinned);
/* The phone's remote from the controller while it plays music here: LT the previous track, RT the next, RS (the
 * right stick pressed in) play or pause. The card comes up to show it. True if one was used this frame. pinned
 * above: the card stays up (the stream menu open, its controls at hand). */
bool nowplaying_controls(const InputState *input);
