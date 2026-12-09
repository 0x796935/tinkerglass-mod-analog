/*
 * Host test for the analog entry logic (entry.c, no device): the decision
 * table over text buffers, exactly as the worker reads the files.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

#define TG_ANALOG_TEST 1
#include "../entry.c"
#include "../record.c"
#include "../playback.c"
#include "../see_through.c"
static int fake_analog = 1;
int stock_ui_analog(void) { return fake_analog; }
int stock_ui_flying(void) { return 0; }
void stock_ui_set(int analog, int connecting, const char *message) { (void)analog; (void)connecting; (void)message; }

static int fails;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } \
} while (0)

static int fake_run_path(int kind, const char *mod, char *out, int n) {
    return kind == TG_PATH_KIND_RUN && !mod ? snprintf(out, (size_t)n, "/run/test") : -1;
}

static int logged;
static void count_log(char level, const char *mod, const char *fmt, ...) { (void)level; (void)mod; (void)fmt; logged++; }

int main(void)
{
    char log_path[128];
    service_output_path(&(tg_host){ .path = fake_run_path }, "/data/test", log_path, sizeof log_path);
    CHECK(!strcmp(log_path, "/run/test/service.log"), "service output belongs to the session");
    /* ---- freshness: analog-enter qualifies the command ---- */
    CHECK(test_decide("", 0, 0) == E_SEARCH, "fresh, nothing remembered: search");
    CHECK(test_decide("", 0, ENTER_FRESH_MS) == E_SEARCH, "exactly 5 s is still fresh");
    CHECK(test_decide("", 0, ENTER_FRESH_MS + 1) == E_NOTHING, "stale: ignored");
    CHECK(test_decide("", 0, -1) == E_NOTHING, "missing: ignored");

    /* ---- armed always refuses ---- */
    CHECK(test_decide("locked=1\nband=R\n", 1, 0) == E_NOTHING, "armed refuses");
    CHECK(test_decide("", 1, 0) == E_NOTHING, "armed refuses even on air");

    /* ---- the entry table (the status carries no mode; the conf is it) ---- */
    CHECK(test_decide("locked=1\nband=R\nchannel=4\nfreq_mhz=5806\n", 0, 0) == E_TUNE,
          "remembered, digital: tune at once");
    CHECK(test_decide("mode=1\nband=R\nchannel=4\nfreq_mhz=5806\n", 0, 0) == E_LIST,
          "conf says analog: the list, no retune");
    CHECK(test_decide("mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n", 0, 0) == E_LIST,
          "analog with a picture: still the list, no retune");
    CHECK(test_decide("", 0, 0) == E_SEARCH,
          "a link without any conf is still nothing remembered");
    CHECK(test_decide("locked=0\nmode=0\n", 0, 0) == E_SEARCH,
          "nothing remembered: search + the list");

    /* ---- the tune command (ch is 1-based on the wire) ---- */
    char cmd[64];
    test_tune_cmd(cmd, sizeof cmd, "locked=1\nband=R\nchannel=4\nfreq_mhz=5806\n");
    CHECK(!strcmp(cmd, "set-mode analog band R ch 5 freq 5806"), "tune command format");
    test_tune_cmd(cmd, sizeof cmd, "locked=1\n");
    CHECK(!strcmp(cmd, "set-mode analog band R ch 1 freq 0"),
          "a conf without a channel still tunes something sane");

    /* ---- starting the radio's service ---- */
