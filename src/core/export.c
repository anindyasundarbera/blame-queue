/*
 * Export a trace, with Blame-Queue's verdicts on it, in the Chrome/Perfetto
 * JSON trace format. Open the file at https://ui.perfetto.dev (or
 * chrome://tracing): no QNX IDE needed, so anyone on the team can look at a
 * QNX kernel trace in a browser.
 *
 *   - one track per thread, one slice per scheduling state
 *   - on the victim's track, a "MISSED DEADLINE" slice over the miss window,
 *     with the culprit, the share and the whole chain in its arguments
 *   - on the culprit's track, an instant marker "culprit of <victim>'s miss"
 *   - a global instant marker wherever trace events were lost
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <string.h>

static void jstr(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\')
            fprintf(f, "\\%c", c);
        else if (c == '\n')
            fputs("\\n", f);
        else if (c < 0x20)
            fprintf(f, "\\u%04x", c);
        else
            fputc(c, f);
    }
    fputc('"', f);
}

static double us(uint64_t ns) { return (double)ns / 1000.0; }

static int first;
static void sep(FILE *f)
{
    fputs(first ? "\n  " : ",\n  ", f);
    first = 0;
}

void bq_export_perfetto(FILE *f, const bq_trace *t)
{
    first = 1;
    uint64_t base = t->first_ts;
    fputs("{\"displayTimeUnit\":\"ns\",\"traceEvents\":[", f);

    /* Names for every process and thread track. */
    for (int i = 0; i < t->nthreads; i++) {
        const bq_thread *th = &t->threads[i];
        int seen_pid = 0;
        for (int j = 0; j < i; j++)
            if (t->threads[j].pid == th->pid)
                seen_pid = 1;
        if (!seen_pid) {
            sep(f);
            fprintf(f, "{\"ph\":\"M\",\"name\":\"process_name\",\"pid\":%d,\"tid\":%d,"
                       "\"args\":{\"name\":\"pid %d\"}}", th->pid, th->tid, th->pid);
        }
        sep(f);
        fprintf(f, "{\"ph\":\"M\",\"name\":\"thread_name\",\"pid\":%d,\"tid\":%d,\"args\":{\"name\":",
                th->pid, th->tid);
        jstr(f, th->name);
        fputs("}}", f);
    }

    /* Scheduling states. */
    for (int i = 0; i < t->nthreads; i++) {
        const bq_thread *th = &t->threads[i];
        int n = bq_span_count(t, i);
        for (int k = 0; k < n; k++) {
            bq_span sb;
            const bq_span *s = bq_span_at(t, i, k, &sb);
            if (s->state == BQ_ST_UNKNOWN || s->end <= s->start)
                continue;
            sep(f);
            fprintf(f, "{\"ph\":\"X\",\"cat\":\"sched\",\"name\":\"%s\",\"pid\":%d,\"tid\":%d,"
                       "\"ts\":%.3f,\"dur\":%.3f,\"args\":{\"prio\":%d",
                    bq_state_name(s->state), th->pid, th->tid, us(s->start - base),
                    us(s->end - s->start), s->prio);
            if (s->srv >= 0) {
                fputs(",\"server\":", f);
                jstr(f, t->threads[s->srv].name);
            }
            fputs("}}", f);
        }
    }

    /* Verdicts for every recorded miss. */
    for (int m = 0; m < t->nmisses; m++) {
        const bq_miss *ms = &t->misses[m];
        int victim = bq_thread_find(t, ms->pid, ms->tid);
        if (victim < 0 || ms->done <= ms->start || ms->start < base)
            continue;
        bq_verdict v;
        if (bq_solve(t, victim, ms->start, ms->done, &v) != 0)
            continue;
        v.late_ns = ms->done > ms->deadline ? ms->done - ms->deadline : 0;

        char text[4096] = "";
        FILE *mf = fmemopen(text, sizeof(text), "w");
        if (mf) {
            bq_verdict_print(mf, t, &v);
            fclose(mf);
            text[sizeof(text) - 1] = '\0';
        }
        const bq_thread *vt = &t->threads[victim];
        char name[96];
        snprintf(name, sizeof(name), "MISSED DEADLINE by %.1f us", us(v.late_ns));
        sep(f);
        fprintf(f, "{\"ph\":\"X\",\"cat\":\"blame\",\"name\":\"%s\",\"pid\":%d,\"tid\":%d,"
                   "\"ts\":%.3f,\"dur\":%.3f,\"args\":{\"culprit\":",
                name, vt->pid, vt->tid, us(ms->start - base), us(ms->done - ms->start));
        jstr(f, v.culprit >= 0 ? t->threads[v.culprit].name : "none found");
        fprintf(f, ",\"share_pct\":%d,\"confidence\":\"%s\",\"chain\":", v.share_pct,
                v.confidence_high ? "HIGH" : "LOW");
        jstr(f, text);
        fputs("}}", f);

        if (v.culprit >= 0) {
            const bq_thread *ct = &t->threads[v.culprit];
            char cname[96];
            snprintf(cname, sizeof(cname), "culprit of %s's missed deadline", vt->name);
            sep(f);
            fprintf(f, "{\"ph\":\"i\",\"s\":\"t\",\"cat\":\"blame\",\"name\":");
            jstr(f, cname);
            fprintf(f, ",\"pid\":%d,\"tid\":%d,\"ts\":%.3f,\"args\":{\"share_pct\":%d}}",
                    ct->pid, ct->tid, us(ms->start - base), v.share_pct);
        }
    }

    /* Where the kernel dropped events. */
    for (int g = 0; g < t->ngaps; g++) {
        if (t->gaps[g].t0 < base)
            continue;
        sep(f);
        fprintf(f, "{\"ph\":\"i\",\"s\":\"g\",\"cat\":\"trace\",\"name\":\"trace events lost\","
                   "\"pid\":0,\"tid\":0,\"ts\":%.3f,\"args\":{\"lost_us\":%.3f}}",
                us(t->gaps[g].t0 - base), us(t->gaps[g].t1 - t->gaps[g].t0));
    }
    fputs("\n]}\n", f);
}
