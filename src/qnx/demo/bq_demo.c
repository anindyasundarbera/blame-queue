/*
 * bq-demo: a small real-time system with a priority inversion, for QNX 8.0.
 *
 *   ctrl   prio 30  periodic control loop (10 ms period, 4 ms deadline). Each
 *                   cycle it asks iosrv for a sensor read with MsgSend(), then
 *                   reports start/deadline/done to /dev/blame/mark.
 *   iosrv  prio 15  message-passing server. Each request costs 1 ms of CPU.
 *   hog    prio 20  "logger" that burns 8 ms of CPU every 100 ms, starting 2 ms
 *                   before one of ctrl's cycles.
 *
 * With priority inheritance OFF (iosrv's channel created with
 * _NTO_CHF_FIXED_PRIORITY), a request that arrives while hog is burning waits
 * behind hog, because iosrv runs at its own priority 15 < 20. ctrl misses its
 * deadline. With inheritance ON (the QNX default), iosrv runs at ctrl's
 * priority 30 while serving it, and no deadline is missed.
 *
 * All three are pinned to CPU 0 so the inversion happens on any machine.
 *
 *   bq-demo all --pi off|on [--seconds N]   start iosrv, hog and ctrl
 *   bq-demo iosrv --pi off|on | hog | ctrl [--seconds N]
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <devctl.h>
#include <sys/neutrino.h>

#include "bq/abi.h"

#define SRV_FILE    "/tmp/bq-demo.iosrv"
#define PERIOD_NS   10000000ULL   /* 10 ms */
#define DEADLINE_NS  4000000ULL   /*  4 ms */
#define CTRL_WORK_NS  300000ULL   /* 0.3 ms of ctrl's own work */
#define SRV_WORK_NS  1000000ULL   /*  1 ms per request */
#define HOG_BURN_NS  8000000ULL   /*  8 ms ... */
#define HOG_EVERY_NS 100000000ULL /* ... every 100 ms, */
#define HOG_LEAD_NS  2000000ULL   /* starting 2 ms before a ctrl cycle */

enum { PRIO_CTRL = 30, PRIO_HOG = 20, PRIO_SRV = 15 };

static uint64_t now_ns(clockid_t clk)
{
    struct timespec ts;
    clock_gettime(clk, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Burn CPU time, not wall time: if the thread is preempted, the work takes
 * longer in wall time, exactly as real work would. */
static void burn(uint64_t cpu_ns)
{
    uint64_t end = now_ns(CLOCK_THREAD_CPUTIME_ID) + cpu_ns;
    while (now_ns(CLOCK_THREAD_CPUTIME_ID) < end)
        ;
}

static void sleep_until(uint64_t t)
{
    struct timespec ts = {(time_t)(t / 1000000000ULL), (long)(t % 1000000000ULL)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR)
        ;
}

static void setup_thread(const char *name, int prio)
{
    /* Pin to CPU 0 so all three compete for one CPU. */
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)1) == -1)
        perror("ThreadCtl(RUNMASK)");
    struct sched_param sp = {.sched_priority = prio};
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc)
        fprintf(stderr, "%s: pthread_setschedparam: %s\n", name, strerror(rc));
    pthread_setname_np(pthread_self(), name);
}

/* ---- iosrv -------------------------------------------------------------- */

struct req { uint32_t type; uint32_t seq; };
struct rep { uint32_t seq; int32_t value; };

static int run_iosrv(int pi)
{
    setup_thread("iosrv", PRIO_SRV);
    unsigned flags = pi ? 0 : _NTO_CHF_FIXED_PRIORITY;
    int chid = ChannelCreate(flags);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    FILE *f = fopen(SRV_FILE ".tmp", "w");
    if (!f) {
        perror(SRV_FILE);
        return 1;
    }
    fprintf(f, "%d %d\n", (int)getpid(), chid);
    fclose(f);
    rename(SRV_FILE ".tmp", SRV_FILE);
    printf("iosrv: pid %d chid %d, priority inheritance %s\n", (int)getpid(), chid,
           pi ? "ON" : "OFF");
    fflush(stdout);

    for (;;) {
        struct req q;
        int rcvid = MsgReceive(chid, &q, sizeof(q), NULL);
        if (rcvid == -1) {
            perror("MsgReceive");
            return 1;
        }
        if (rcvid == 0)
            continue; /* pulse */
        burn(SRV_WORK_NS);
        struct rep r = {q.seq, 42};
        MsgReply(rcvid, EOK, &r, sizeof(r));
    }
}

/* ---- hog ------------------------------------------------------------------ */

