/* record — the goggles' recorder while the radio is analog (record.c). */
#ifndef ANALOG_RECORD_H
#define ANALOG_RECORD_H

#include <stdint.h>

#include "tg.h"

void record_start(const tg_host *host);         /* after the build check */
int record_runs(void);                          /* any thread */
int record_press(int trigger, int long_press);  /* any thread, while analog; 0: not ours */
#define RECORD_BY_QUICK_BAR 1
/* Entry worker, every round: what runs when analog ends is stopped, and a recording of ours that is over gets its frame
 * times; `status`: analog.status while analog is on, else NULL */
void record_step(int analog, const char *status);

/* A press or the motors, as DJI numbers what triggers a recording: 1 start, 0 stop, -1 nothing */
int record_wanted(int trigger, int long_press, int running);

/* The time between a recording's frames: a whole number of camera fields (`field` s) that makes `frames` last `wall` s,
 * within the contract's slack (the start's and the stop's delay); 0 when too short or none does */
double record_period(double wall, unsigned frames, double field);

/* The recorder's frame rate wanted: 1 and `to` when it is to change. analog: 1 on with a known standard, -1 on but not
 * known yet, 0 off; NTSC's grid only while analog is on with NTSC, DJI's otherwise, and only while it is idle */
int record_rate(int analog, int pal, int idle, uint32_t num, uint32_t den, uint32_t *to_num, uint32_t *to_den);

#endif
