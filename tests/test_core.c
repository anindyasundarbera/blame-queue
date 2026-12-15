/*
 * Host unit tests for the Blame-Queue core.
 * Usage: test_core <dir with .bqt traces>
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <stdlib.h>
#include <string.h>

static int failures, checks;
static const char *tracedir;

#define CHECK(cond)                                                            \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                      \
    } while (0)

/* ---- helpers ------------------------------------------------------------ */

typedef struct {
    bq_event *ev;
    int n;
} evlist;

static evlist read_events(const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", tracedir, name);
    FILE *f = fopen(path, "r");
    evlist l = {0, 0};
    if (!f) {
        perror(path);
        exit(1);
    }
    char line[512];
    int cap = 0;
    while (fgets(line, sizeof(line), f)) {
        bq_event e;
        int r = bq_text_parse_line(line, &e);
        if (r < 0) {
            fprintf(stderr, "bad line in %s: %s", name, line);
            exit(1);
        }
        if (r == 0)
            continue;
        if (l.n == cap) {
            cap = cap ? cap * 2 : 64;
            l.ev = realloc(l.ev, (size_t)cap * sizeof(bq_event));
        }
        l.ev[l.n++] = e;
    }
    fclose(f);
    return l;
}

static void build(bq_trace *t, const bq_event *ev, int n)
{
    bq_trace_init(t);
    for (int i = 0; i < n; i++)
        bq_trace_apply(t, &ev[i]);
    bq_trace_close(t);
}

static int load(bq_trace *t, const char *name)
{
    evlist l = read_events(name);
    build(t, l.ev, l.n);
    free(l.ev);
    return 0;
}

static const bq_hop *find_hop(const bq_verdict *v, const bq_trace *t, int depth,
                              const char *thread, int reason, const char *blocker)
{
    for (int i = 0; i < v->nhops; i++) {
        const bq_hop *h = &v->hops[i];
        if (h->depth != depth || h->reason != reason)
            continue;
        if (strcmp(t->threads[h->thread].name, thread) != 0)
            continue;
        if (blocker && (h->blocker < 0 || strcmp(t->threads[h->blocker].name, blocker)))
            continue;
        return h;
    }
    return NULL;
}

/* ---- tests -------------------------------------------------------------- */

static void test_text_parser(void)
{
    bq_event e;
    CHECK(bq_text_parse_line("# comment", &e) == 0);
    CHECK(bq_text_parse_line("   ", &e) == 0);
    CHECK(bq_text_parse_line("10 0 STATE pid=1 tid=2 state=MUTEX prio=9", &e) == 1);
    CHECK(e.kind == BQ_EV_STATE && e.state == BQ_ST_OTHER && e.prio == 9 && e.tid == 2);
    CHECK(bq_text_parse_line("10 0 STATE pid=1 tid=2", &e) == -1);      /* no state */
    CHECK(bq_text_parse_line("10 0 BOGUS pid=1", &e) == -1);
    CHECK(bq_text_parse_line("10 0 STATE pid=x tid=2 state=READY", &e) == -1);
    CHECK(bq_text_parse_line("10 0 STATE pid=1 tid=2 state=NOPE", &e) == -1);
    CHECK(bq_text_parse_line("5 1 SEND pid=1 tid=1 rcvid=3 peer=9", &e) == 1);
    CHECK(e.kind == BQ_EV_SEND && e.rcvid == 3 && e.peer_pid == 9 && e.cpu == 1);
}

static void test_pi_off_names_the_hog(void)
{
    bq_trace t;
    load(&t, "inversion_pi_off.bqt");
    int ctrl = bq_thread_lookup(&t, "ctrl");
    CHECK(ctrl >= 0);
    const bq_miss *m = bq_last_miss(&t, ctrl);
    CHECK(m != NULL);
    if (!m || ctrl < 0) {
        bq_trace_free(&t);
        return;
    }
    bq_verdict v;
    CHECK(bq_solve(&t, ctrl, m->start, m->done, &v) == 0);
    CHECK(v.culprit >= 0 && strcmp(t.threads[v.culprit].name, "hog") == 0);
    CHECK(v.culprit_prio == 20);
    CHECK(v.culprit_ns == 340000);
    CHECK(v.run_ns == 72000);
    CHECK(v.delay_ns == 380000);
    CHECK(v.share_pct == 89);
    CHECK(v.confidence_high);
    CHECK(v.unexplained_ns == 0);

    const bq_hop *h0 = find_hop(&v, &t, 0, "ctrl", BQ_R_BLOCKED_ON, "iosrv");
    CHECK(h0 && h0->state == BQ_ST_REPLY && h0->delay_ns == 380000 && h0->blocker_prio == 15);
    const bq_hop *h1 = find_hop(&v, &t, 1, "iosrv", BQ_R_READY_BEHIND, "hog");
    CHECK(h1 && h1->delay_ns == 340000 && h1->prio == 15);
    const bq_hop *h2 = find_hop(&v, &t, 1, "iosrv", BQ_R_SERVING, NULL);
    CHECK(h2 && h2->delay_ns == 40000);

    /* The on-time first cycle has no culprit. */
    CHECK(bq_solve(&t, ctrl, 0, 112000, &v) == 0);
    CHECK(v.culprit < 0);
    CHECK(v.delay_ns == 40000);
    bq_trace_free(&t);
}

