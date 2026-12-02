/*
 * Building per-thread state timelines from a stream of trace events.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <stdlib.h>
#include <string.h>

static void *grow(void *p, int *cap, int need, size_t elem)
{
    if (need <= *cap)
        return p;
    int nc = *cap ? *cap * 2 : 16;
    while (nc < need)
        nc *= 2;
    void *np = realloc(p, (size_t)nc * elem);
    if (!np)
        return NULL;
    *cap = nc;
    return np;
}

void bq_trace_init(bq_trace *t)
{
    memset(t, 0, sizeof(*t));
}

void bq_trace_free(bq_trace *t)
{
    for (int i = 0; i < t->nthreads; i++)
        free(t->threads[i].spans);
    free(t->threads);
    free(t->misses);
    free(t->gaps);
    memset(t, 0, sizeof(*t));
}

int bq_thread_find(const bq_trace *t, int pid, int tid)
{
    for (int i = 0; i < t->nthreads; i++)
        if (t->threads[i].pid == pid && t->threads[i].tid == tid)
            return i;
    return -1;
}

static int thread_get(bq_trace *t, int pid, int tid)
{
    int i = bq_thread_find(t, pid, tid);
    if (i >= 0)
        return i;
    bq_thread *nt = grow(t->threads, &t->cap_threads, t->nthreads + 1,
                         sizeof(bq_thread));
    if (!nt)
        return -1;
    t->threads = nt;
    bq_thread *th = &t->threads[t->nthreads];
    memset(th, 0, sizeof(*th));
    th->pid = pid;
    th->tid = tid;
    th->prio = -1;
    th->cur_state = BQ_ST_UNKNOWN;
    th->cur_prio = -1;
    th->cur_rcvid = -1;
    th->cur_srv_pid = -1;
    th->cur_srv = -1;
    snprintf(th->name, sizeof(th->name), "%d/%d", pid, tid);
    return t->nthreads++;
}

static int push_span(bq_thread *th, uint64_t end)
{
    if (!th->seen || end < th->cur_start)
        return 0;
    if (end == th->cur_start)
        return 0;
    bq_span *ns = grow(th->spans, &th->cap, th->nspans + 1, sizeof(bq_span));
    if (!ns)
        return -1;
    th->spans = ns;
    bq_span *s = &th->spans[th->nspans++];
    s->start = th->cur_start;
    s->end = end;
    s->state = th->cur_state;
    s->prio = th->cur_prio;
    int blocked = th->cur_state == BQ_ST_SEND || th->cur_state == BQ_ST_REPLY;
    s->srv = blocked ? th->cur_srv : -1;
    s->rcvid = blocked ? th->cur_rcvid : -1;
    return 0;
}

/* Link a server's receive back to the client that is waiting on it. */
static void link_receive(bq_trace *t, int srv, const bq_event *ev)
{
    int cand = -1, ncand = 0;
    for (int i = 0; i < t->nthreads; i++) {
        bq_thread *c = &t->threads[i];
        if (i == srv || c->pid != ev->peer_pid)
            continue;
        if (ev->rcvid >= 0 && c->cur_rcvid == ev->rcvid &&
            (c->cur_srv_pid < 0 || c->cur_srv_pid == t->threads[srv].pid)) {
            cand = i;
            ncand = 1;
            break;
        }
        if ((c->cur_state == BQ_ST_SEND || c->cur_state == BQ_ST_REPLY) &&
            c->cur_srv < 0) {
            cand = i;
            ncand++;
        }
    }
    if (ncand != 1)
        return; /* ambiguous or unknown: never invent an edge */
    bq_thread *c = &t->threads[cand];
    c->cur_rcvid = ev->rcvid;
    c->cur_srv_pid = t->threads[srv].pid;
    c->cur_srv = srv;
    /* The client's SEND-blocked span may already have been closed by a state
     * event that carried the same timestamp. Patch it. */
    if (c->nspans > 0) {
        bq_span *last = &c->spans[c->nspans - 1];
        if (last->state == BQ_ST_SEND && last->srv < 0 &&
            (last->rcvid == ev->rcvid || last->rcvid < 0)) {
            last->srv = srv;
            last->rcvid = ev->rcvid;
        }
    }
}

/* A reply names both ends: the server that sends it (the running thread) and
 * the client it unblocks. That is the most reliable edge in a QNX trace, so
 * use it to fill in the server for the client's blocked spans that are still
 * unlinked (both the open one and the ones that just closed). */
static void link_reply(bq_trace *t, int srv, const bq_event *ev)
{
    if (ev->peer_pid < 0 || ev->peer_tid < 0)
        return;
    int ci = bq_thread_find(t, ev->peer_pid, ev->peer_tid);
    if (ci < 0 || ci == srv)
        return;
    bq_thread *c = &t->threads[ci];
    if ((c->cur_state == BQ_ST_SEND || c->cur_state == BQ_ST_REPLY) && c->cur_srv < 0) {
        c->cur_srv = srv;
        c->cur_srv_pid = t->threads[srv].pid;
    }
    for (int k = c->nspans - 1; k >= 0; k--) {
        bq_span *sp = &c->spans[k];
        if ((sp->state != BQ_ST_SEND && sp->state != BQ_ST_REPLY) || sp->srv >= 0)
            break;
        sp->srv = srv;
    }
}