#define ON "mode=1\nlocked=1\nband=R\nchannel=4\nfreq_mhz=5806\n"
#define TUNE "set-mode analog band R ch 5 freq 5806\n"
    CHECK(test_service("", 0, 0, ON) == S_NOTHING, "nothing asked, radio stock: no service");
    CHECK(test_service(TUNE, 0, 0, "") == S_START, "a command starts it");
    CHECK(test_service("search all\n", 0, 0, "") == S_START, "a search starts it");
    CHECK(test_service(TUNE "set-mode digital\n", 0, 0, ON) == S_DROP, "digital while digital: nothing to start");
    CHECK(test_service("set-mode digital\n" TUNE, 0, 0, ON) == S_START, "the last command counts");
    CHECK(test_service("set-mode digital\n", 1, 0, "") == S_START, "digital, but the radio is still ours");
    CHECK(test_service("", 1, 0, ON) == S_RESUME, "killed while analog: on again");
    CHECK(test_service("", 1, 0, "mode=0\nlocked=1\n") == S_START, "killed on the way out: put the radio back");
    CHECK(test_service("", 1, 1, "mode=0\n") == S_NOTHING && test_service(TUNE, 1, 1, ON) == S_DROP, "not while an O4 aircraft flies with it");

    CHECK(test_works("state=viewing\nlink=0\n") && test_works("state=searched\n"), "a picture or a search: earlier starts don't count");
    CHECK(!test_works("state=starting\n") && !test_works("state=digital\n") && !test_works(""), "anything else does not prove that it works");

    /* ---- is an O4 aircraft flying ---- */
    int64_t until = 0;
    CHECK(!stock_ui_is_flying(0, 0, 1000, &until) && !stock_ui_is_flying(0, 1, 1000, &until), "no aircraft, whatever its last motors: free");
    CHECK(!stock_ui_is_flying(1, 0, 2000, &until) && stock_ui_is_flying(1, 1, 3000, &until), "connected: the motors decide");
    CHECK(stock_ui_is_flying(0, 1, 4000, &until) && stock_ui_is_flying(0, 0, 12999, &until), "a gap in the link changes nothing");
    CHECK(!stock_ui_is_flying(0, 1, 13000, &until), "a lost aircraft does not block for good");
    CHECK(stock_ui_is_flying(1, 1, 20000, &until) && !stock_ui_is_flying(1, 0, 20250, &until), "disarmed: free at once");

    /* ---- the conf: all or nothing ---- */
    char dir[] = "/tmp/tg-entry-XXXXXX", path[64], text[9000];
    CHECK(mkdtemp(dir) != NULL, "a directory");
    snprintf(path, sizeof path, "%s/analog.conf", dir);
    FILE *f = fopen(path, "w");
    fputs("mode=0\ntheme=Ember\n", f); fclose(f);
    CHECK(test_set_mode(path, "1") == 0, "mode set");
    f = fopen(path, "r"); text[fread(text, 1, sizeof text - 1, f)] = 0; fclose(f);
    CHECK(!strcmp(text, "mode=1\ntheme=Ember\n"), "and the rest kept");
    f = fopen(path, "w"); fputs("mode=0\n", f); for (int i = 0; i < 9000; i++) fputc('x', f); fclose(f);
    CHECK(test_set_mode(path, "1") != 0, "more than fits: refused");
    f = fopen(path, "r"); const size_t kept = fread(text, 1, sizeof text - 1, f); fclose(f);
    CHECK(kept == sizeof text - 1 && !memcmp(text, "mode=0\nxxx", 10), "and the file left alone");
    unlink(path);
    snprintf(path, sizeof path, "%s/files.lock", dir); unlink(path); rmdir(dir);

    /* ---- a video from the Album ---- */
    int held = 0;
    CHECK(playback_decide(SCENE_PLAY, 1, 0, &held) && !held && playback_decide(SCENE_PLAY, 2, 0, &held), "digital: as stock");
    CHECK(!playback_decide(SCENE_PLAY, 1, 1, &held) && held, "analog: the radio keeps its power, the picture pauses");
    CHECK(!playback_decide(SCENE_PLAY, 2, 1, &held) && !held, "and goes on after the video");
    playback_decide(SCENE_PLAY, 1, 1, &held);
    CHECK(!playback_decide(SCENE_PLAY, 2, 0, &held) && !held, "no end without a begin, even if analog ended meanwhile");
    playback_decide(SCENE_PLAY, 1, 0, &held);
    CHECK(playback_decide(SCENE_PLAY, 2, 1, &held), "an end the system waits for, even if analog began meanwhile");
    CHECK(playback_decide(SCENE_PLAY + 1, 1, 1, &held) && !held, "other scenes pass");

    /* ---- DJI's tap for the camera view ---- */
    _ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv(NULL);
    CHECK(!dropped("x"), "before the build check every tap passes");
    see_through_start(&(tg_host){ .log = count_log });
    logged = 0;
    _ZN16VirtualLvManager32triggerVirtualToggleRequestByIMUEv(NULL);
    _ZN10VstManager29triggerNormalVstToggleRequestEv(NULL);
    CHECK(logged == 2, "analog: both taps are ignored, and said so");
    fake_analog = 0;
    CHECK(!dropped("x") && logged == 2, "digital: as stock");
    fake_analog = 1;

    /* ---- the record button ---- */
    CHECK(record_wanted(BY_QUICK_BAR, 0, 0) == 1 && record_wanted(BY_QUICK_BAR, 0, 1) == 0, "a press starts, the next one stops");
    CHECK(record_wanted(BY_RC, 0, 0) == 1, "the remote's button too");
    CHECK(record_wanted(BY_QUICK_BAR, 1, 0) == -1, "a long press (photo or video) does nothing");
    CHECK(record_wanted(BY_MOTOR_UP, 0, 0) == -1 && record_wanted(BY_MOTOR_OFF, 0, 1) == -1, "no aircraft's motors");

    /* ---- what the message box says ---- */
    char msg[STOCK_UI_MESSAGE];
    test_no_signal("state=viewing\nvideo=0\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!strcmp(msg, "No video signal on R6 (5843 MHz). Check the video transmitter or select another channel in More > Analog Channel"), "no signal: says where");
    test_no_signal("state=viewing\nvideo=1\nchannel=R6\nfreq_mhz=5843\n", msg, sizeof msg);
    CHECK(!msg[0], "a picture: says nothing");
    test_no_signal("state=paused\nvideo=0\n", msg, sizeof msg);
    CHECK(!msg[0], "the list is open: says nothing");
    test_no_signal("state=starting\n", msg, sizeof msg);
    CHECK(!msg[0], "starting: says nothing");

    if (fails) { printf("%d FAILURE(S)\n", fails); return 1; }
    printf("entry_test: OK (freshness + armed + the entry table + tune)\n");
    return 0;
}
