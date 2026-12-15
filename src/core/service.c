/*
 * The logic behind /dev/blame. See include/bq/service.h.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/service.h"
#include "bq/memfile.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define NS_PER_S 1000000000ULL

void bq_svc_init(bq_service *s, uint32_t blamers_gid, uint32_t ring_seconds)
{
    memset(s, 0, sizeof(*s));
    bq_trace_init(&s->trace);
    s->blamers_gid = blamers_gid;
    s->ring_seconds = ring_seconds ? ring_seconds : 10;
}

void bq_svc_free(bq_service *s)
{
    bq_trace_free(&s->trace);
}

int bq_svc_may_inspect(const bq_service *s, const bq_caller *c, int32_t target_pid)
{
    if (c->uid == 0 || target_pid == c->pid || c->gid == s->blamers_gid)
        return 1;
    for (int i = 0; i < c->ngroups && i < BQ_SVC_MAX_GROUPS; i++)
        if (c->groups[i] == s->blamers_gid)
            return 1;
    return 0;
}

/* Render a verdict into a fixed buffer with the core's printers. */
static void render(const bq_trace *t, const bq_verdict *v, int json, char *buf,
                   size_t len)
{
    buf[0] = '\0';
    FILE *f = bq_memfile_open();
    if (!f)
        return;
    if (json)
        bq_verdict_json(f, t, v);
    else
        bq_verdict_print(f, t, v);
    bq_memfile_take(f, buf, len);
}

static int covered(const bq_service *s, uint64_t t1)
{
    return s->replay || s->trace.last_ts >= t1;
}

static void solve_pending(bq_service *s)
{
    for (int i = 0; i < s->nmisses; i++) {
        bq_svc_miss *m = &s->misses[i];
        if (m->solved || !covered(s, m->done))
            continue;
        int victim = bq_thread_find(&s->trace, m->pid, m->tid);
        if (victim < 0 || m->start < s->trace.horizon) {
            m->solved = 1;
            snprintf(m->text, sizeof(m->text),
                     "pid %d tid %d task %d: missed by %llu ns, but no trace data covers it\n",
                     m->pid, m->tid, m->task_id,
                     (unsigned long long)(m->done - m->deadline));
            continue;
        }
        bq_verdict v;
        if (bq_solve(&s->trace, victim, m->start, m->done, &v) != 0)
            continue;
        v.late_ns = m->done - m->deadline;
        render(&s->trace, &v, 0, m->text, sizeof(m->text));
        m->culprit_pid = v.culprit >= 0 ? s->trace.threads[v.culprit].pid : -1;
        m->culprit_tid = v.culprit >= 0 ? s->trace.threads[v.culprit].tid : -1;
        m->share_pct = v.share_pct;
        m->confidence_high = v.confidence_high;
        m->solved = 1;
    }
}

int bq_svc_ingest(bq_service *s, const bq_event *ev)
{
    if (bq_trace_apply(&s->trace, ev) < 0)
        return ENOMEM;
    uint64_t ring = (uint64_t)s->ring_seconds * NS_PER_S;
    /* Trim in steps of a tenth of the ring, not on every event. */
    if (s->trace.last_ts > ring && s->trace.last_ts - ring > s->trace.horizon + ring / 10)
        bq_trace_trim(&s->trace, s->trace.last_ts - ring);
    solve_pending(s);
    return 0;
}

void bq_svc_finish_replay(bq_service *s)
{
    bq_trace_close(&s->trace);
    s->replay = 1;
    /* Misses that were recorded in the trace file itself become marks. */
    for (int i = 0; i < s->trace.nmisses; i++) {
        const bq_miss *tm = &s->trace.misses[i];
        bq_svc_miss *m = &s->misses[s->next_miss];
        memset(m, 0, sizeof(*m));
        m->pid = tm->pid;
        m->tid = tm->tid;
        m->task_id = tm->task_id;
        m->start = tm->start;
        m->deadline = tm->deadline;
        m->done = tm->done;
        s->next_miss = (s->next_miss + 1) % BQ_SVC_MISSES;
        if (s->nmisses < BQ_SVC_MISSES)
            s->nmisses++;
    }
    solve_pending(s);
}

