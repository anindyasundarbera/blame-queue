/*
 * The devctl() interface of blame-resmgr. Shared by the resource manager, the
 * `blame` CLI and any program that wants to ask "why was I late?".
 *
 *   /dev/blame/ctl   mode 0660 root:<blamers>   WHY, STATS, SET_WINDOW, read() dump
 *   /dev/blame/mark  mode 0666                  MARK (any task may report its deadline)
 *
 * All structures are fixed-size and use fixed-width types so that 32- and
 * 64-bit clients agree. The same buffer carries the request in and the reply
 * out (devctl() is bidirectional).
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BQ_ABI_H
#define BQ_ABI_H

#include <stdint.h>

#define BQ_PATH_CTL  "/dev/blame/ctl"
#define BQ_PATH_MARK "/dev/blame/mark"

#define BQ_ABI_NAME_MAX 32
#define BQ_ABI_TEXT_MAX 3072

/* bq_why_req.flags */
#define BQ_WHY_LAST_MISS 0x1u  /* use the window of the victim's last missed deadline */
#define BQ_WHY_JSON      0x2u  /* reply text is JSON instead of the readable chain   */

struct bq_why_req {
    int32_t  pid;              /* victim, or 0 to look up by name           */
    int32_t  tid;              /* 0 = first thread of pid                    */
    char     name[BQ_ABI_NAME_MAX];
    uint64_t t0_ns, t1_ns;     /* window; ignored with BQ_WHY_LAST_MISS      */
    uint32_t flags;
    uint32_t _pad;
};

struct bq_why_reply {
    int32_t  victim_pid, victim_tid;
    int32_t  culprit_pid, culprit_tid;   /* -1 if none */
    int32_t  share_pct;
    int32_t  confidence_high;
    uint64_t t0_ns, t1_ns;
    uint64_t late_ns, delay_ns, unexplained_ns, lost_ns;
    char     text[BQ_ABI_TEXT_MAX];      /* rendered chain or JSON, NUL-terminated */
};

union bq_why_msg {
    struct bq_why_req   req;
    struct bq_why_reply rep;
};

struct bq_stats_req {
    int32_t  pid, tid;
    char     name[BQ_ABI_NAME_MAX];
    uint64_t t0_ns, t1_ns;     /* 0,0 = everything still in the ring */
};

#define BQ_ABI_NSTATES 8      /* indexes match bq_state in core.h */

struct bq_stats_reply {
    int32_t  pid, tid;
    uint64_t t0_ns, t1_ns;
    uint64_t ns[BQ_ABI_NSTATES];
    uint64_t lost_ns;
};

union bq_stats_msg {
    struct bq_stats_req   req;
    struct bq_stats_reply rep;
};

struct bq_window_msg {
    uint32_t ring_seconds;     /* how much trace history to keep (1..600) */
    uint32_t _pad;
};

/* Sent by a real-time task at the end of each cycle (or only on a miss). The
 * resource manager takes the caller's pid/tid from the kernel, not from here,
 * so a task can only report its own deadlines. Times are CLOCK_MONOTONIC ns,
 * the same clock the trace reader converts kernel timestamps to. */
struct bq_mark_msg {
    int32_t  task_id;
    int32_t  missed;           /* out: 1 if done_ns > deadline_ns */
    uint64_t period_start_ns;
    uint64_t deadline_ns;
    uint64_t done_ns;
};

#ifdef __QNX__
#include <devctl.h>
#define DCMD_BLAME_WHY        __DIOTF(_DCMD_MISC, 0xB1, union bq_why_msg)
#define DCMD_BLAME_STATS      __DIOTF(_DCMD_MISC, 0xB2, union bq_stats_msg)
#define DCMD_BLAME_SET_WINDOW __DIOT(_DCMD_MISC, 0xB3, struct bq_window_msg)
#define DCMD_BLAME_MARK       __DIOTF(_DCMD_MISC, 0xB4, struct bq_mark_msg)
#endif

#endif
