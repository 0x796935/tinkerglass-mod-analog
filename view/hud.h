// SPDX-License-Identifier: AGPL-3.0-or-later
/* The reception HUD over the picture: the antennas, bars, channel and level, drawn by AnalG3N's renderer
 * (g3_analog_hud.h) and shown by core.display as its overlay card (tg_popup.h frames in run/display/overlay, never a key
 * taken). A thread of its own at normal priority reads what the viewer knows five times a second, redraws only when
 * something shown changed and publishes only the pixels that did: nothing of it is on the decoder's or the scaler's way. */
#ifndef ANALOG_HUD_H
#define ANALOG_HUD_H

#include "g3_analog_hud.h"
#include "radio.h"
#include "settings.h"
#include "tg_popup.h"

/* what the viewer knows, every 200 ms */
typedef struct {
    unsigned ants;          /* the antennas in the picture now: the dump engine's mask bits R0 R1 A2 A3 */
    int four;               /* the running stream carries all four, whatever the settings say now */
    float power[4];         /* with four: each one's, any unit */
    int bars_beside;        /* the picture is 4:3, with black bars beside it */
    int video;              /* analog.status's: 0 when the goggles say "No video signal" */
    int sync;               /* % of the fields in sync */
    int signal_db;          /* as analog.status's signal_db: the strongest antenna's */
    const char *channel;    /* "B3" */
    int batt_pct;           /* 0..100 goggles battery from dji_sys log, or -1 if unavailable */
    int batt_charging;      /* 1 while charging */
} hud_in_t;

/* Reads the goggles' battery % and charging state from dji_sys' blackbox log tail (same source as tgd.c).
 * Returns 1 if found, 0 otherwise. */
int hud_battery_read(const char *path, int *soc, int *charging);

/* The gain a frame's peak was taken at, for its dB: the frame's own (radio.c moves it to the first samples at a new
 * gain, the radio's own fast changes included, so the first frame after one already has it), else the viewer's: a
 * recording carries none, nor a stream before its first gain. */
static inline int hud_peak_gain(int recording, int frame_gain, int viewer_gain) {
    return recording || frame_gain == RADIO_GAIN_NONE ? viewer_gain : frame_gain;
}

/* The renderer's parameters. `shown`: the levels on the screen in dB, the signal's and each antenna's, kept within 1 and
 * 2 dB (no redraw for every wobble). */
typedef struct { int db, ant[4]; } hud_shown_t;
void hud_params(const hud_in_t *in, const analog_settings_t *set, hud_shown_t *shown, g3h_params_t *out);

/* The frame file: a new file renamed over the old one when the HUD moves or changes its size, else only what changed.
 * Returns 1 published, 0 nothing changed, -1 the file could not be made; with the HUD off the file goes. */
typedef struct { char path[256]; tg_popup_hdr *map; size_t len; } hud_out_t;
int hud_publish(hud_out_t *o, const g3h_cache_t *c);

typedef void (*hud_sample_fn)(hud_in_t *in);
/* The thread takes the overlay's lock, waiting while another writer holds it. A frame a previous writer left (a
 * crash) goes then: only this one's can show. */
void hud_start(hud_sample_fn sample, const char *config);
void hud_stop(void);
#endif
