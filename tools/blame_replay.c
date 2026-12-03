/*
 * blame replay: offline analysis of a recorded trace (no QNX needed).
 *
 *   blame replay <trace.bqt> threads
 *   blame replay <trace.bqt> misses
 *   blame replay <trace.bqt> why   <name|pid/tid> [--last-miss | --window t0,t1] [--json]
 *   blame replay <trace.bqt> stats <name|pid/tid> [--window t0,t1]
 *   blame replay <trace.bqt> perfetto <out.json>   (open at https://ui.perfetto.dev)
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <stdlib.h>
#include <string.h>

static int usage(void)
{
    fprintf(stderr,
            "usage: blame replay <trace.bqt> threads\n"
            "       blame replay <trace.bqt> misses\n"
            "       blame replay <trace.bqt> why <name|pid/tid> [--last-miss | --window t0,t1] [--json]\n"
            "       blame replay <trace.bqt> stats <name|pid/tid> [--window t0,t1]\n"
            "       blame replay <trace.bqt> perfetto <out.json>\n");
    return 2;
}

int main(int argc, char **argv)
{
    int ai = 1;
    if (ai < argc && strcmp(argv[ai], "replay") == 0)
        ai++;
    if (argc - ai < 2)
        return usage();
    const char *path = argv[ai++];
    const char *cmd = argv[ai++];

    FILE *in = strcmp(path, "-") == 0 ? stdin : fopen(path, "r");
    if (!in) {
        perror(path);
        return 1;
    }
    bq_trace t;
    bq_trace_init(&t);
    int rc = bq_text_load(in, &t);
    if (in != stdin)
        fclose(in);
    if (rc < 0) {
        bq_trace_free(&t);
        return 1;
    }

    if (strcmp(cmd, "threads") == 0) {
        for (int i = 0; i < t.nthreads; i++)
            printf("%-12s pid %-6d tid %-4d prio %d\n", t.threads[i].name,
                   t.threads[i].pid, t.threads[i].tid, t.threads[i].prio);
        bq_trace_free(&t);
        return 0;
    }
    if (strcmp(cmd, "misses") == 0) {
        for (int i = 0; i < t.nmisses; i++) {
            const bq_miss *m = &t.misses[i];
            int th = bq_thread_find(&t, m->pid, m->tid);
            printf("task %d %s: period start %llu, deadline %llu, done %llu (late %llu ns)\n",
                   m->task_id, th >= 0 ? t.threads[th].name : "?",
                   (unsigned long long)m->start, (unsigned long long)m->deadline,
                   (unsigned long long)m->done,
                   (unsigned long long)(m->done - m->deadline));
        }
        bq_trace_free(&t);
        return 0;
    }

    if (strcmp(cmd, "perfetto") == 0) {
        if (ai >= argc) {
            bq_trace_free(&t);
            return usage();
        }
        FILE *out = strcmp(argv[ai], "-") == 0 ? stdout : fopen(argv[ai], "w");
        if (!out) {
            perror(argv[ai]);
            bq_trace_free(&t);
            return 1;
        }
        bq_export_perfetto(out, &t);
        if (out != stdout) {
            fclose(out);
            fprintf(stderr, "wrote %s: open it at https://ui.perfetto.dev\n", argv[ai]);
        }
        bq_trace_free(&t);
        return 0;
    }

    if (ai >= argc) {
        bq_trace_free(&t);
        return usage();
    }
    const char *who = argv[ai++];
    int victim = bq_thread_lookup(&t, who);
    if (victim < 0) {
        fprintf(stderr, "blame: no thread '%s' in this trace\n", who);
        bq_trace_free(&t);
        return 1;
    }

    uint64_t t0 = t.first_ts, t1 = t.last_ts, late = 0;
    int json = 0, want_miss = -1;
    for (; ai < argc; ai++) {
        if (strcmp(argv[ai], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[ai], "--last-miss") == 0) {
            want_miss = 1;
        } else if (strcmp(argv[ai], "--window") == 0 && ai + 1 < argc) {
            unsigned long long a, b;
            if (sscanf(argv[++ai], "%llu,%llu", &a, &b) != 2 || b <= a) {
                fprintf(stderr, "blame: --window wants t0,t1 in ns with t1 > t0\n");
                bq_trace_free(&t);
                return 2;
            }
            t0 = a;
            t1 = b;
            want_miss = 0;
        } else {
            bq_trace_free(&t);
            return usage();
        }
    }

    if (strcmp(cmd, "stats") == 0) {
        bq_stats s;
        bq_stats_compute(&t, victim, t0, t1, &s);
        bq_stats_print(stdout, &t, victim, t0, t1, &s);
        bq_trace_free(&t);
        return 0;
    }
    if (strcmp(cmd, "why") != 0) {
        bq_trace_free(&t);
        return usage();
    }

    if (want_miss != 0) {
        const bq_miss *m = bq_last_miss(&t, victim);
        if (m) {
            t0 = m->start;
            t1 = m->done;
            late = m->done > m->deadline ? m->done - m->deadline : 0;
        } else if (want_miss == 1) {
            printf("%s: no deadline miss recorded\n", t.threads[victim].name);
            bq_trace_free(&t);
            return 0;
        }
    }

    bq_verdict v;
    if (bq_solve(&t, victim, t0, t1, &v) < 0) {
        fprintf(stderr, "blame: could not analyse that window\n");
        bq_trace_free(&t);
        return 1;
    }
    v.late_ns = late;
    if (json)
        bq_verdict_json(stdout, &t, &v);
    else
        bq_verdict_print(stdout, &t, &v);
    bq_trace_free(&t);
    return 0;
}