static int run_hog(void)
{
    setup_thread("hog", PRIO_HOG);
    printf("hog: pid %d\n", (int)getpid());
    fflush(stdout);
    /* Both ctrl and hog schedule on a grid of CLOCK_MONOTONIC, so they line up
     * however the processes were started: a hog burst starts 2 ms before
     * every 100 ms boundary, where ctrl also starts a cycle. */
    uint64_t now = now_ns(CLOCK_MONOTONIC);
    uint64_t next = (now / HOG_EVERY_NS + 1) * HOG_EVERY_NS + HOG_EVERY_NS - HOG_LEAD_NS;
    for (;;) {
        sleep_until(next);
        burn(HOG_BURN_NS);
        next += HOG_EVERY_NS;
    }
    return 0;
}

/* ---- ctrl ----------------------------------------------------------------- */

static int connect_srv(void)
{
    for (int tries = 0; tries < 50; tries++) {
        FILE *f = fopen(SRV_FILE, "r");
        int pid, chid;
        if (f && fscanf(f, "%d %d", &pid, &chid) == 2) {
            fclose(f);
            int coid = ConnectAttach(ND_LOCAL_NODE, pid, chid, _NTO_SIDE_CHANNEL, 0);
            if (coid != -1)
                return coid;
        } else if (f) {
            fclose(f);
        }
        usleep(100000);
    }
    fprintf(stderr, "ctrl: cannot find iosrv (%s)\n", SRV_FILE);
    return -1;
}

static int run_ctrl(int seconds)
{
    setup_thread("ctrl", PRIO_CTRL);
    printf("ctrl: pid %d\n", (int)getpid());
    int coid = connect_srv();
    if (coid == -1)
        return 1;
    int mark = open(BQ_PATH_MARK, O_RDWR);
    if (mark == -1)
        fprintf(stderr, "ctrl: %s not available (%s); running without blame-resmgr\n",
                BQ_PATH_MARK, strerror(errno));

    unsigned cycles = (unsigned)((uint64_t)seconds * 1000000000ULL / PERIOD_NS);
    unsigned misses = 0;
    uint64_t worst = 0;
    uint64_t start = (now_ns(CLOCK_MONOTONIC) / PERIOD_NS + 2) * PERIOD_NS;
    for (unsigned c = 0; c < cycles; c++) {
        uint64_t t0 = start + (uint64_t)c * PERIOD_NS;
        sleep_until(t0);
        burn(CTRL_WORK_NS / 2);
        struct req q = {1, c};
        struct rep r;
        if (MsgSend(coid, &q, sizeof(q), &r, sizeof(r)) == -1) {
            perror("MsgSend");
            return 1;
        }
        burn(CTRL_WORK_NS / 2);
        uint64_t done = now_ns(CLOCK_MONOTONIC);
        uint64_t took = done - t0;
        if (took > worst)
            worst = took;
        int missed = took > DEADLINE_NS;
        misses += missed;
        if (mark != -1) {
            struct bq_mark_msg m = {.task_id = 1, .period_start_ns = t0,
                                    .deadline_ns = t0 + DEADLINE_NS, .done_ns = done};
            devctl(mark, DCMD_BLAME_MARK, &m, sizeof(m), NULL);
        }
        printf("ctrl cycle %4u: %6.3f ms%s\n", c, (double)took / 1e6,
               missed ? "   MISSED DEADLINE" : "");
    }
    printf("ctrl: %u cycles, %u missed, worst %.3f ms (deadline %.3f ms)\n", cycles,
           misses, (double)worst / 1e6, (double)DEADLINE_NS / 1e6);
    return misses ? 3 : 0;
}

/* ---- main ----------------------------------------------------------------- */

static int usage(void)
{
    fprintf(stderr, "usage: bq-demo all --pi off|on [--seconds N]\n"
                    "       bq-demo iosrv --pi off|on | hog | ctrl [--seconds N]\n");
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    const char *role = argv[1];
    int pi = -1, seconds = 5;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--pi") == 0 && i + 1 < argc) {
            pi = strcmp(argv[++i], "on") == 0;
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = atoi(argv[++i]);
        } else {
            return usage();
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (strcmp(role, "iosrv") == 0)
        return pi < 0 ? usage() : run_iosrv(pi);
    if (strcmp(role, "hog") == 0)
        return run_hog();
    if (strcmp(role, "ctrl") == 0)
        return run_ctrl(seconds);
    if (strcmp(role, "all") != 0 || pi < 0)
        return usage();

    unlink(SRV_FILE);
    pid_t srv = fork();
    if (srv == 0)
        _exit(run_iosrv(pi));
    pid_t hog = fork();
    if (hog == 0)
        _exit(run_hog());
    int rc = run_ctrl(seconds);
    kill(hog, SIGTERM);
    kill(srv, SIGTERM);
    waitpid(hog, NULL, 0);
    waitpid(srv, NULL, 0);
    unlink(SRV_FILE);
    return rc;
}