int bq_trace_apply(bq_trace *t, const bq_event *ev)
{
    if (t->nevents == 0 || ev->ts_ns < t->first_ts)
        t->first_ts = ev->ts_ns;
    if (ev->ts_ns > t->last_ts)
        t->last_ts = ev->ts_ns;
    t->nevents++;

    switch (ev->kind) {
    case BQ_EV_LOST: {
        bq_gap *g = grow(t->gaps, &t->cap_gaps, t->ngaps + 1, sizeof(bq_gap));
        if (!g)
            return -1;
        t->gaps = g;
        t->gaps[t->ngaps].t0 = ev->ts_ns;
        t->gaps[t->ngaps].t1 = ev->ts_ns + (ev->a ? ev->a : 1);
        t->ngaps++;
        return 0;
    }
    case BQ_EV_END:
        return 0;
    default:
        break;
    }

    int i = thread_get(t, ev->pid, ev->tid);
    if (i < 0)
        return -1;
    bq_thread *th = &t->threads[i];

    switch (ev->kind) {
    case BQ_EV_STATE: {
        if (push_span(th, ev->ts_ns) < 0)
            return -1;
        int was_blocked = th->cur_state == BQ_ST_SEND || th->cur_state == BQ_ST_REPLY;
        int now_blocked = ev->state == BQ_ST_SEND || ev->state == BQ_ST_REPLY;
        if (was_blocked && !now_blocked) {
            th->cur_rcvid = -1;
            th->cur_srv_pid = -1;
            th->cur_srv = -1;
        }
        th->seen = 1;
        th->cur_state = ev->state;
        th->cur_start = ev->ts_ns;
        if (ev->prio >= 0) {
            th->cur_prio = ev->prio;
            th->prio = ev->prio;
        }
        break;
    }
    case BQ_EV_SEND:
        th->cur_rcvid = ev->rcvid;
        th->cur_srv_pid = ev->peer_pid;
        th->cur_srv = -1;
        if (ev->prio >= 0)
            th->prio = ev->prio;
        break;
    case BQ_EV_RECV:
        link_receive(t, i, ev);
        break;
    case BQ_EV_REPLY:
        link_reply(t, i, ev);
        break;
    case BQ_EV_NAME:
        if (ev->name[0])
            snprintf(th->name, sizeof(th->name), "%s", ev->name);
        break;
    case BQ_EV_MISS: {
        bq_miss *m = grow(t->misses, &t->cap_misses, t->nmisses + 1, sizeof(bq_miss));
        if (!m)
            return -1;
        t->misses = m;
        bq_miss *mm = &t->misses[t->nmisses++];
        mm->task_id = ev->task_id;
        mm->pid = ev->pid;
        mm->tid = ev->tid;
        mm->start = ev->a;
        mm->deadline = ev->b;
        mm->done = ev->c;
        break;
    }
    default:
        break;
    }
    return 0;
}

void bq_trace_close(bq_trace *t)
{
    if (t->closed)
        return;
    for (int i = 0; i < t->nthreads; i++) {
        bq_thread *th = &t->threads[i];
        push_span(th, t->last_ts);
        th->cur_start = t->last_ts;
    }
    t->closed = 1;
}

int bq_thread_lookup(const bq_trace *t, const char *spec)
{
    for (int i = 0; i < t->nthreads; i++)
        if (strcmp(t->threads[i].name, spec) == 0)
            return i;
    int pid, tid;
    char extra;
    if (sscanf(spec, "%d/%d%c", &pid, &tid, &extra) == 2)
        return bq_thread_find(t, pid, tid);
    if (sscanf(spec, "%d%c", &pid, &extra) == 1)
        for (int i = 0; i < t->nthreads; i++)
            if (t->threads[i].pid == pid)
                return i;
    return -1;
}

const bq_miss *bq_last_miss(const bq_trace *t, int victim)
{
    for (int i = t->nmisses - 1; i >= 0; i--) {
        const bq_miss *m = &t->misses[i];
        if (victim < 0)
            return m;
        if (m->pid == t->threads[victim].pid && m->tid == t->threads[victim].tid)
            return m;
    }
    return NULL;
}

int bq_span_count(const bq_trace *t, int thread)
{
    const bq_thread *th = &t->threads[thread];
    int open = !t->closed && th->seen && t->last_ts > th->cur_start;
    return th->nspans + open;
}

const bq_span *bq_span_at(const bq_trace *t, int thread, int i, bq_span *buf)
{
    const bq_thread *th = &t->threads[thread];
    if (i < th->nspans)
        return &th->spans[i];
    /* The span that is still open on a live trace runs up to the newest event. */
    buf->start = th->cur_start;
    buf->end = t->last_ts;
    buf->state = th->cur_state;
    buf->prio = th->cur_prio;
    int blocked = th->cur_state == BQ_ST_SEND || th->cur_state == BQ_ST_REPLY;
    buf->srv = blocked ? th->cur_srv : -1;
    buf->rcvid = blocked ? th->cur_rcvid : -1;
    return buf;
}

void bq_trace_trim(bq_trace *t, uint64_t keep_from)
{
    if (keep_from <= t->horizon)
        return;
    t->horizon = keep_from;
    for (int i = 0; i < t->nthreads; i++) {
        bq_thread *th = &t->threads[i];
        int k = 0;
        while (k < th->nspans && th->spans[k].end <= keep_from)
            k++;
        if (k) {
            memmove(th->spans, th->spans + k, (size_t)(th->nspans - k) * sizeof(bq_span));
            th->nspans -= k;
        }
    }
    int k = 0;
    for (int i = 0; i < t->ngaps; i++)
        if (t->gaps[i].t1 > keep_from)
            t->gaps[k++] = t->gaps[i];
    t->ngaps = k;
    k = 0;
    for (int i = 0; i < t->nmisses; i++)
        if (t->misses[i].done > keep_from)
            t->misses[k++] = t->misses[i];
    t->nmisses = k;
}
