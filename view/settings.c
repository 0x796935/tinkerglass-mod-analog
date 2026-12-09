// SPDX-License-Identifier: AGPL-3.0-or-later
#include "settings.h"
#include <stdio.h>
#include <string.h>

static int on(const char *v, int dflt) {
    return v[0] == '1' ? 1 : v[0] == '0' ? 0 : dflt;
}

void settings_read(const char *path, analog_settings_t *s) {
    s->wide = 1;
    s->combine = 2;
    s->click_filter = 1;
    s->temporal = 1;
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
        if (!strcmp(line, "click_filter")) s->click_filter = on(v, 1);
        if (!strcmp(line, "temporal_filter")) s->temporal = on(v, 1);
    }
    fclose(f);
}

void settings_apply(const analog_settings_t *s, int *despike, int *calm) {
    *despike = s->click_filter;
    __atomic_store_n(calm, s->temporal, __ATOMIC_RELAXED);
}