static void test_pi_on_has_no_miss(void)
{
    bq_trace t;
    load(&t, "inversion_pi_on.bqt");
    int ctrl = bq_thread_lookup(&t, "ctrl");
    CHECK(ctrl >= 0);
    CHECK(bq_last_miss(&t, ctrl) == NULL);
    bq_verdict v;
    CHECK(bq_solve(&t, ctrl, 1000000, 1112000, &v) == 0);
    CHECK(v.culprit < 0);
    CHECK(v.delay_ns == 40000);
    CHECK(v.confidence_high);

    bq_stats s;
    bq_stats_compute(&t, ctrl, 1000000, 1112000, &s);
    CHECK(s.ns[BQ_ST_REPLY] == 40000);
    CHECK(s.ns[BQ_ST_RUNNING] == 72000);
    bq_trace_free(&t);
}

static void test_stats_pi_off(void)
{
    bq_trace t;
    load(&t, "inversion_pi_off.bqt");
    int srv = bq_thread_lookup(&t, "iosrv");
    bq_stats s;
    bq_stats_compute(&t, srv, 1000000, 1452000, &s);
    CHECK(s.ns[BQ_ST_READY] == 340000);
    CHECK(s.ns[BQ_ST_RUNNING] == 40000);
    CHECK(s.ns[BQ_ST_RECEIVE] == 20000 + 52000);
    CHECK(s.lost_ns == 0);
    bq_trace_free(&t);
}

static void test_lossy_trace_is_low_confidence(void)
{
    bq_trace t;
    load(&t, "inversion_lossy.bqt");
    int ctrl = bq_thread_lookup(&t, "ctrl");
    const bq_miss *m = bq_last_miss(&t, ctrl);
    CHECK(m != NULL);
    if (!m) {
        bq_trace_free(&t);
        return;
    }
    bq_verdict v;
    CHECK(bq_solve(&t, ctrl, m->start, m->done, &v) == 0);
    CHECK(!v.confidence_high);
    CHECK(v.lost_ns > 0);
    CHECK(v.unexplained_ns > 0);
    bq_trace_free(&t);
}

static void test_weak_culprit_is_low_confidence(void)
{
    bq_trace t;
    load(&t, "weak_culprit.bqt");
    int ctrl = bq_thread_lookup(&t, "ctrl");
    CHECK(ctrl >= 0);
    bq_verdict v;
    CHECK(bq_solve(&t, ctrl, 0, 250000, &v) == 0);
    CHECK(v.culprit >= 0 && strcmp(t.threads[v.culprit].name, "hog") == 0);
    CHECK(v.culprit_ns == 1000);
    CHECK(v.delay_ns == 100000);
    CHECK(v.share_pct == 1);
    CHECK(v.unexplained_ns == 0);
    CHECK(v.lost_ns == 0);
    CHECK(!v.confidence_high);
    bq_trace_free(&t);
}

/* ctrl -> fs -> disk, and disk is preempted by hog. Two CPUs, with an
 * unrelated busy thread on CPU 1 that must not be charged for time when the
 * waiting thread could not have used CPU 1 anyway... it is charged only in
 * proportion, so hog must still be the culprit. */
