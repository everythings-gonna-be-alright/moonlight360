/* A photo from a phone (AirPlay's photos), full screen over the menu: it fades in, the next one cross-fades over it,
 * and B or Back puts it away until the phone's next. Drawing thread only. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "stream/input.h"

/* A photo is showing (the phone sent one and neither it nor the controller has put it away). */
bool photoview_shown(void);
void photoview_update(const InputState *input);
void photoview_draw(uint32_t width, uint32_t height);
