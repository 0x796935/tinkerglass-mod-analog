// SPDX-License-Identifier: AGPL-3.0-or-later
#include "settings.h"
#include <stdio.h>
#include <string.h>

static int on(const char *v, int dflt) {
    return v[0] == '1' ? 1 : v[0] == '0' ? 0 : dflt;
}

/* click_filter's 0 and 1 from before it got a third choice: the default, as Settings shows them (tgc_cfg_get) */
static int click_choice(const char *v, int dflt) {
    if (!strncmp(v, "Off", 3)) return 0;
    if (!strncmp(v, "Single", 6)) return 1;
    if (!strncmp(v, "Phase", 5)) return 2;
    return dflt;
}
/* an enum's label (mod.json's options, in G3H_* order) as its index; anything else keeps the default */
static int choice(const char *v, const char *const *labels, int dflt) {
    for (int i = 0; labels[i]; i++) if (!strcmp(v, labels[i])) return i;
    return dflt;
}
static const char *const HUD_SIDE[] = { "Off", "Right", "Left", NULL };
static const char *const HUD_LAYOUT[] = { "Bottom bar", "Side middle", NULL };
static const char *const HUD_FONT[] = { "DJI italic", "Clean sans", "Tactical", "Retro pixel", NULL };
static const char *const HUD_SIZE[] = { "Small", "Medium", "Large", "Extra large", NULL };
static const char *const HUD_COLOR[] = { "Signal", "White", "Emerald", "Cyan", "Amber", "Night green", "Crimson", "Violet", NULL };

void settings_read(const char *path, analog_settings_t *s) {
    s->wide = 1;
    s->combine = 2;
    s->click_filter = 2;
    s->temporal = 1;
    s->channel_filter = 1;
    s->steady_black = 1;
    s->flywheel = 1;
    s->hold_lost = 1;
    s->hud_side = 1;                    /* Right */
    s->hud_layout = s->hud_font = s->hud_color = 0;
    s->hud_size = 1;                    /* Medium */
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "bandwidth")) s->wide = !strncmp(v, "20", 2) ? 1 : !strncmp(v, "10", 2) ? 0 : s->wide;
        if (!strcmp(line, "antennas"))
            s->combine = !strncmp(v, "All", 3) ? 2 : !strncmp(v, "Two", 3) ? 1 : !strncmp(v, "Best", 4) ? 0 : s->combine;
        if (!strcmp(line, "click_filter")) s->click_filter = click_choice(v, 2);
        if (!strcmp(line, "channel_filter")) s->channel_filter = on(v, 1);
        if (!strcmp(line, "steady_black")) s->steady_black = on(v, 1);
        if (!strcmp(line, "sync_flywheel")) s->flywheel = on(v, 1);
        if (!strcmp(line, "hold_lost_lines")) s->hold_lost = on(v, 1);
        if (!strcmp(line, "temporal_filter")) s->temporal = on(v, 1);
        if (!strcmp(line, "hud_side")) s->hud_side = choice(v, HUD_SIDE, 1);
        if (!strcmp(line, "hud_layout")) s->hud_layout = choice(v, HUD_LAYOUT, 0);
        if (!strcmp(line, "hud_font")) s->hud_font = choice(v, HUD_FONT, 0);
        if (!strcmp(line, "hud_size")) s->hud_size = choice(v, HUD_SIZE, 1);
        if (!strcmp(line, "hud_color")) s->hud_color = choice(v, HUD_COLOR, 0);
    }
    fclose(f);
}

void settings_apply(const analog_settings_t *s, int *despike, int *steady, int *calm, int *lowpass, int *flywheel, int *hold) {
    *despike = s->click_filter;
    *steady = s->steady_black;
    *flywheel = s->flywheel;
    __atomic_store_n(hold, s->hold_lost, __ATOMIC_RELAXED);
    __atomic_store_n(lowpass, s->channel_filter, __ATOMIC_RELAXED);
    __atomic_store_n(calm, s->temporal, __ATOMIC_RELAXED);
}
