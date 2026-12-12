/*
 * hud_look — the reception HUD's five settings with a preview: a small copy of the goggles' screen, the 4:3 picture
 * in its middle and the HUD where it will be, at half size, with a close-up at actual size above; drawn by the same
 * renderer as the HUD itself (view/g3_analog_hud.h). Started from the Analog FPV page; a popup card, as the console.
 *
 * Up and Down pick a setting, Left and Right (or OK) change it, Back closes. Each change is saved at once, as the
 * console saves a live setting, and the HUD over the picture takes it within a second.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <stdio.h>
#include <string.h>

#include "tg_ui.h"
#include "tgc.h"
#include "view/g3_analog_hud.h"
#include "view/settings.h"

#define MOD "analog"
#define NKEYS 5
static const char *const KEYS[NKEYS] = { "hud_side", "hud_layout", "hud_font", "hud_size", "hud_color" };

/* the screen at half size, centred in the card (ui_internal.h: POP_X 340, POP_W 1240) */
#define SCALE 2
#define BOX_W (TG_UI_W / SCALE)
#define BOX_H (TG_UI_H / SCALE)
#define BOX_X (340 + (1240 - BOX_W) / 2)
#define BOX_Y 150
#define ROW_Y (BOX_Y + BOX_H + 16)
#define ROW_H 52
#define ROW_X (BOX_X - 20)
#define ROW_W (BOX_W + 40)

#define C_TEXT   0xffe8f1f1u
#define C_MUTED  0xffa3b5b7u
#define C_ACCENT 0xff5fd4c4u
#define C_SEL    0xff1a2f33u
#define C_SCREEN 0xff000000u
#define C_PIC    0xff26343au   /* where the analog picture is */
#define C_CARD   0xff0b1315u   /* the console's card (draw.c) */
#define C_EDGE   0xff1e3f3du
#define C_FAIL   0xffe5534bu

typedef struct {
    tgc_cfg_field f[NKEYS];
    char *opt[NKEYS][G3H_COL_COUNT];
    int nopt[NKEYS], cur[NKEYS];
} look_t;

static void load(look_t *l) {
    for (int i = 0; i < NKEYS; i++) {
        tgc_cfg_field *f = &l->f[i];
        if (!tgc_cfg_field_get(MOD, KEYS[i], f)) { snprintf(f->label, sizeof f->label, "%s", KEYS[i]); f->opts[0] = 0; }
        char value[TGC_CFG_VALUE] = "";
        tgc_cfg_get(MOD, KEYS[i], value, sizeof value);
        l->nopt[i] = l->cur[i] = 0;
        for (char *s = f->opts, *o; l->nopt[i] < G3H_COL_COUNT && (o = strsep(&s, "|"));) {
            if (!strcmp(o, value)) l->cur[i] = l->nopt[i];
            l->opt[i][l->nopt[i]++] = o;
        }
    }
}

/* the sprite at 1/SCALE, each output pixel the mean of SCALE x SCALE (premultiplied, so a plain mean), over the box */
static void blit_half(uint32_t *px, const g3h_cache_t *c) {
    for (int y = 0; y < c->main_h / SCALE; y++)
        for (int x = 0; x < c->main_w / SCALE; x++) {
            unsigned s[4] = { 0 };
            for (int k = 0; k < SCALE * SCALE; k++) {
                const uint32_t p = c->main_px[(size_t)(y * SCALE + k / SCALE) * c->main_w + x * SCALE + k % SCALE];
                for (int ch = 0; ch < 4; ch++) s[ch] += p >> (ch * 8) & 255u;
            }
            uint32_t *d = &px[(size_t)(BOX_Y + (c->main_y + y * SCALE) / SCALE) * TG_UI_W + BOX_X + (c->main_x + x * SCALE) / SCALE];
            const unsigned a = s[3] / (SCALE * SCALE), ia = 255u - a;
            uint32_t out = 0xff000000u;
            for (int ch = 0; ch < 3; ch++) {
                unsigned v = s[ch] / (SCALE * SCALE) + ((*d >> (ch * 8) & 255u) * ia + 127u) / 255u;
                out |= (v > 255u ? 255u : v) << (ch * 8);
            }
            *d = out;
        }
}

static g3h_cache_t g_cache;

