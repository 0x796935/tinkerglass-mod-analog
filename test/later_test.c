// SPDX-License-Identifier: AGPL-3.0-or-later
#include "../view/later.h"
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static const char *text(const char *path) {
    static char b[600];
    FILE *f = fopen(path, "r");
    b[f ? fread(b, 1, sizeof b - 1, f) : 0] = 0;
    if (f) fclose(f);
    return b;
}

int main(int argc, char **argv) {
    char a[200], b[200], stuck[220];
    if (argc != 2) return 2;
    snprintf(a, sizeof a, "%s/status", argv[1]);
    snprintf(b, sizeof b, "%s/clock", argv[1]);
    snprintf(stuck, sizeof stuck, "%s.tmp", a);

    /* opening a pipe that nobody reads blocks, as flash does when it is busy */
    CHECK(mkfifo(stuck, 0600) == 0);
    CHECK(later_start() == 0);
    const double t0 = ms();
    CHECK(later(LATER_STATUS, a, "one\n") == 1);
    usleep(100000);
    const double t1 = ms();
    CHECK(later(LATER_STATUS, a, "two\n") == 0);        /* refused, not waited for */
    CHECK(later(LATER_CLOCK, b, "clock\n") == 1);
    CHECK(ms() - t1 < 50 && t1 - t0 < 1000);
    CHECK(access(b, F_OK) != 0);

    const int fd = open(stuck, O_RDONLY | O_NONBLOCK);  /* it goes on */
    later_stop();
    close(fd);
    CHECK(!strcmp(text(b), "clock\n"));                 /* written before the end */

    unlink(a); unlink(stuck);
    g_later.quit = 0;
    CHECK(later_start() == 0);
    CHECK(later(LATER_STATUS, a, "three\n") == 1);
    later_stop();
    CHECK(!strcmp(text(a), "three\n"));
    CHECK(access(stuck, F_OK) != 0);
    return fails != 0;
}
