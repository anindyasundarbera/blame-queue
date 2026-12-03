/*
 * The logic behind /dev/blame, with no QNX dependencies, so that it can be
 * tested on the host. src/qnx/blame_resmgr.c decodes messages, asks the
 * kernel who the caller is, and calls these functions.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BQ_SERVICE_H
#define BQ_SERVICE_H

#include "bq/abi.h"
#include "bq/core.h"

#define BQ_SVC_MAX_GROUPS 32
#define BQ_SVC_MISSES     64

/* Who is asking. Filled from the kernel's view of the client, never from the
 * message itself. */
typedef struct {
    uint32_t uid, gid;
    int      ngroups;
    uint32_t groups[BQ_SVC_MAX_GROUPS];
    int32_t  pid, tid;
} bq_caller;

typedef struct {
    int32_t  pid, tid, task_id;
    uint64_t start, deadline, done;
    int      solved;
    int32_t  culprit_pid, culprit_tid, share_pct, confidence_high;
    char     text[BQ_ABI_TEXT_MAX];  /* readable verdict, kept after the trace ages out */
} bq_svc_miss;

typedef struct {
    bq_trace    trace;
    uint32_t    blamers_gid;
    uint32_t    ring_seconds;
    bq_svc_miss misses[BQ_SVC_MISSES];
    int         nmisses, next_miss;
    long        marks_seen;
    int         replay;          /* trace is a finished recording, not live */
} bq_service;

void bq_svc_init(bq_service *s, uint32_t blamers_gid, uint32_t ring_seconds);
void bq_svc_free(bq_service *s);

/* Feed one trace event (live mode). Trims old history and analyses any
 * missed deadline whose window the trace now covers. */
int  bq_svc_ingest(bq_service *s, const bq_event *ev);
/* Mark the trace as a complete recording (replay mode). */
void bq_svc_finish_replay(bq_service *s);

/* Access policy: root and members of the blamers group may inspect any
 * thread; everyone else may inspect only threads of their own process. */
int  bq_svc_may_inspect(const bq_service *s, const bq_caller *c, int32_t target_pid);

/* Each returns 0 or an errno value (EINVAL, ENOENT, EACCES, EPERM, ENODATA,
 * EAGAIN). */
int  bq_svc_why(bq_service *s, const bq_caller *c, const struct bq_why_req *req,
                struct bq_why_reply *rep);
int  bq_svc_stats(bq_service *s, const bq_caller *c, const struct bq_stats_req *req,
                  struct bq_stats_reply *rep);
int  bq_svc_set_window(bq_service *s, const bq_caller *c, const struct bq_window_msg *m);
int  bq_svc_mark(bq_service *s, const bq_caller *c, struct bq_mark_msg *m);

/* Text for read(/dev/blame/ctl): the most recent missed deadlines and their
 * verdicts, newest first. Returns the length written (always NUL-terminated). */
size_t bq_svc_dump(const bq_service *s, const bq_caller *c, char *buf, size_t len);

#endif
