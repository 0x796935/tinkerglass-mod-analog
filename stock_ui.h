/* stock_ui — DJI's UI while the radio is analog (stock_ui.c). */
#ifndef ANALOG_STOCK_UI_H
#define ANALOG_STOCK_UI_H

#include "tg.h"

/* After the build check; without it nothing here ever does anything. */
void stock_ui_start(const tg_host *host);
/* From the entry worker, every round: does the radio belong to the analog service? */
#define STOCK_UI_MESSAGE 160    /* bytes */
/* While analog: connecting, DJI's "Connecting to" line is about us; message, for its message box, "": none */
void stock_ui_set(int analog, int connecting, const char *message);
/* Any thread */
int stock_ui_analog(void);
/* UI thread: the row of the ANALOG tile in Select Aircraft, -1 without one */
void stock_ui_row(int row);
/* UI thread: a new ResourcesBitmap with the ANALOG tile's picture, or NULL */
void *stock_ui_icon(void);
/* aircraft_switch.c: an aircraft was chosen. 1 = the entry worker will see it */
int request_digital(void);

#endif