static void test_nested_servers(void)
{
    const char *lines[] = {
        "0 0 NAME pid=1 tid=1 name=ctrl",
        "0 0 NAME pid=2 tid=1 name=fs",
        "0 0 NAME pid=3 tid=1 name=disk",
        "0 0 NAME pid=4 tid=1 name=hog",
        "0 0 STATE pid=2 tid=1 state=RECEIVE prio=12",
        "0 0 STATE pid=3 tid=1 state=RECEIVE prio=10",
        "0 0 STATE pid=4 tid=1 state=NANOSLEEP prio=20",
        "0 0 STATE pid=1 tid=1 state=RUNNING prio=40",
        "100 0 SEND pid=1 tid=1 rcvid=1 peer=2",
        "100 0 STATE pid=1 tid=1 state=SEND prio=40",
        "100 0 STATE pid=2 tid=1 state=RUNNING prio=12",
        "100 0 RECV pid=2 tid=1 rcvid=1 peer=1",
        "100 0 STATE pid=1 tid=1 state=REPLY prio=40",
        "200 0 SEND pid=2 tid=1 rcvid=5 peer=3",
        "200 0 STATE pid=2 tid=1 state=SEND prio=12",
        "200 0 RECV pid=3 tid=1 rcvid=5 peer=2",
        "200 0 STATE pid=2 tid=1 state=REPLY prio=12",
        "200 0 STATE pid=3 tid=1 state=READY prio=10",
        "200 0 STATE pid=4 tid=1 state=RUNNING prio=20",
        "1200 0 STATE pid=4 tid=1 state=NANOSLEEP prio=20",
        "1200 0 STATE pid=3 tid=1 state=RUNNING prio=10",
        "1300 0 REPLY pid=3 tid=1 rcvid=5",
        "1300 0 STATE pid=3 tid=1 state=RECEIVE prio=10",
        "1300 0 STATE pid=2 tid=1 state=RUNNING prio=12",
        "1400 0 REPLY pid=2 tid=1 rcvid=1",
        "1400 0 STATE pid=2 tid=1 state=RECEIVE prio=12",
        "1400 0 STATE pid=1 tid=1 state=RUNNING prio=40",
        "1500 0 STATE pid=1 tid=1 state=NANOSLEEP prio=40",
        "2000 0 END",
    };
    int n = (int)(sizeof(lines) / sizeof(lines[0]));
    bq_event *ev = calloc((size_t)n, sizeof(bq_event));
    int k = 0;
    for (int i = 0; i < n; i++)
        if (bq_text_parse_line(lines[i], &ev[k]) == 1)
            k++;
    bq_trace t;
    build(&t, ev, k);
    free(ev);

    int ctrl = bq_thread_lookup(&t, "ctrl");
    bq_verdict v;
    CHECK(bq_solve(&t, ctrl, 0, 1500, &v) == 0);
    CHECK(v.culprit >= 0 && strcmp(t.threads[v.culprit].name, "hog") == 0);
    CHECK(v.culprit_ns == 1000);
    CHECK(v.delay_ns == 1300);
    CHECK(find_hop(&v, &t, 0, "ctrl", BQ_R_BLOCKED_ON, "fs") != NULL);
    CHECK(find_hop(&v, &t, 1, "fs", BQ_R_BLOCKED_ON, "disk") != NULL);
    const bq_hop *h = find_hop(&v, &t, 2, "disk", BQ_R_READY_BEHIND, "hog");
    CHECK(h && h->delay_ns == 1000);
    CHECK(v.confidence_high);
    bq_trace_free(&t);
}

/* Fault injection: drop events at random from the PI-off trace and replace
 * each with a LOST marker, as the kernel does on a buffer overrun. The solver
 * may lose the culprit, but it must never name a wrong one with HIGH
 * confidence. */
static unsigned long long rng_state = 0x9E3779B97F4A7C15ULL;
static unsigned rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (unsigned)(rng_state >> 11);
}

static void test_fault_injection(void)
{
    evlist l = read_events("inversion_pi_off.bqt");
    bq_event *out = calloc((size_t)l.n * 2, sizeof(bq_event));
    int trials = 500, wrong_high = 0, right_high = 0, low = 0;
    for (int trial = 0; trial < trials; trial++) {
        int pct = 5 + (int)(rnd() % 26); /* drop 5..30% */
        int k = 0;
        for (int i = 0; i < l.n; i++) {
            int keep = l.ev[i].kind == BQ_EV_END || (int)(rnd() % 100) >= pct;
            if (keep) {
                out[k++] = l.ev[i];
                continue;
            }
            uint64_t next = i + 1 < l.n ? l.ev[i + 1].ts_ns : l.ev[i].ts_ns;
            bq_event lost;
            memset(&lost, 0, sizeof(lost));
            lost.kind = BQ_EV_LOST;
            lost.ts_ns = l.ev[i].ts_ns;
            lost.a = next > l.ev[i].ts_ns ? next - l.ev[i].ts_ns : 1;
            out[k++] = lost;
        }
        bq_trace t;
        build(&t, out, k);
        int ctrl = bq_thread_find(&t, 100, 1);
        if (ctrl < 0) {
            low++;
            bq_trace_free(&t);
            continue;
        }
        bq_verdict v;
        if (bq_solve(&t, ctrl, 1000000, 1452000, &v) == 0 && v.confidence_high) {
            int hog = v.culprit >= 0 && t.threads[v.culprit].pid == 300;
            if (hog)
                right_high++;
            else if (v.delay_ns > 0)
                wrong_high++;
        } else {
            low++;
        }
        bq_trace_free(&t);
    }
    printf("fault injection: %d trials, %d correct HIGH, %d LOW/unexplained, %d wrong HIGH\n",
           trials, right_high, low, wrong_high);
    CHECK(wrong_high == 0);
    free(out);
    free(l.ev);
}

int main(int argc, char **argv)
{
    tracedir = argc > 1 ? argv[1] : "tests/traces";
    test_text_parser();
    test_pi_off_names_the_hog();
    test_pi_on_has_no_miss();
    test_stats_pi_off();
    test_lossy_trace_is_low_confidence();
    test_weak_culprit_is_low_confidence();
    test_nested_servers();
    test_fault_injection();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
