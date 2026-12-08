/* record — the goggles' recorder while the radio is analog (record.c). */
#ifndef ANALOG_RECORD_H
#define ANALOG_RECORD_H

#include "tg.h"

void record_start(const tg_host *host);         /* after the build check */
int record_runs(void);                          /* any thread */
int record_press(int trigger, int long_press);  /* any thread, while analog; 0: not ours */
#define RECORD_BY_QUICK_BAR 1
void record_step(int analog);                   /* entry worker: what runs when analog ends is stopped */

/* A press or the motors, as DJI numbers what triggers a recording: 1 start, 0 stop, -1 nothing */
int record_wanted(int trigger, int long_press, int running);

#endif
