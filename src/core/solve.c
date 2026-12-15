/*
 * Per-thread state totals and the blame solver.
 *
 * The solver answers "why was thread V held up in [t0, t1]?" by walking V's
 * timeline:
 *   READY        -> V was in the run queue. Whoever was RUNNING at that time
 *                   is charged ("READY behind X").
 *   SEND/REPLY   -> V was blocked in MsgSend() on server S. Recurse into S over
 *                   the same interval: S RUNNING is service time, S READY is
 *                   charged to whoever ran instead, S blocked on S2 recurses.
 * Anything the trace cannot explain (lost events, an unmatched message) is
 * reported as unexplained, never guessed.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <stdlib.h>
#include <string.h>

static uint64_t u64max(uint64_t a, uint64_t b) { return a > b ? a : b; }
static uint64_t u64min(uint64_t a, uint64_t b) { return a < b ? a : b; }

static uint64_t overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1)
{
    uint64_t lo = u64max(a0, b0), hi = u64min(a1, b1);
    return hi > lo ? hi - lo : 0;
}

static uint64_t lost_in(const bq_trace *t, uint64_t t0, uint64_t t1)
{
    uint64_t n = 0;
    for (int i = 0; i < t->ngaps; i++)
        n += overlap(t->gaps[i].t0, t->gaps[i].t1, t0, t1);
    return n;
}

void bq_stats_compute(const bq_trace *t, int thread, uint64_t t0, uint64_t t1,
                      bq_stats *out)
{
    memset(out, 0, sizeof(*out));
    int n = bq_span_count(t, thread);
    for (int i = 0; i < n; i++) {
        bq_span sb;
        const bq_span *s = bq_span_at(t, thread, i, &sb);
        out->ns[s->state] += overlap(s->start, s->end, t0, t1);
    }
    out->lost_ns = lost_in(t, t0, t1);
}

static int prio_at(const bq_trace *t, int thread, uint64_t ts)
{
    const bq_thread *th = &t->threads[thread];
    int n = bq_span_count(t, thread);
    for (int i = 0; i < n; i++) {
        bq_span sb;
        const bq_span *s = bq_span_at(t, thread, i, &sb);
        if (s->start <= ts && ts < s->end)
            return s->prio;
    }
    return th->prio;
}

/* ---- accumulation ------------------------------------------------------- */

typedef struct {
    bq_hop   *hops;
    int       n, cap;
    uint64_t *blame;    /* per thread: ns charged as READY_BEHIND blocker */
    int      *blame_prio;
    int       oom;
} acc_t;

static void add_hop(acc_t *a, int depth, int thread, int state, int prio,
                    int reason, int blocker, int blocker_prio, uint64_t d)
{
    if (d == 0)
        return;
    for (int i = 0; i < a->n; i++) {
        bq_hop *h = &a->hops[i];
        if (h->depth == depth && h->thread == thread && h->state == state &&
            h->reason == reason && h->blocker == blocker) {
            h->delay_ns += d;
            return;
        }
    }
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 32;
        bq_hop *nh = realloc(a->hops, (size_t)nc * sizeof(bq_hop));
        if (!nh) {
            a->oom = 1;
            return;
        }
        a->hops = nh;
        a->cap = nc;
    }
    bq_hop *h = &a->hops[a->n++];
    h->depth = depth;
    h->thread = thread;
    h->state = state;
    h->prio = prio;
    h->reason = reason;
    h->blocker = blocker;
    h->blocker_prio = blocker_prio;
    h->delay_ns = d;
}

/* Charge [x0, x1) of `waiter` being READY to whoever was RUNNING then.
 * On SMP several threads may be running; the interval is shared out in
 * proportion. Returns the explained ns. */
static uint64_t charge_ready(const bq_trace *t, acc_t *a, int depth, int waiter,
                             int waiter_prio, uint64_t x0, uint64_t x1)
{
    uint64_t d = x1 - x0;
    uint64_t total = 0;
    int n = t->nthreads;
    uint64_t *ov = calloc((size_t)n, sizeof(uint64_t));
    int *ovp = calloc((size_t)n, sizeof(int));
    if (!ov || !ovp) {
        free(ov);
        free(ovp);
        a->oom = 1;
        return 0;
    }
    for (int j = 0; j < n; j++) {
        if (j == waiter)
            continue;
        int ns = bq_span_count(t, j);
        for (int k = 0; k < ns; k++) {
            bq_span sb;
            const bq_span *s = bq_span_at(t, j, k, &sb);
            if (s->state != BQ_ST_RUNNING || s->end <= x0 || s->start >= x1)
                continue;
            uint64_t v = overlap(s->start, s->end, x0, x1);
            if (v && ov[j] == 0)
                ovp[j] = s->prio;
            ov[j] += v;
        }
        total += ov[j];
    }
    /* A thread running at a lower priority than the waiter cannot be what
     * keeps it off a CPU: on one CPU it would have been preempted, on SMP it
     * holds a different CPU (idle threads included). When anything at or above
     * the waiter's priority was running, charge only those. Without this, a
     * thread whose RUNNING span is left open by filtered trace events gets an
     * equal share of the blame. */
    uint64_t total_hi = 0;
    for (int j = 0; j < n; j++)
        if (ov[j] && ovp[j] >= waiter_prio)
            total_hi += ov[j];
    const int only_hi = total_hi > 0;
    if (only_hi)
        total = total_hi;
    uint64_t explained = 0;
    for (int j = 0; j < n; j++) {
        if (!ov[j] || (only_hi && ovp[j] < waiter_prio))
            continue;
        uint64_t share = total > d ? (uint64_t)((double)ov[j] * d / total) : ov[j];
        if (!share)
            continue;
        add_hop(a, depth, waiter, BQ_ST_READY, waiter_prio, BQ_R_READY_BEHIND, j,
                ovp[j], share);
        a->blame[j] += share;
        if (a->blame_prio[j] < ovp[j])
            a->blame_prio[j] = ovp[j];
        explained += share;
    }
    free(ov);
    free(ovp);
    return explained > d ? d : explained;
}

