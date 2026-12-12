// SPDX-License-Identifier: AGPL-3.0-or-later
/* The reception HUD (view/hud.c): its settings, what it makes of the viewer's numbers, and the overlay frame file it
 * publishes: the sprite's rectangle, nothing for a frame without changes, a new file when it moves, none when off. */
#include "../view/settings.c"
#include "../view/hud.c"
#include <stdlib.h>
#include <sys/stat.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static analog_settings_t from(const char *text) {
    char path[] = "/tmp/tg-hud-XXXXXX";
    const int fd = mkstemp(path);
    if (write(fd, text, strlen(text)) != (ssize_t)strlen(text)) abort();
    close(fd);
    analog_settings_t s;
    settings_read(path, &s);
    unlink(path);
    return s;
}

static ino_t inode(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 ? st.st_ino : 0;
}

static g3h_cache_t cache;

int main(void) {
    /* settings: Right, Bottom bar, DJI italic, Medium, Signal without a file; labels as Settings writes them */
    analog_settings_t d = from("");
    CHECK(d.hud_side == G3H_SIDE_RIGHT && d.hud_layout == G3H_LAY_BAR && d.hud_font == G3H_FONT_DJI_ITALIC);
    CHECK(d.hud_size == G3H_SIZE_MEDIUM && d.hud_color == G3H_COL_AUTO);
    analog_settings_t s = from("hud_side=Left\nhud_layout=Side middle\nhud_font=Retro pixel\nhud_size=Extra large\nhud_color=Violet\n");
    CHECK(s.hud_side == G3H_SIDE_LEFT && s.hud_layout == G3H_LAY_SIDE_MID && s.hud_font == G3H_FONT_RETRO_PX);
    CHECK(s.hud_size == G3H_SIZE_XLARGE && s.hud_color == G3H_COL_VIOLET);
    CHECK(from("hud_side=Off\n").hud_side == G3H_SIDE_OFF);
    CHECK(from("hud_size=Huge\n").hud_size == G3H_SIZE_MEDIUM);       /* not an option: the default */

    /* the numbers: antennas, channel, bars from sync, the level within 1 dB */
    int shown = 0;
    g3h_params_t p;
    hud_in_t in = { .ant = 2, .combine = 0, .link = 1, .sync = 95, .signal_db = -40, .channel = "B3" };
    analog_settings_t four = from("");                           /* All four: what the stream does counts, not this */
    hud_params(&in, &four, &shown, &p);
    CHECK(p.ant_sel == 0 && p.auto_ant_idx == 0);               /* the best one; mask bit 2 is A2 */
    in.ant = 0; hud_params(&in, &four, &shown, &p);
    CHECK(p.auto_ant_idx == 2);                                  /* bit 0: R0 */
    in.combine = 1; hud_params(&in, &four, &shown, &p);
    CHECK(p.ant_sel == 5);                                       /* combined: MRC */
    CHECK(p.band_idx == 1 && p.ch_idx == 2 && p.cvbs_ok == 1 && p.bars == 4 && p.is_4_3 == 1 && p.bat_pct == -1);
    CHECK(p.sig_db == -40);
    in.signal_db = -41; hud_params(&in, &four, &shown, &p);
    CHECK(p.sig_db == -40);                                      /* 1 dB: no redraw */
    in.signal_db = -42; hud_params(&in, &four, &shown, &p);
    CHECK(p.sig_db == -42);
    in.sync = 75; hud_params(&in, &four, &shown, &p); CHECK(p.bars == 3);
    in.sync = 50; hud_params(&in, &four, &shown, &p); CHECK(p.bars == 2);
    in.sync = 10; hud_params(&in, &four, &shown, &p); CHECK(p.bars == 1);
    in.channel = "X8"; hud_params(&in, &four, &shown, &p);
    CHECK(p.band_idx == 6 && p.ch_idx == 7);
    in.channel = "D1"; hud_params(&in, &four, &shown, &p);
    CHECK(p.band_idx == 10 && p.ch_idx == 0);

    /* the gain a peak is reckoned at: the frame's, also on the first frame after the radio changed it itself (the
     * viewer's g_gain still has the old one then); a recording's and a stream's without one, the viewer's */
    CHECK(hud_peak_gain(0, 40, 40) == 40);
    CHECK(hud_peak_gain(0, 52, 40) == 52);                       /* the transition: the frame's new gain wins */
    CHECK(hud_peak_gain(1, 52, 40) == 40);                       /* a recording */
    CHECK(hud_peak_gain(0, RADIO_GAIN_NONE, 40) == 40);          /* no gain reached the samples yet */

    /* the frame file */
    char dir[] = "/tmp/tg-hud-out-XXXXXX";
    if (!mkdtemp(dir)) abort();
    hud_out_t out = { .map = NULL };
    snprintf(out.path, sizeof out.path, "%s/overlay", dir);
    in = (hud_in_t){ .ant = 2, .combine = 1, .link = 1, .sync = 95, .signal_db = -40, .channel = "B3" };
    hud_params(&in, &four, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1);
    tg_popup_hdr *h = out.map;
    /* Medium, bottom bar, right: 424 x 72, ending at x 1664 on the 4:3 picture, 36 px over the foot */
    CHECK(h && h->magic == TG_POPUP_MAGIC && h->w == 424 && h->h == 72 && h->x == 1664 - 424 && h->y == 1044 - 72);
    CHECK(h->seq == 2 && h->dx0 == 0 && h->dy0 == 0 && h->dx1 == h->w && h->dy1 == h->h);
    const ino_t first = inode(out.path);
    CHECK(first != 0);
    unsigned opaque = 0;
    for (int i = 0; i < h->w * h->h; i++) opaque += tg_popup_pixels(h)[i] >> 24 != 0;
    CHECK(opaque > 1000);                                        /* something is drawn */

    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 0 && h->seq == 2);       /* the same: nothing published */

    in.channel = "B4"; hud_params(&in, &four, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1 && h->seq == 4);
    CHECK(h->dx1 > h->dx0 && (h->dx1 - h->dx0) * (h->dy1 - h->dy0) < h->w * h->h);   /* only the channel's part */
    CHECK(inode(out.path) == first);

    four.hud_size = G3H_SIZE_LARGE; hud_params(&in, &four, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1);
    CHECK(out.map->w == 500 && out.map->h == 85 && out.map->x == 1664 - 500);
    CHECK(inode(out.path) != first);                             /* a new file renamed into place */
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.new", out.path);
    CHECK(access(tmp, F_OK) != 0);

    four.hud_side = G3H_SIDE_OFF; hud_params(&in, &four, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1 && !out.map && access(out.path, F_OK) != 0);
    CHECK(hud_publish(&out, &cache) == 0);

    /* without a picture every fixed colour turns red, Signal too; with one the colour stays */
    CHECK(g3h_accent_rgb(G3H_COL_VIOLET, 0, 0, 1) == 0xff6464u && g3h_accent_rgb(G3H_COL_WHITE, 0, 0, 1) == 0xff6464u);
    CHECK(g3h_accent_rgb(G3H_COL_VIOLET, 4, 1, 1) == g3h_color_swatch(G3H_COL_VIOLET));
    CHECK(g3h_accent_rgb(G3H_COL_AUTO, 0, 0, 1) == 0xff5252u);
    rmdir(dir);

    if (fails) return 1;
    printf("hud: ok\n");
    return 0;
}