static int resolve_target(const bq_service *s, int32_t pid, int32_t tid,
                          const char *name)
{
    if (pid > 0) {
        if (tid > 0)
            return bq_thread_find(&s->trace, pid, tid);
        for (int i = 0; i < s->trace.nthreads; i++)
            if (s->trace.threads[i].pid == pid)
                return i;
        return -1;
    }
    char n[BQ_ABI_NAME_MAX + 1];
    memcpy(n, name, BQ_ABI_NAME_MAX);
    n[BQ_ABI_NAME_MAX] = '\0';
    if (!n[0])
        return -1;
    return bq_thread_lookup(&s->trace, n);
}

static const bq_svc_miss *last_miss_of(const bq_service *s, int32_t pid, int32_t tid)
{
    /* Walk the ring from newest to oldest. */
    for (int k = 1; k <= s->nmisses; k++) {
        int i = (s->next_miss - k + BQ_SVC_MISSES) % BQ_SVC_MISSES;
        const bq_svc_miss *m = &s->misses[i];
        if (m->pid == pid && m->tid == tid)
            return m;
    }
    return NULL;
}

int bq_svc_why(bq_service *s, const bq_caller *c, const struct bq_why_req *req,
               struct bq_why_reply *rep)
{
    struct bq_why_req q = *req; /* req and rep may share one buffer */
    memset(rep, 0, sizeof(*rep));
    rep->culprit_pid = rep->culprit_tid = -1;

    int victim = resolve_target(s, q.pid, q.tid, q.name);
    if (victim < 0)
        return ENOENT;
    const bq_thread *vt = &s->trace.threads[victim];
    if (!bq_svc_may_inspect(s, c, vt->pid))
        return EACCES;
    rep->victim_pid = vt->pid;
    rep->victim_tid = vt->tid;

    uint64_t t0 = q.t0_ns, t1 = q.t1_ns, late = 0;
    const bq_svc_miss *m = NULL;
    if (q.flags & BQ_WHY_LAST_MISS) {
        m = last_miss_of(s, vt->pid, vt->tid);
        if (!m)
            return ENODATA;
        if (!covered(s, m->done))
            return EAGAIN;
        t0 = m->start;
        t1 = m->done;
        late = m->done - m->deadline;
    } else if (t0 == 0 && t1 == 0) {
        t0 = s->trace.horizon > s->trace.first_ts ? s->trace.horizon : s->trace.first_ts;
        t1 = s->trace.last_ts;
    }
    if (t1 <= t0)
        return EINVAL;
    rep->t0_ns = t0;
    rep->t1_ns = t1;
    rep->late_ns = late;

    if (t0 < s->trace.horizon) {
        /* The raw trace is gone; the verdict computed at the time is not. */
        if (m && m->solved && !(q.flags & BQ_WHY_JSON)) {
            snprintf(rep->text, sizeof(rep->text), "%s", m->text);
            rep->culprit_pid = m->culprit_pid;
            rep->culprit_tid = m->culprit_tid;
            rep->share_pct = m->share_pct;
            rep->confidence_high = m->confidence_high;
            return 0;
        }
        return ENODATA;
    }

    bq_verdict v;
    if (bq_solve(&s->trace, victim, t0, t1, &v) != 0)
        return EINVAL;
    v.late_ns = late;
    rep->delay_ns = v.delay_ns;
    rep->unexplained_ns = v.unexplained_ns;
    rep->lost_ns = v.lost_ns;
    rep->share_pct = v.share_pct;
    rep->confidence_high = v.confidence_high;
    if (v.culprit >= 0) {
        rep->culprit_pid = s->trace.threads[v.culprit].pid;
        rep->culprit_tid = s->trace.threads[v.culprit].tid;
    }
    render(&s->trace, &v, (q.flags & BQ_WHY_JSON) != 0, rep->text, sizeof(rep->text));
    return 0;
}

