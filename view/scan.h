// SPDX-License-Identifier: AGPL-3.0-or-later
/* scan.c: which analog channels are in use. First the level of every channel, then the strong ones are
 * decoded: only what has video lines is a hit (Wi-Fi is often the strongest signal in the band), and
 * the video's own levels tell the transmitter's frequency, so that its neighbours are not hits too. */
#ifndef ANALOG_SCAN_H
#define ANALOG_SCAN_H

#define SCAN_BANDS 11
extern const char SCAN_LETTER[SCAN_BANDS + 1];
extern const unsigned short SCAN_MHZ[SCAN_BANDS][8];

/* Writes the results (README.md, scan-results.txt) to `path` by rename. common: bands A B E F R only.
 * 0, -1 (no radio, or *stop became nonzero), or -2: the radio sent nothing (`scan` exits with SCAN_DEAF). */
#define SCAN_DEAF 4
int scan(const char *path, int common, const volatile int *stop);
#endif