static void explain(const bq_trace *t, acc_t *a, bq_verdict *v, int th_idx,
                    uint64_t t0, uint64_t t1, int depth, int victim, int *path)
{
    path[depth] = th_idx;
    int n = bq_span_count(t, th_idx);
    for (int i = 0; i < n; i++) {
        bq_span sb;
        const bq_span *s = bq_span_at(t, th_idx, i, &sb);
        if (s->end <= t0 || s->start >= t1)
            continue;
        uint64_t x0 = u64max(s->start, t0), x1 = u64min(s->end, t1);
        uint64_t d = x1 - x0;
        switch (s->state) {
        case BQ_ST_RUNNING:
            if (victim)
                v->run_ns += d;
            else
                add_hop(a, depth, th_idx, BQ_ST_RUNNING, s->prio, BQ_R_SERVING, -1,
                        -1, d);
            break;
        case BQ_ST_READY: {
            if (victim)
                v->delay_ns += d;
            uint64_t e = charge_ready(t, a, depth, th_idx, s->prio, x0, x1);
            if (e < d) {
                add_hop(a, depth, th_idx, BQ_ST_READY, s->prio, BQ_R_UNEXPLAINED, -1,
                        -1, d - e);
                v->unexplained_ns += d - e;
            }
            break;
        }
        case BQ_ST_SEND:
        case BQ_ST_REPLY: {
            if (victim)
                v->delay_ns += d;
            int cycle = 0;
            for (int k = 0; k < depth; k++)
                if (path[k] == s->srv)
                    cycle = 1;
            if (s->srv >= 0 && !cycle && depth + 1 < BQ_MAX_DEPTH) {
                add_hop(a, depth, th_idx, s->state, s->prio, BQ_R_BLOCKED_ON, s->srv,
                        prio_at(t, s->srv, x0), d);
                explain(t, a, v, s->srv, x0, x1, depth + 1, 0, path);
            } else {
                add_hop(a, depth, th_idx, s->state, s->prio, BQ_R_UNEXPLAINED, -1, -1,
                        d);
                v->unexplained_ns += d;
            }
            break;
        }
        default:
            /* Victim sleeping or waiting for its next period is not a delay.
             * A server that is not running, ready or blocked on another server
             * while its client waits is something we cannot explain. */
            if (!victim) {
                add_hop(a, depth, th_idx, s->state, s->prio, BQ_R_UNEXPLAINED, -1, -1,
                        d);
                v->unexplained_ns += d;
            }
            break;
        }
    }
}

static int hop_cmp(const void *pa, const void *pb)
{
    const bq_hop *a = pa, *b = pb;
    if (a->depth != b->depth)
        return a->depth - b->depth;
    if (a->delay_ns != b->delay_ns)
        return a->delay_ns < b->delay_ns ? 1 : -1;
    return a->thread - b->thread;
}

int bq_solve(const bq_trace *t, int victim, uint64_t t0, uint64_t t1,
             bq_verdict *v)
{
    memset(v, 0, sizeof(*v));
    v->victim = victim;
    v->t0 = t0;
    v->t1 = t1;
    v->culprit = -1;
    v->culprit_prio = -1;
    if (victim < 0 || victim >= t->nthreads || t1 <= t0)
        return -1;

    acc_t a;
    memset(&a, 0, sizeof(a));
    a.blame = calloc((size_t)t->nthreads, sizeof(uint64_t));
    a.blame_prio = malloc((size_t)t->nthreads * sizeof(int));
    if (!a.blame || !a.blame_prio) {
        free(a.blame);
        free(a.blame_prio);
        return -1;
    }
    for (int i = 0; i < t->nthreads; i++)
        a.blame_prio[i] = -1;

    int path[BQ_MAX_DEPTH];
    explain(t, &a, v, victim, t0, t1, 0, 1, path);

    for (int i = 0; i < t->nthreads; i++) {
        if (i == victim || a.blame[i] == 0)
            continue;
        if (v->culprit < 0 || a.blame[i] > v->culprit_ns) {
            v->culprit = i;
            v->culprit_ns = a.blame[i];
            v->culprit_prio = a.blame_prio[i];
        }
    }
    if (v->delay_ns)
        v->share_pct = (int)((v->culprit_ns * 100 + v->delay_ns / 2) / v->delay_ns);

    if (a.n)
        qsort(a.hops, (size_t)a.n, sizeof(bq_hop), hop_cmp);
    v->nhops = a.n < BQ_MAX_HOPS ? a.n : BQ_MAX_HOPS;
    if (a.n)
        memcpy(v->hops, a.hops, (size_t)v->nhops * sizeof(bq_hop));

    v->lost_ns = lost_in(t, t0, t1);
    /* HIGH needs a complete trace, little unexplained time, and - when a
     * culprit is named - one that explains a real share (>= 20%) of the
     * hold-up. A slow cycle whose top "culprit" took 1% of it is not a
     * confident answer, it is jitter or the victim's own server doing work. */
    v->confidence_high = v->lost_ns == 0 && v->unexplained_ns * 10 <= v->delay_ns &&
                         (v->culprit < 0 || v->culprit_ns * 5 >= v->delay_ns);

    int oom = a.oom;
    free(a.hops);
    free(a.blame);
    free(a.blame_prio);
    return oom ? -1 : 0;
}
