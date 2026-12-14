// SPDX-License-Identifier: AGPL-3.0-or-later
/* The picture's settings from mod.json's config: the file the console and `tg config analog` write
 * (key=value, only the keys someone set). The viewer reads it at start and again every second. */
#ifndef ANALOG_SETTINGS_H
#define ANALOG_SETTINGS_H

#define SETTINGS_FILE "analog.conf"     /* in TG_PATH_CONFIG, as for every mod's config */

typedef struct {
    int wide;           /* bandwidth: 20 MHz instead of 10 */
    int shape_wide;     /* picture_shape: 16:9, the whole panel, instead of 4:3 */
    int combine;        /* antennas: 0 the best one, 1 the best two combined, 2 all four combined */
    int click_filter;   /* fm_cvbs_demod's CVBS_CLICK_*: off, single samples (despike), phase impulses */
    int channel_filter; /* four antennas: a low-pass on the combined I/Q before its phase (iqlp.h) */
    int steady_black;   /* each line takes the smoothed blanking level (fm_cvbs_demod's steady_black) */
    int temporal;       /* mix still parts of the picture with the frame before (field_calm) */
    int flywheel;       /* line and field flywheel (fm_cvbs_demod's flywheel) */
    int hold_lost;      /* lines with nothing of the picture left show the frame before's (field_calm) */
    int cp_offload;     /* four antennas: run MRC on Sparrow2 CP core (IQP_F_CP_OFFLOAD) */
    /* the reception HUD (hud.c), g3_analog_hud.h's G3H_* values */
    int hud_side, hud_vpos, hud_size;
} analog_settings_t;

/* Defaults for what the file does not say, or when there is no file */
void settings_read(const char *path, analog_settings_t *s);
void settings_apply(const analog_settings_t *s, int *despike, int *steady, int *calm, int *lowpass, int *flywheel, int *hold);
#endif