static void draw(tg_ui *ui, const look_t *l, int sel, const char *note) {
    uint32_t *px = tg_ui_pixels(ui);
    memset(px, 0, (size_t)TG_UI_W * TG_UI_H * 4);
    tg_ui_rect(ui, 340, 70, 1240, 940, 40, C_CARD);
    tg_ui_outline(ui, 340, 70, 1240, 940, 40, 2, C_EDGE);
    tg_ui_text(ui, TG_FONT_STRONG, BOX_X, 92, "Reception HUD", C_TEXT);
    const char *hint = "UP DOWN  pick    LEFT RIGHT  change    BACK  close";
    if (note) hint = note;
    tg_ui_text(ui, TG_FONT_SMALL, BOX_X + BOX_W - tg_ui_text_width(ui, TG_FONT_SMALL, hint), 98, hint,
               note ? C_FAIL : C_MUTED);
    tg_ui_rect(ui, BOX_X - 2, BOX_Y - 2, BOX_W + 4, BOX_H + 4, 6, C_EDGE);
    tg_ui_rect(ui, BOX_X, BOX_Y, BOX_W, BOX_H, 0, C_SCREEN);
    tg_ui_rect(ui, BOX_X + 240 / SCALE, BOX_Y, 1440 / SCALE, BOX_H, 0, C_PIC);
    tg_ui_text(ui, TG_FONT_SMALL, BOX_X + 240 / SCALE + 24, BOX_Y + 14, "Close-up, and where it goes on the screen (half size)", C_MUTED);

    /* what the settings say now, with a good picture, so that every choice can be seen */
    analog_settings_t set;
    char conf[TGC_PATH_MAX];
    settings_read(tgc_join(conf, sizeof conf, TG_PATH_CONFIG, SETTINGS_FILE), &set);
    const g3h_params_t p = { .hud_side = set.hud_side, .hud_layout = set.hud_layout, .hud_font = set.hud_font,
                             .hud_size = set.hud_size, .hud_color = set.hud_color, .is_4_3 = 1,
                             .ant_sel = set.combine ? 5u : 0u, .band_idx = 4, .ch_idx = 4, .sig_db = -38,
                             .cvbs_ok = 1, .bars = 4, .bat_pct = -1 };
    g3h_update_cache(&g_cache, &p);
    /* a close-up at 1:1 in the picture's upper part (the place below it stays clear), and the screen at half size */
    if (g_cache.main_valid) {
        /* 396: the tallest sprite (Side middle, 376) at 1:1 with the blit's 20 of padding; the bar is centred above
         * the half-size copy's place */
        g3h_blit_preview_centered(&g_cache, px, TG_UI_W, BOX_X + 240 / SCALE, BOX_Y + 50, 1440 / SCALE, 396, 1.0f);
        blit_half(px, &g_cache);
    } else {
        const int w = tg_ui_text_width(ui, TG_FONT_BODY, "HUD off");
        tg_ui_text(ui, TG_FONT_BODY, BOX_X + (BOX_W - w) / 2, BOX_Y + 160, "HUD off", C_MUTED);
    }

    for (int i = 0; i < NKEYS; i++) {
        const int y = ROW_Y + i * ROW_H;
        if (i == sel) tg_ui_rect(ui, ROW_X, y, ROW_W, ROW_H - 4, 14, C_SEL);
        tg_ui_text(ui, TG_FONT_BODY, ROW_X + 24, y + 6, l->f[i].label, C_TEXT);
        char v[TGC_CFG_VALUE + 16];
        snprintf(v, sizeof v, i == sel ? "‹  %s  ›" : "%s", l->nopt[i] ? l->opt[i][l->cur[i]] : "?");
        tg_ui_text(ui, TG_FONT_STRONG, ROW_X + ROW_W - 24 - tg_ui_text_width(ui, TG_FONT_STRONG, v), y + 6, v,
                   i == sel ? C_ACCENT : C_MUTED);
    }
    tg_ui_present(ui);
}

int main(void) {
    tg_ui *ui = tg_ui_open_popup("hud_look");
    if (!ui) return 1;
    tg_ui_key_sounds(ui);
    look_t l;
    load(&l);
    int sel = 0;
    const char *note = NULL;
    for (;;) {
        draw(ui, &l, sel, note);
        note = NULL;
        const int key = tg_ui_key(ui, -1);
        if (key == TG_UI_BACK || key == TG_UI_EXIT) break;
        if (key == TG_UI_UP && sel > 0) sel--;
        if (key == TG_UI_DOWN && sel < NKEYS - 1) sel++;
        if ((key == TG_UI_LEFT || key == TG_UI_RIGHT || key == TG_UI_OK) && l.nopt[sel]) {
            const int n = l.nopt[sel];
            const int to = (l.cur[sel] + (key == TG_UI_LEFT ? n - 1 : 1)) % n;   /* round: Off is next to Right */
            const char *k = KEYS[sel], *v = l.opt[sel][to];
            /* shown only once stored: the preview draws from the file, the next key starts from what it holds */
            if (tgc_cfg_set(MOD, 1, &k, &v, NULL, NULL, 0) == 0) l.cur[sel] = to;
            else {
                tgc_log('E', "hud_look", "cannot save %s", k);
                note = "Not saved";
            }
        }
    }
    tg_ui_close(ui);
    return 0;
}
