/*
 * The engage side's access to the stock subtitle engine of apl_meda_bdplay
 * (stock 1.82/1.85, used by the external_subtitles module, which includes this
 * header first, so its _GNU_SOURCE precedes every system header; static helpers of
 * that one unit):
 *
 *   - mem_read / mem_write_u32: bdplay's ENABLE_BD_SRT_TEXT cache (VA 0x43504)
 *     and its "ESL loaded" flag (0x434e8) through /proc/<pid>/mem;
 *   - PLAY_DAT: the 8-byte play-data record /tmp/apl_play3dlib_play_dat.dat, only
 *     read here (the native menu's choices, picker_prefs.h); its one Helper writer
 *     is bdplay's controller (hosts/bdplay/playdat.c);
 *   - evt_start / evt_reap and evt_load_argv: the vendor event 0xb233 posted
 *     with the stock /usr/dtvrec/bin/evtSend; bdplay then starts the SRT worker
 *     (0x18b84 checks the gate and the media type).
 *
 * No flash writes.
 */
#ifndef UB_SUBTITLES_ENGAGE_CORE_H
#define UB_SUBTITLES_ENGAGE_CORE_H
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include "platform/delivery/injector.h"
#include "platform/log/log.h"
#include "platform/os/sys.h"

#ifndef EVT_PATH
#define EVT_PATH "/usr/dtvrec/bin/evtSend"
#endif

#define GATE_ADDR   0x43504UL   /* 0x43504: ENABLE_BD_SRT_TEXT cache */
#define LOADED_ADDR 0x434e8UL   /* 0x434e8: ESL loaded */
#define PLAY_DAT    "/tmp/apl_play3dlib_play_dat.dat"

static int mem_read(int pid, unsigned long addr, void *buf, size_t len) {
    char path[32];
    int fd;
    ssize_t n;
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    n = pread(fd, buf, len, (off_t)addr);
    close(fd);
    return n == (ssize_t)len ? 0 : -1;
}

static int mem_write_u32(int pid, unsigned long addr, unsigned int v) {
    char path[32];
    int fd;
    ssize_t n;
    snprintf(path, sizeof path, "/proc/%d/mem", pid);
    fd = open(path, O_RDWR);
    if (fd < 0) return -1;
    n = pwrite(fd, &v, 4, (off_t)addr);
    close(fd);
    return n == 4 ? 0 : -1;
}

/* Start evtSend without waiting for it. */
static pid_t evt_start(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        if (ub_child_sanitize(7)) _exit(126);
        execve(argv[0], argv, NULL);
        _exit(127);
    }
    return p;
}

/* Nonblocking reap: 0 still running, 1 finished (*code is its exit status,
 * -1 if a signal ended it), -1 the child can no longer be reaped. */
static int evt_reap(pid_t p, int *code) {
    int st;
    pid_t r = waitpid(p, &st, WNOHANG);
    if (r == 0) return 0;
    if (r != p) return r < 0 && errno == EINTR ? 0 : -1;
    *code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    return 1;
}

/* 0xb233: start the SRT worker (sender 0xc352, ctl 0x3b, kind 1, type 1). */
static char *const evt_load_argv[] = {
    EVT_PATH, "0xc352", "0x44", "0xc44c", "0x1", "0x0", "0x1",
    "0x3b", "0xb233", NULL
};
#endif
