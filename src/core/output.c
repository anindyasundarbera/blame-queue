/*
 * Human-readable and JSON output for verdicts and stats.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <string.h>

static const char *STATE_NAMES[BQ_ST__COUNT] = {
    "UNKNOWN", "RUNNING", "READY", "SEND-blocked", "REPLY-blocked",
    "RECEIVE-blocked", "OTHER-blocked", "DEAD",
};

const char *bq_state_name(int state)
{
    if (state < 0 || state >= BQ_ST__COUNT)
        return "?";
    return STATE_NAMES[state];
}

static double us(uint64_t ns) { return (double)ns / 1000.0; }

static const char *tname(const bq_trace *t, int i)
{
    return (i >= 0 && i < t->nthreads) ? t->threads[i].name : "?";
}

static void print_prio(FILE *f, int prio)
{
    if (prio >= 0)
        fprintf(f, " (prio %d)", prio);
}

void bq_verdict_print(FILE *f, const bq_trace *t, const bq_verdict *v)
{
    const bq_thread *vt = &t->threads[v->victim];
    fprintf(f, "%s [pid %d tid %d]", vt->name, vt->pid, vt->tid);
    print_prio(f, vt->prio);
    fprintf(f, ": window %.1f us", us(v->t1 - v->t0));
    if (v->late_ns)
        fprintf(f, ", missed its deadline by %.1f us", us(v->late_ns));
    fprintf(f, "\n  ran %.1f us, held up %.1f us\n", us(v->run_ns), us(v->delay_ns));

    for (int i = 0; i < v->nhops; i++) {
        const bq_hop *h = &v->hops[i];
        fprintf(f, "  %*s%-10s %-15s %9.1f us", h->depth * 2, "", tname(t, h->thread),
                bq_state_name(h->state), us(h->delay_ns));
        switch (h->reason) {
        case BQ_R_READY_BEHIND:
            fprintf(f, "  behind %s", tname(t, h->blocker));
            print_prio(f, h->blocker_prio);
            break;
        case BQ_R_BLOCKED_ON:
            fprintf(f, "  on server %s", tname(t, h->blocker));
            print_prio(f, h->blocker_prio);
            break;
        case BQ_R_SERVING:
            fprintf(f, "  doing the work");
            break;
        default:
            fprintf(f, "  unexplained");
            break;
        }
        fputc('\n', f);
    }

    if (v->culprit >= 0) {
        fprintf(f, "  culprit: %s", tname(t, v->culprit));
        print_prio(f, v->culprit_prio);
        fprintf(f, ", %.1f us = %d%% of the time %s was held up\n", us(v->culprit_ns),
                v->share_pct, vt->name);
    } else {
        fprintf(f, "  culprit: none found\n");
    }
    if (v->unexplained_ns)
        fprintf(f, "  unexplained: %.1f us\n", us(v->unexplained_ns));
    fprintf(f, "  confidence: %s", v->confidence_high ? "HIGH" : "LOW");
    if (v->lost_ns)
        fprintf(f, " (%.1f us of trace events lost in this window)", us(v->lost_ns));
    fputc('\n', f);
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\')
            fputc('\\', f);
        if ((unsigned char)*s < 0x20)
            fprintf(f, "\\u%04x", *s);
        else
            fputc(*s, f);
    }
    fputc('"', f);
}

static const char *reason_name(int r)
{
    switch (r) {
    case BQ_R_READY_BEHIND: return "READY_BEHIND";
    case BQ_R_BLOCKED_ON:   return "BLOCKED_ON";
    case BQ_R_SERVING:      return "SERVING";
    default:                return "UNEXPLAINED";
    }
}

void bq_verdict_json(FILE *f, const bq_trace *t, const bq_verdict *v)
{
    const bq_thread *vt = &t->threads[v->victim];
    fprintf(f, "{\"victim\":");
    json_str(f, vt->name);
    fprintf(f, ",\"pid\":%d,\"tid\":%d,\"prio\":%d", vt->pid, vt->tid, vt->prio);
    fprintf(f, ",\"window_ns\":[%llu,%llu],\"late_ns\":%llu,\"run_ns\":%llu",
            (unsigned long long)v->t0, (unsigned long long)v->t1,
            (unsigned long long)v->late_ns, (unsigned long long)v->run_ns);
    fprintf(f, ",\"delay_ns\":%llu,\"unexplained_ns\":%llu,\"lost_ns\":%llu",
            (unsigned long long)v->delay_ns, (unsigned long long)v->unexplained_ns,
            (unsigned long long)v->lost_ns);
    fprintf(f, ",\"chain\":[");
    for (int i = 0; i < v->nhops; i++) {
        const bq_hop *h = &v->hops[i];
        fprintf(f, "%s{\"depth\":%d,\"thread\":", i ? "," : "", h->depth);
        json_str(f, t->threads[h->thread].name);
        fprintf(f, ",\"state\":\"%s\",\"reason\":\"%s\",\"delay_ns\":%llu",
                bq_state_name(h->state), reason_name(h->reason),
                (unsigned long long)h->delay_ns);
        if (h->blocker >= 0) {
            fprintf(f, ",\"blocker\":");
            json_str(f, t->threads[h->blocker].name);
            fprintf(f, ",\"blocker_prio\":%d", h->blocker_prio);
        }
        fputc('}', f);
    }
    fprintf(f, "],\"culprit\":");
    if (v->culprit >= 0)
        json_str(f, t->threads[v->culprit].name);
    else
        fprintf(f, "null");
    fprintf(f, ",\"culprit_prio\":%d,\"culprit_ns\":%llu,\"share_pct\":%d",
            v->culprit_prio, (unsigned long long)v->culprit_ns, v->share_pct);
    fprintf(f, ",\"confidence\":\"%s\"}\n", v->confidence_high ? "HIGH" : "LOW");
}

void bq_stats_print(FILE *f, const bq_trace *t, int thread, uint64_t t0,
                    uint64_t t1, const bq_stats *s)
{
    const bq_thread *th = &t->threads[thread];
    fprintf(f, "%s [pid %d tid %d] over %.1f us:\n", th->name, th->pid, th->tid,
            us(t1 - t0));
    for (int st = BQ_ST_RUNNING; st < BQ_ST__COUNT; st++) {
        if (!s->ns[st])
            continue;
        fprintf(f, "  %-16s %10.1f us  %5.1f%%\n", bq_state_name(st), us(s->ns[st]),
                t1 > t0 ? 100.0 * (double)s->ns[st] / (double)(t1 - t0) : 0.0);
    }
    if (s->lost_ns)
        fprintf(f, "  (events lost for %.1f us of this window)\n", us(s->lost_ns));
}
