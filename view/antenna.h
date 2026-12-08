// SPDX-License-Identifier: AGPL-3.0-or-later
/* The best of the four antennas. All four receivers run at once, on the same clock and with the same gain, so the
 * strongest has the least noise and changing over moves nothing in the picture. The hook decides every millisecond
 * (antenna_pick) from the receivers' own power meters and sends one; the program joins the pieces
 * (antenna_join). Freestanding: the hook has no C library. */
#ifndef ANALOG_ANTENNA_H
#define ANALOG_ANTENNA_H
#include <stdint.h>

#define ANTENNAS     4u
#define ANTENNA_STAY 5u         /* milliseconds before the next change */

typedef struct { uint32_t p[ANTENNAS]; uint32_t now, stay, started; } antenna_t;

/* x: the mean power of the last millisecond, 0 for a receiver that is off (24 bits at most). Over about 2 ms another
 * one has to be 1.5 dB better; 6 dB in this millisecond alone are a fade. */
static inline uint32_t antenna_pick(antenna_t *a, const uint32_t x[ANTENNAS])
{
    uint32_t best = 0u, peak = 0u;
    for (uint32_t i = 0; i < ANTENNAS; i++) {
        a->p[i] = (a->started && x[i]) ? (a->p[i] + x[i]) / 2u : x[i];
        if (a->p[i] > a->p[best]) best = i;
        if (x[i] > x[peak]) peak = i;
    }
    if (a->stay) a->stay--;
    uint32_t to = a->now;
    if (!a->p[best]) return to;                 /* all are off for a moment: nothing to go by */
    if (!a->started) to = best;
    else if (x[peak] / 4u > x[a->now]) to = peak;
    else if (!a->stay && a->p[best] * 5u > a->p[a->now] * 7u) to = best;
    if (a->started && to != a->now) a->stay = ANTENNA_STAY;
    a->started = 1u;
    return a->now = to;
}

/* The antennas see the carrier at different angles, and a step in the phase is a dot in the picture. Turns
 * everything after a change so that the phase goes on as it did before it. */
typedef struct { int ant; uint8_t turn, last, step; } antenna_join_t;

static inline void antenna_join(antenna_join_t *j, uint8_t *ph, int n, int ant, int unbroken)
{
    if (n < 2) return;
    if (unbroken && ant != j->ant) j->turn = (uint8_t)(j->last + j->step - ph[0]);
    j->ant = ant;
    if (j->turn) for (int i = 0; i < n; i++) ph[i] = (uint8_t)(ph[i] + j->turn);
    j->last = ph[n - 1];
    j->step = (uint8_t)(ph[n - 1] - ph[n - 2]);
}
#endif
