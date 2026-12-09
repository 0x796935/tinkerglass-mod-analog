// SPDX-License-Identifier: AGPL-3.0-or-later
/* The picture's settings from mod.json's config: the file the console and `tg config analog` write
 * (key=value, only the keys someone set). The viewer reads it at start and again every second. */
#ifndef ANALOG_SETTINGS_H
#define ANALOG_SETTINGS_H

#define SETTINGS_FILE "analog.conf"     /* in TG_PATH_CONFIG, as for every mod's config */

typedef struct {
    int wide;           /* bandwidth: 20 MHz instead of 10 */
    int combine;        /* antennas: the best two combined instead of the best one (at 20 MHz) */
    int click_filter;   /* replace single-sample clicks (fm_cvbs_demod's despike) */
    int temporal;       /* mix still parts of the picture with the frame before (field_calm) */
} analog_settings_t;

/* Defaults for what the file does not say, or when there is no file */
void settings_read(const char *path, analog_settings_t *s);
void settings_apply(const analog_settings_t *s, int *despike, int *calm);
#endif
