// SPDX-License-Identifier: AGPL-3.0-or-later
/* offset.c: the receiver's DC offset. Left in, it beats with the picture (fine ripples whose width
 * follows the brightness). radio.c switches the radio's own correction off, because that one follows
 * the signal's mean, which for FM video is not the offset, and put a new error of 10-40 % on
 * every millisecond. Without it the offset stays until the next tune or gain change. The measurement
 * here goes back to the radio (view.c), and what remains meanwhile is taken out of the phases. */
#ifndef ANALOG_OFFSET_H
#define ANALOG_OFFSET_H
#include <stdint.h>

#define OFFSET_BLOCK 15360              /* samples: 1 ms */

/* Corrects n phase bytes, and follows the offset on the way. d: the offset (I, Q) as a part of the
 * signal's amplitude. With `measure` 0 (no picture, so noise) it only corrects by what it knows. */
void offset_remove(uint8_t *ph, int n, int measure, float d[2]);
void offset_forget(void);
#endif
