/*
 * Blame-Queue core: portable (libc-only) model of a QNX kernel trace.
 *
 * The same code is compiled on the host (for tests and `blame replay`) and on
 * QNX 8.0 (inside blame-resmgr). Nothing in this header depends on QNX.
 *
 * Model
 *   - A thread is identified by (pid, tid), as on QNX (tids are per process).
 *   - Each thread has a timeline of spans: RUNNING, READY (waiting in the run
 *     queue), SEND-blocked, REPLY-blocked, RECEIVE-blocked, or OTHER-blocked.
 *   - SEND/REPLY-blocked spans carry a link to the server thread that received
 *     the message (matched through the receive id, "rcvid"). That link is the
 *     QNX-specific causal edge: a client blocked in MsgSend() can only make
 *     progress when that one server thread does.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BQ_CORE_H
#define BQ_CORE_H

#include <stdint.h>
#include <stdio.h>

#define BQ_NAME_MAX 32
#define BQ_MAX_HOPS 16
#define BQ_MAX_DEPTH 8

typedef enum {
    BQ_ST_UNKNOWN = 0,
    BQ_ST_RUNNING,
    BQ_ST_READY,
    BQ_ST_SEND,     /* SEND-blocked: message not yet received by the server */
    BQ_ST_REPLY,    /* REPLY-blocked: server received it, reply pending      */
    BQ_ST_RECEIVE,  /* RECEIVE-blocked: a server waiting for work            */
    BQ_ST_OTHER,    /* mutex, condvar, semaphore, sleep, ...                 */
    BQ_ST_DEAD,
    BQ_ST__COUNT
} bq_state;

typedef enum {
    BQ_EV_STATE = 1, /* thread changed scheduling state                      */
    BQ_EV_SEND,      /* client sent a message: rcvid, peer_pid = server pid  */
    BQ_EV_RECV,      /* server received a message: rcvid, peer_pid = client  */
    BQ_EV_REPLY,     /* server (pid/tid) replied to client peer_pid/peer_tid  */
    BQ_EV_NAME,      /* thread name (from thread-name trace events)          */
    BQ_EV_LOST,      /* events were lost between ts and ts + a               */
    BQ_EV_MISS,      /* deadline miss marker: a=period start, b=deadline, c=done */
    BQ_EV_END        /* end of trace                                          */
} bq_event_kind;

typedef struct {
    uint64_t ts_ns;
    int      cpu;
    int      kind;      /* bq_event_kind */
    int      pid, tid;
    int      prio;      /* -1 if not known */
    int      state;     /* bq_state, for BQ_EV_STATE */
    int      rcvid;     /* for SEND/RECV/REPLY */
    int      peer_pid;  /* SEND: server pid. RECV, REPLY: client pid. */
    int      peer_tid;  /* REPLY: client tid (-1 if unknown) */
    int      task_id;   /* MISS */
    uint64_t a, b, c;   /* LOST: a = duration. MISS: start/deadline/done */
    char     name[BQ_NAME_MAX];
} bq_event;

typedef struct {
    uint64_t start, end;
    int      state;
    int      prio;
    int      srv;       /* index of server thread for SEND/REPLY, -1 if unknown */
    int      rcvid;
} bq_span;

typedef struct {
    int      pid, tid;
    char     name[BQ_NAME_MAX];
    int      prio;
    bq_span *spans;
    int      nspans, cap;
    /* open span */
    int      cur_state;
    uint64_t cur_start;
    int      cur_prio;
    int      cur_rcvid, cur_srv_pid, cur_srv;
    int      seen;
} bq_thread;

typedef struct {
    int      task_id, pid, tid;
    uint64_t start, deadline, done;
} bq_miss;

typedef struct {
    uint64_t t0, t1;
} bq_gap;

typedef struct {
    bq_thread *threads; int nthreads, cap_threads;
    bq_miss   *misses;  int nmisses,  cap_misses;
    bq_gap    *gaps;    int ngaps,    cap_gaps;
    uint64_t   first_ts, last_ts;
    long       nevents;
    int        closed;
    uint64_t   horizon;  /* data before this time was trimmed away */
} bq_trace;

