// SPDX-License-Identifier: AGPL-3.0-or-later
/* One lock for whoever changes analog.cmd or analog.conf: the UI, the channel list and the service. Without it the
 * service can take a command file away under a writer, and two writers of the conf lose one's change. */
#ifndef ANALOG_FILES_LOCK_H
#define ANALOG_FILES_LOCK_H
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* path: any file in the analog dir. The lock's fd (close it to let go), or -1 after half a second. */
static inline int files_lock(const char *path)
{
    char p[512];
    const char *slash = strrchr(path, '/');
    snprintf(p, sizeof p, "%.*s/files.lock", slash ? (int)(slash - path) : 1, slash ? path : ".");
    const int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    for (int i = 0; i < 50; i++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        usleep(10000);
    }
    close(fd);
    return -1;
}

/* A conf that could not be read may start empty only if there is none: else its other keys would be lost */
static inline int files_missing(const char *path) { return access(path, F_OK) != 0 && errno == ENOENT; }

/* There while an O4 aircraft is armed (entry.c): nobody takes the radio then */
#define FILES_FLYING "flying"

/* One whole line, or the file as it was: 0, -1 */
static inline int cmd_append(const char *path, const char *line)
{
    char b[128];
    const int n = snprintf(b, sizeof b, "%s\n", line);
    if (n <= 0 || n >= (int)sizeof b) return -1;
    const int lock = files_lock(path);
    if (lock < 0) return -1;
    const int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    struct stat st;
    int ok = fd >= 0 && fstat(fd, &st) == 0;
    if (ok && write(fd, b, (size_t)n) != n) {
        ok = 0;
        if (ftruncate(fd, st.st_size) != 0) unlink(path);       /* half a line would spoil the next one */
    }
    if (fd >= 0) close(fd);
    close(lock);
    return ok ? 0 : -1;
}
#endif