int bq_svc_stats(bq_service *s, const bq_caller *c, const struct bq_stats_req *req,
                 struct bq_stats_reply *rep)
{
    struct bq_stats_req q = *req;
    memset(rep, 0, sizeof(*rep));
    int th = resolve_target(s, q.pid, q.tid, q.name);
    if (th < 0)
        return ENOENT;
    const bq_thread *t = &s->trace.threads[th];
    if (!bq_svc_may_inspect(s, c, t->pid))
        return EACCES;
    uint64_t t0 = q.t0_ns, t1 = q.t1_ns;
    if (t0 == 0 && t1 == 0) {
        t0 = s->trace.horizon > s->trace.first_ts ? s->trace.horizon : s->trace.first_ts;
        t1 = s->trace.last_ts;
    }
    if (t1 <= t0)
        return EINVAL;
    if (t0 < s->trace.horizon)
        return ENODATA;
    bq_stats st;
    bq_stats_compute(&s->trace, th, t0, t1, &st);
    rep->pid = t->pid;
    rep->tid = t->tid;
    rep->t0_ns = t0;
    rep->t1_ns = t1;
    for (int i = 0; i < BQ_ABI_NSTATES && i < BQ_ST__COUNT; i++)
        rep->ns[i] = st.ns[i];
    rep->lost_ns = st.lost_ns;
    return 0;
}

int bq_svc_set_window(bq_service *s, const bq_caller *c, const struct bq_window_msg *m)
{
    if (c->uid != 0)
        return EPERM;
    if (m->ring_seconds < 1 || m->ring_seconds > 600)
        return EINVAL;
    s->ring_seconds = m->ring_seconds;
    return 0;
}

int bq_svc_mark(bq_service *s, const bq_caller *c, struct bq_mark_msg *m)
{
    if (m->deadline_ns < m->period_start_ns || m->done_ns < m->period_start_ns)
        return EINVAL;
    s->marks_seen++;
    m->missed = m->done_ns > m->deadline_ns;
    if (!m->missed)
        return 0;
    bq_svc_miss *r = &s->misses[s->next_miss];
    memset(r, 0, sizeof(*r));
    r->pid = c->pid; /* from the kernel: a task can only report itself */
    r->tid = c->tid;
    r->task_id = m->task_id;
    r->start = m->period_start_ns;
    r->deadline = m->deadline_ns;
    r->done = m->done_ns;
    r->culprit_pid = r->culprit_tid = -1;
    s->next_miss = (s->next_miss + 1) % BQ_SVC_MISSES;
    if (s->nmisses < BQ_SVC_MISSES)
        s->nmisses++;
    solve_pending(s);
    return 0;
}

size_t bq_svc_dump(const bq_service *s, const bq_caller *c, char *buf, size_t len)
{
    size_t used = 0;
    if (!len)
        return 0;
    buf[0] = '\0';
    int n = snprintf(buf, len, "blame-resmgr: %ld deadline reports, %d misses kept, ring %u s\n",
                     s->marks_seen, s->nmisses, s->ring_seconds);
    used = n > 0 ? ((size_t)n < len ? (size_t)n : len - 1) : 0;
    for (int k = 1; k <= s->nmisses && used + 1 < len; k++) {
        int i = (s->next_miss - k + BQ_SVC_MISSES) % BQ_SVC_MISSES;
        const bq_svc_miss *m = &s->misses[i];
        if (!bq_svc_may_inspect(s, c, m->pid))
            continue;
        n = snprintf(buf + used, len - used, "\n--- task %d (pid %d tid %d), late %llu ns ---\n%s",
                     m->task_id, m->pid, m->tid,
                     (unsigned long long)(m->done - m->deadline),
                     m->solved ? m->text : "(waiting for trace data)\n");
        if (n < 0)
            break;
        used += (size_t)n < len - used ? (size_t)n : len - used - 1;
    }
    return used;
}