/* ---- trace building ---------------------------------------------------- */
void bq_trace_init(bq_trace *t);
void bq_trace_free(bq_trace *t);
/* Feed events in timestamp order. Returns 0, or -1 on out-of-memory. */
int  bq_trace_apply(bq_trace *t, const bq_event *ev);
/* Close all open spans at the last timestamp seen. */
void bq_trace_close(bq_trace *t);
int  bq_thread_find(const bq_trace *t, int pid, int tid);
/* Spans of a thread, including the one still open on a live trace (which is
 * returned in *buf and runs up to the newest event). */
int  bq_span_count(const bq_trace *t, int thread);
const bq_span *bq_span_at(const bq_trace *t, int thread, int i, bq_span *buf);
/* Drop everything that ended before keep_from (bounded memory on a live system). */
void bq_trace_trim(bq_trace *t, uint64_t keep_from);
/* Find by "name", "pid/tid" or "pid". Returns index or -1. */
int  bq_thread_lookup(const bq_trace *t, const char *spec);

/* ---- per-thread state totals ------------------------------------------- */
typedef struct {
    uint64_t ns[BQ_ST__COUNT];
    uint64_t lost_ns;   /* overlap of the window with known event-loss gaps */
} bq_stats;

void bq_stats_compute(const bq_trace *t, int thread, uint64_t t0, uint64_t t1,
                      bq_stats *out);

/* ---- blame solver ------------------------------------------------------- */
typedef enum {
    BQ_R_READY_BEHIND = 1, /* thread was READY while `blocker` ran          */
    BQ_R_BLOCKED_ON,       /* thread was SEND/REPLY-blocked on `blocker`    */
    BQ_R_SERVING,          /* server ran on behalf of the waiting client    */
    BQ_R_UNEXPLAINED       /* no evidence in the trace (lost events, etc.)  */
} bq_reason;

typedef struct {
    int      depth;        /* 0 = victim */
    int      thread;       /* thread index */
    int      state;
    int      reason;       /* bq_reason */
    int      blocker;      /* thread index, -1 if none */
    int      blocker_prio;
    int      prio;
    uint64_t delay_ns;
} bq_hop;

typedef struct {
    int      victim;
    uint64_t t0, t1;
    uint64_t late_ns;      /* 0 if the window was not a recorded miss */
    uint64_t run_ns;       /* victim's own running time in the window */
    uint64_t delay_ns;     /* time the victim wanted the CPU but was held up */
    uint64_t unexplained_ns;
    bq_hop   hops[BQ_MAX_HOPS];
    int      nhops;
    int      culprit;      /* thread index, -1 if none */
    int      culprit_prio;
    uint64_t culprit_ns;
    int      share_pct;
    int      confidence_high;
    uint64_t lost_ns;
} bq_verdict;

/* Explain why `victim` was held up in [t0, t1]. Returns 0 on success. */
int  bq_solve(const bq_trace *t, int victim, uint64_t t0, uint64_t t1,
              bq_verdict *v);
/* Last recorded miss for a thread (or any thread if victim < 0); NULL if none. */
const bq_miss *bq_last_miss(const bq_trace *t, int victim);

/* ---- output -------------------------------------------------------------- */
const char *bq_state_name(int state);
void bq_verdict_print(FILE *f, const bq_trace *t, const bq_verdict *v);
void bq_verdict_json(FILE *f, const bq_trace *t, const bq_verdict *v);
void bq_stats_print(FILE *f, const bq_trace *t, int thread, uint64_t t0,
                    uint64_t t1, const bq_stats *s);

/* ---- export ------------------------------------------------------------- */
/* Chrome/Perfetto JSON (open at ui.perfetto.dev): thread states, plus every
 * recorded miss with its verdict. */
void bq_export_perfetto(FILE *f, const bq_trace *t);

/* ---- text event format (.bqt) -------------------------------------------- */
/* Parse one line. Returns 1 if an event was produced, 0 for blank/comment,
 * -1 on a syntax error. */
int  bq_text_parse_line(const char *line, bq_event *ev);
/* Load a whole .bqt file into a trace. Returns 0, or -1 with a message on stderr. */
int  bq_text_load(FILE *in, bq_trace *t);
void bq_text_write(FILE *out, const bq_event *ev);

#endif
