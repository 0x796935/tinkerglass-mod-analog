/*
 * record — the goggles' recorder while the radio is analog (Goggles 3, fw 01.00.1600).
 *
 * DJI's media service encodes what the display shows (the display controller's write-back, 1080p at 30
 * frames a second) and writes the usual DJI_nnnn.MOV; it asks for no aircraft. Only the ways to it do: the
 * shortcut bar's Record (stock_ui.c) and the handler of the buttons, "sdr state is disconnected, override
 * this trigger". While analog, both lead here. The UI shows DJI's own REC sign with the time.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>

#include "record.h"
#include "stock_ui.h"

enum { BY_QUICK_BAR = RECORD_BY_QUICK_BAR, BY_TOOL_BAR, BY_DEBUG_UI, BY_RC, BY_MOTOR_UP, BY_MOTOR_OFF };
enum { IDLE = 1, STARTING, RECORDING, STOPPING };       /* media_rec_record_status_e */

static const tg_host *H;
static struct { void *(*get)(void); int (*start)(void *), (*stop)(void *), (*state)(void *); } R;
static volatile int g_ours;             /* started while analog */

int record_wanted(int trigger, int long_press, int running)
{
    if (long_press) return -1;          /* photo or video: there is only video */
    if (trigger == BY_MOTOR_UP || trigger == BY_MOTOR_OFF) return -1;   /* of no aircraft of ours */
    return !running;
}

static int state(void) { return R.get ? R.state(R.get()) : IDLE; }
int record_runs(void) { int s = state(); return s == STARTING || s == RECORDING; }

int record_press(int trigger, int long_press)
{
    if (!R.get || !stock_ui_analog()) return 0;
    int s = state(), want = s == STOPPING ? -1 : record_wanted(trigger, long_press, record_runs());
    if (want < 0) return 1;
    int r = want ? R.start(R.get()) : R.stop(R.get());
    if (r == 0) g_ours = want;
    TG_LOG(H, r ? TG_WARN : TG_INFO, "recording: %s (trigger %d, was %d): %d", want ? "start" : "stop", trigger, s, r);
    return 1;
}

/* GlassCoolie::handleRecordCaptureKeyEvent(bool, unsigned char) */
__attribute__((visibility("default")))
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger)
{
    static void (*real)(void *, _Bool, unsigned char);
    if (!real) real = (void (*)(void *, _Bool, unsigned char))dlsym(RTLD_NEXT, "_ZN11GlassCoolie27handleRecordCaptureKeyEventEbh");
    if (!record_press(trigger, long_press) && real) real(self, long_press, trigger);
}

void record_step(int analog)
{
    if (analog || !g_ours) return;
    g_ours = 0;
    if (record_runs()) TG_LOG(H, TG_INFO, "recording: stopped with analog: %d", R.stop(R.get()));
}

void record_start(const tg_host *host)
{
    H = host;
    void *get = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11getInstanceEv");
    *(void **)&R.start = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11startRecordEv");
    *(void **)&R.stop = dlsym(RTLD_DEFAULT, "_ZN13RecordManager10stopRecordEv");
    *(void **)&R.state = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11getRecStateEv");
    if (get && R.start && R.stop && R.state) *(void **)&R.get = get;
    else TG_LOG(H, TG_WARN, "no recording while analog: missing symbols");
}
