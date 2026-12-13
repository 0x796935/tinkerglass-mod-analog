// gfsk.c with a pretended init and pins that are files.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../gen/tg_analog_contract.h"
static char g_reset[128], g_amp[128], g_sync[128];
#undef TG_GFSK_RESET
#undef TG_GFSK_AMPLIFIER
#undef TG_GFSK_SYNC
#define TG_GFSK_RESET g_reset
#define TG_GFSK_AMPLIFIER g_amp
#define TG_GFSK_SYNC g_sync
#define PROP_VALUE_MAX 92
int __system_property_set(const char *name, const char *value);
int __system_property_get(const char *name, char *value);
#include "../view/gfsk.c"

static int fails, g_running, g_stubborn, g_early;
static int g_takes, g_dying;    /* looks until init has reaped the agent */
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); fails++; } } while (0)

static void set_pin(const char *p, const char *v) { FILE *f = fopen(p, "w"); if (f) { fputs(v, f); fclose(f); } }
static char at(const char *p) { FILE *f = fopen(p, "r"); int c = f ? fgetc(f) : '?'; if (f) fclose(f); return (char)c; }
static int working(void) { return at(g_reset) == '1' && at(g_amp) == '0' && at(g_sync) == '1'; }

/* init and, at its start, the agent: it sets its pins itself */
int __system_property_set(const char *name, const char *value) {
    if (strcmp(name, "dji.gfsk_agent_service")) return -1;
    if (!strcmp(value, "1")) { if (!g_running) { set_pin(g_reset, "1"); set_pin(g_amp, "0"); set_pin(g_sync, "1"); } g_running = 1; }
    else if (!g_stubborn && !(g_dying = g_takes)) g_running = 0;
    return 0;
}
int __system_property_get(const char *name, char *value) {
    if (strcmp(name, "init.svc.dji_gfsk_agent")) return 0;
    if (g_running && !working()) g_early = 1;       /* touched under a live agent: its watchdog would undo it */
    strcpy(value, !g_running ? "stopped" : g_dying ? "stopping" : "running");
    if (g_dying && --g_dying == 0) g_running = 0;
    return (int)strlen(value);
}
static void fresh(void) { g_stubborn = g_early = g_running = g_takes = g_dying = 0; __system_property_set("dji.gfsk_agent_service", "1"); }

static void silent_once_the_agent_is_gone(void) {
    fresh();
    CHECK(gfsk_quiet() == 0);
    CHECK(!g_running && !g_early);
    CHECK(at(g_reset) == '0' && at(g_amp) == '1' && at(g_sync) == '0');
    CHECK(gfsk_quiet() == 0 && at(g_reset) == '0');         /* after a killed service: it already is */
}
static void waits_for_an_agent_still_stopping(void) {
    fresh();
    g_takes = 5;
    CHECK(gfsk_quiet() == 0);
    CHECK(!g_running && !g_early && at(g_reset) == '0');
}
static void back_with_the_agent(void) {
    fresh();
    gfsk_quiet();
    gfsk_back();
    CHECK(g_running && working());
    gfsk_back();
    CHECK(g_running && working());
}
static void left_alone_under_an_agent_that_stays(void) {
    fresh();
    g_stubborn = 1;
    CHECK(gfsk_quiet() < 0);
    CHECK(g_running && working() && !g_early);
}
static void back_when_a_pin_is_missing(void) {
    fresh();
    char was[128];
    strcpy(was, g_amp);
    strcpy(g_amp, "/nonexistent/value");
    g_running = 1;
    CHECK(gfsk_quiet() < 0);
    strcpy(g_amp, was);
    CHECK(g_running && at(g_reset) == '1');
}

int main(void) {
    char dir[] = "/tmp/tg-gfsk-XXXXXX", c[64];
    if (!freopen("/dev/null", "w", stderr) || !mkdtemp(dir)) return 1;
    snprintf(g_reset, sizeof g_reset, "%s/reset", dir);
    snprintf(g_amp, sizeof g_amp, "%s/amp", dir);
    snprintf(g_sync, sizeof g_sync, "%s/sync", dir);
    silent_once_the_agent_is_gone(); waits_for_an_agent_still_stopping(); back_with_the_agent(); left_alone_under_an_agent_that_stays(); back_when_a_pin_is_missing();
    snprintf(c, sizeof c, "rm -rf %s", dir);
    if (system(c) != 0) fails++;
    puts(fails ? "FAILED" : "ok");
    return fails != 0;
}
