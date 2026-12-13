// SPDX-License-Identifier: AGPL-3.0-or-later
/* The reception HUD (view/hud.c): its settings, what it makes of the viewer's numbers, and the overlay frame file it
 * publishes: the sprite's rectangle, nothing for a frame without changes, a new file when it moves, none when off. */
#include "../view/settings.c"
#include "../view/hud.c"
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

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
static void still(hud_in_t *in) { *in = (hud_in_t){ .ants = 4, .channel = "R6" }; }

int main(void) {
    /* settings: Right and Medium without a file; labels as Settings writes them */
    analog_settings_t d = from("");
    CHECK(d.hud_side == G3H_SIDE_RIGHT && d.hud_size == G3H_SIZE_MEDIUM);
    analog_settings_t set = from("hud_side=Left\nhud_size=Extra large\n");
    CHECK(set.hud_side == G3H_SIDE_LEFT && set.hud_size == G3H_SIZE_XLARGE);
    CHECK(from("hud_side=Off\n").hud_side == G3H_SIDE_OFF);
    CHECK(from("hud_size=Huge\n").hud_size == G3H_SIZE_MEDIUM);       /* not an option: the default */

    /* the best one: it is lit beside its neighbour */
    const unsigned A2 = 1u << G3H_A2, A3 = 1u << G3H_A3, R0 = 1u << G3H_R0, R1 = 1u << G3H_R1;
    hud_shown_t shown = { 0 };
    g3h_params_t p;
    hud_in_t in = { .ants = 4, .bars_beside = 1, .video = 1, .sync = 95, .signal_db = -40, .channel = "B3" };
    hud_params(&in, &d, &shown, &p);
    CHECK(p.used == A2 && p.shown == (A2 | A3) && p.bars[G3H_A2] == 4 && p.bars[G3H_A3] == 0);
    CHECK(!strcmp(p.channel, "B3") && p.cvbs_ok == 1 && p.quality == 4 && p.is_4_3 == 1 && p.sig_db == -40);
    in.ants = 1; hud_params(&in, &d, &shown, &p);
    CHECK(p.used == R0 && p.shown == (R0 | R1));
    /* two combined: the pair that is, mixed too */
    in.ants = 1 | 8; hud_params(&in, &d, &shown, &p);
    CHECK(p.used == (R0 | A3) && p.shown == p.used);
    /* four: each one's own level, the strongest at the signal's */
    in = (hud_in_t){ .ants = 15, .four = 1, .power = { 0, 1, 100, 10 }, .bars_beside = 1, .video = 1, .sync = 95, .signal_db = -50, .channel = "R6" };
    hud_params(&in, &d, &shown, &p);
    CHECK(p.used == (A2 | A3 | R0 | R1) && p.shown == p.used);
    CHECK(p.bars[G3H_A2] == 4 && p.bars[G3H_A3] == 3 && p.bars[G3H_R1] == 2 && p.bars[G3H_R0] == 0);

    /* near the end of range: amber before the fields fail */
    in.signal_db = -74; hud_params(&in, &d, &shown, &p); CHECK(p.quality == 4);
    in.signal_db = -81; hud_params(&in, &d, &shown, &p); CHECK(p.quality == 2 && p.bars[G3H_A2] == 1);

    /* a wobble is no redraw */
    shown = (hud_shown_t){ 0 };
    in.signal_db = -40; hud_params(&in, &d, &shown, &p);
    in.signal_db = -41; hud_params(&in, &d, &shown, &p); CHECK(p.sig_db == -40);
    in.signal_db = -42; hud_params(&in, &d, &shown, &p); CHECK(p.sig_db == -42);
    /* the colour from sync; without a picture no level and no bars */
    in.sync = 75; hud_params(&in, &d, &shown, &p); CHECK(p.quality == 3);
    in.sync = 55; hud_params(&in, &d, &shown, &p); CHECK(p.quality == 2);
    in.sync = 10; hud_params(&in, &d, &shown, &p);               /* bad, but a picture: red, with its level */
    CHECK(p.cvbs_ok == 1 && p.quality == 1 && p.sig_db == -42 && p.bars[G3H_A2] == 4);
    in.video = 0; hud_params(&in, &d, &shown, &p);
    CHECK(p.cvbs_ok == 0 && p.sig_db == 0 && p.bars[G3H_A2] == 0);
    CHECK(g3h_accent_rgb(4, 0, 1) == 0xff5252u && g3h_accent_rgb(2, 1, 1) == 0xffbe3bu);

    /* every size and place: on the screen, inside the buffers, clear of the 4:3 picture and of DJI's readouts in the right
     * bar (the recording's line to y 450, the battery x 1636..1772 from y 970) */
    for (int beside = 0; beside < 2; beside++) for (int four = 0; four < 2; four++)
        for (int size = 0; size < G3H_SIZE_COUNT; size++) for (int side = G3H_SIDE_LEFT; side <= G3H_SIDE_RIGHT; side++) {
            in = (hud_in_t){ .ants = four ? 15 : 4, .four = four, .power = { 1, 1, 1, 1 }, .bars_beside = beside, .video = 1, .sync = 95, .signal_db = -40, .channel = "R8" };
            d.hud_side = side; d.hud_size = size;
            hud_params(&in, &d, &shown, &p);
            g3h_update_cache(&cache, &p);
            const int x0 = cache.main_x, y0 = cache.main_y, x1 = x0 + cache.main_w, y1 = y0 + cache.main_h;
            CHECK(cache.main_w * cache.main_h <= G3H_MAIN_CAP && x0 >= 0 && y0 >= 0 && x1 <= 1920 && y1 <= 1080);
            if (beside) CHECK(side == G3H_SIDE_LEFT ? x1 <= 240 : x0 >= 1680);
            if (side == G3H_SIDE_RIGHT) CHECK(y1 <= 970 && y0 > 450);
            /* without a picture: above the message "No video signal" (y 678), stroke and shadow included */
            in.video = 0; hud_params(&in, &d, &shown, &p); g3h_update_cache(&cache, &p);
            if (beside && side == G3H_SIDE_RIGHT) {
                int bot = -1;
                for (int y = 0; y < cache.main_h; y++)
                    for (int x = 0; x < cache.main_w; x++)
                        if (cache.main_px[y * cache.main_w + x] >> 24) bot = y;
                CHECK(cache.main_y == y0 && bot >= 0 && cache.main_y + bot < 678);
            }
        }
    d = from("");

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
    in = (hud_in_t){ .ants = 15, .four = 1, .power = { 1, 1, 1, 1 }, .bars_beside = 1, .video = 1, .sync = 95, .signal_db = -40, .channel = "B3" };
    hud_params(&in, &d, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1);
    tg_popup_hdr *h = out.map;
    CHECK(h && h->magic == TG_POPUP_MAGIC && h->w == 198 && h->h == 322 && h->x == 1701 && h->y == 455);
    CHECK(h->seq == 2 && h->dx0 == 0 && h->dy0 == 0 && h->dx1 == h->w && h->dy1 == h->h);
    const ino_t first = inode(out.path);
    CHECK(first != 0);
    unsigned opaque = 0;
    for (int i = 0; i < h->w * h->h; i++) opaque += tg_popup_pixels(h)[i] >> 24 != 0;
    CHECK(opaque > 1000);                                        /* something is drawn */

    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 0 && h->seq == 2);       /* the same: nothing published */

    in.channel = "B4"; hud_params(&in, &d, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1 && h->seq == 4);
    CHECK(h->dx1 > h->dx0 && (h->dx1 - h->dx0) * (h->dy1 - h->dy0) < h->w * h->h);   /* only the channel's part */
    CHECK(inode(out.path) == first);

    d.hud_size = G3H_SIZE_LARGE; hud_params(&in, &d, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1);
    CHECK(out.map->w == 218 && out.map->x == 1691);
    CHECK(inode(out.path) != first);                             /* a new file renamed into place */
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.new", out.path);
    CHECK(access(tmp, F_OK) != 0);

    d.hud_side = G3H_SIDE_OFF; hud_params(&in, &d, &shown, &p);
    g3h_update_cache(&cache, &p);
    CHECK(hud_publish(&out, &cache) == 1 && !out.map && access(out.path, F_OK) != 0);
    CHECK(hud_publish(&out, &cache) == 0);
    int stale = open(out.path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (stale >= 0) close(stale);
    CHECK(stale >= 0 && hud_publish(&out, &cache) == 1 && access(out.path, F_OK) != 0);

    rmdir(dir);

    /* a stop does not wait for the HUD's next look, 200 ms away */
    char run_dir[] = "/tmp/tg-hud-run-XXXXXX";
    if (!mkdtemp(run_dir)) abort();
    char disp_dir[300];
    snprintf(disp_dir, sizeof disp_dir, "%s/display", run_dir);
    if (mkdir(disp_dir, 0755) < 0 || setenv("TG_RUN_ROOT", run_dir, 1) < 0) abort();
    struct timespec a, b;
    R.lock = open("/dev/null", O_RDWR); R.sample = still; R.config = ""; R.quit = eventfd(0, 0);
    if (R.lock < 0 || R.quit < 0 || pthread_create(&R.th, NULL, run, NULL) != 0) {
        printf("FAIL %s:%d: setup failed\n", __FILE__, __LINE__);
        hud_stop();
        rmdir(disp_dir);
        rmdir(run_dir);
        return 1;
    }
    R.on = 1;
    usleep(50000);
    clock_gettime(CLOCK_MONOTONIC, &a); hud_stop(); clock_gettime(CLOCK_MONOTONIC, &b);
    CHECK((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 100);
    rmdir(disp_dir);
    rmdir(run_dir);

    if (fails) return 1;
    printf("hud: ok\n");
    return 0;
}
