/*
 * Host tests for the /dev/blame logic: access policy, why/stats/mark, ring
 * trimming and the verdict cache.
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/service.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond)                                                            \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        }                                                                      \
    } while (0)

#define BLAMERS 120

static const bq_caller ROOT   = {.uid = 0,    .gid = 0,    .pid = 1,   .tid = 1};
static const bq_caller MEMBER = {.uid = 1001, .gid = 100,  .ngroups = 2,
                                 .groups = {100, BLAMERS}, .pid = 555, .tid = 1};
static const bq_caller STRANGER = {.uid = 1002, .gid = 100, .pid = 556, .tid = 1};
static const bq_caller CTRL_SELF = {.uid = 1003, .gid = 100, .pid = 100, .tid = 1};

static void feed_file(bq_service *s, const char *path, int replay)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        exit(1);
    }
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        bq_event ev;
        if (bq_text_parse_line(line, &ev) == 1) {
            /* In live mode, misses arrive through /dev/blame/mark instead. */
            if (!replay && ev.kind == BQ_EV_MISS)
                continue;
            bq_svc_ingest(s, &ev);
        }
    }
    fclose(f);
    if (replay)
        bq_svc_finish_replay(s);
}

static void test_policy(void)
{
    bq_service s;
    bq_svc_init(&s, BLAMERS, 10);
    CHECK(bq_svc_may_inspect(&s, &ROOT, 100));
    CHECK(bq_svc_may_inspect(&s, &MEMBER, 100));
    CHECK(!bq_svc_may_inspect(&s, &STRANGER, 100));
    CHECK(bq_svc_may_inspect(&s, &STRANGER, STRANGER.pid));
    CHECK(bq_svc_may_inspect(&s, &CTRL_SELF, 100));
    bq_svc_free(&s);
}

static void test_replay_why(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/inversion_pi_off.bqt", dir);
    bq_service s;
    bq_svc_init(&s, BLAMERS, 10);
    feed_file(&s, path, 1);

    union bq_why_msg m;
    memset(&m, 0, sizeof(m));
    snprintf(m.req.name, sizeof(m.req.name), "ctrl");
    m.req.flags = BQ_WHY_LAST_MISS;
    CHECK(bq_svc_why(&s, &ROOT, &m.req, &m.rep) == 0);
    CHECK(m.rep.culprit_pid == 300);
    CHECK(m.rep.share_pct == 89);
    CHECK(m.rep.confidence_high == 1);
    CHECK(m.rep.late_ns == 52000);
    CHECK(strstr(m.rep.text, "culprit: hog (prio 20)") != NULL);

    /* A stranger may not look at ctrl; ctrl may look at itself. */
    memset(&m, 0, sizeof(m));
    snprintf(m.req.name, sizeof(m.req.name), "ctrl");
    m.req.flags = BQ_WHY_LAST_MISS;
    CHECK(bq_svc_why(&s, &STRANGER, &m.req, &m.rep) == EACCES);
    memset(&m, 0, sizeof(m));
    m.req.pid = 100;
    m.req.flags = BQ_WHY_LAST_MISS | BQ_WHY_JSON;
    CHECK(bq_svc_why(&s, &CTRL_SELF, &m.req, &m.rep) == 0);
    CHECK(strncmp(m.rep.text, "{\"victim\":\"ctrl\"", 16) == 0);

    /* Unknown thread, and a thread with no miss. */
    memset(&m, 0, sizeof(m));
    snprintf(m.req.name, sizeof(m.req.name), "nobody");
    CHECK(bq_svc_why(&s, &ROOT, &m.req, &m.rep) == ENOENT);
    memset(&m, 0, sizeof(m));
    snprintf(m.req.name, sizeof(m.req.name), "hog");
    m.req.flags = BQ_WHY_LAST_MISS;
    CHECK(bq_svc_why(&s, &ROOT, &m.req, &m.rep) == ENODATA);

    union bq_stats_msg st;
    memset(&st, 0, sizeof(st));
    snprintf(st.req.name, sizeof(st.req.name), "ctrl");
    st.req.t0_ns = 1000000;
    st.req.t1_ns = 1452000;
    CHECK(bq_svc_stats(&s, &MEMBER, &st.req, &st.rep) == 0);
    CHECK(st.rep.ns[BQ_ST_REPLY] == 380000);
    CHECK(st.rep.ns[BQ_ST_RUNNING] == 72000);
    CHECK(bq_svc_stats(&s, &STRANGER, &st.req, &st.rep) == EACCES);

    char dump[8192];
    bq_svc_dump(&s, &ROOT, dump, sizeof(dump));
    CHECK(strstr(dump, "culprit: hog") != NULL);
    bq_svc_dump(&s, &STRANGER, dump, sizeof(dump));
    CHECK(strstr(dump, "culprit: hog") == NULL);

    struct bq_window_msg w = {.ring_seconds = 30};
    CHECK(bq_svc_set_window(&s, &MEMBER, &w) == EPERM);
    CHECK(bq_svc_set_window(&s, &ROOT, &w) == 0);
    w.ring_seconds = 0;
    CHECK(bq_svc_set_window(&s, &ROOT, &w) == EINVAL);
    bq_svc_free(&s);
}

/* Live mode: the miss is reported through MARK before the trace has caught
 * up; the verdict appears once the trace covers the window. */
static void test_live_mark(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/inversion_pi_off.bqt", dir);
    bq_service s;
    bq_svc_init(&s, BLAMERS, 10);

    struct bq_mark_msg ok = {.task_id = 1, .period_start_ns = 0,
                             .deadline_ns = 400000, .done_ns = 112000};
    CHECK(bq_svc_mark(&s, &CTRL_SELF, &ok) == 0);
    CHECK(ok.missed == 0);

    struct bq_mark_msg miss = {.task_id = 1, .period_start_ns = 1000000,
                               .deadline_ns = 1400000, .done_ns = 1452000};
    CHECK(bq_svc_mark(&s, &CTRL_SELF, &miss) == 0);
    CHECK(miss.missed == 1);

    struct bq_mark_msg bad = {.task_id = 1, .period_start_ns = 5, .deadline_ns = 1,
                              .done_ns = 9};
    CHECK(bq_svc_mark(&s, &CTRL_SELF, &bad) == EINVAL);

    union bq_why_msg m;
    memset(&m, 0, sizeof(m));
    m.req.pid = 100;
    m.req.flags = BQ_WHY_LAST_MISS;
    CHECK(bq_svc_why(&s, &CTRL_SELF, &m.req, &m.rep) == ENOENT); /* no trace yet */

    feed_file(&s, path, 0);
    memset(&m, 0, sizeof(m));
    m.req.pid = 100;
    m.req.flags = BQ_WHY_LAST_MISS;
    CHECK(bq_svc_why(&s, &CTRL_SELF, &m.req, &m.rep) == 0);
    CHECK(m.rep.culprit_pid == 300);
    CHECK(s.misses[0].solved == 1);
    CHECK(strstr(s.misses[0].text, "culprit: hog") != NULL);
    bq_svc_free(&s);
}

/* The ring keeps memory bounded; old verdicts survive as cached text. */
static void test_ring_trim(void)
{
    bq_service s;
    bq_svc_init(&s, BLAMERS, 1); /* 1 s ring */
    const uint64_t P = 1000000;  /* 1 ms period */
    bq_event e;
    memset(&e, 0, sizeof(e));
    e.kind = BQ_EV_NAME; e.pid = 100; e.tid = 1; e.prio = -1;
    snprintf(e.name, sizeof(e.name), "ctrl");
    bq_svc_ingest(&s, &e);
    memset(&e, 0, sizeof(e));
    e.kind = BQ_EV_NAME; e.pid = 300; e.tid = 1; e.prio = -1;
    snprintf(e.name, sizeof(e.name), "hog");
    bq_svc_ingest(&s, &e);

    for (uint64_t c = 0; c < 5000; c++) { /* 5 s of 1 ms cycles */
        uint64_t t = c * P;
        bq_event a = {.ts_ns = t, .kind = BQ_EV_STATE, .pid = 100, .tid = 1,
                      .prio = 30, .state = BQ_ST_RUNNING};
        bq_event b = {.ts_ns = t, .kind = BQ_EV_STATE, .pid = 300, .tid = 1,
                      .prio = 20, .state = BQ_ST_READY};
        bq_event d = {.ts_ns = t + 100000, .kind = BQ_EV_STATE, .pid = 100, .tid = 1,
                      .prio = 30, .state = BQ_ST_OTHER};
        bq_event g = {.ts_ns = t + 100000, .kind = BQ_EV_STATE, .pid = 300, .tid = 1,
                      .prio = 20, .state = BQ_ST_RUNNING};
        bq_svc_ingest(&s, &a);
        bq_svc_ingest(&s, &b);
        if (c == 10) {
            /* In cycle 10 ctrl was kept READY for 300 us by the hog. */
            bq_event r = {.ts_ns = t + 1, .kind = BQ_EV_STATE, .pid = 100, .tid = 1,
                          .prio = 30, .state = BQ_ST_READY};
            bq_event h = {.ts_ns = t + 1, .kind = BQ_EV_STATE, .pid = 300, .tid = 1,
                          .prio = 20, .state = BQ_ST_RUNNING};
            bq_event r2 = {.ts_ns = t + 300001, .kind = BQ_EV_STATE, .pid = 100,
                           .tid = 1, .prio = 30, .state = BQ_ST_RUNNING};
            bq_event h2 = {.ts_ns = t + 300001, .kind = BQ_EV_STATE, .pid = 300,
                           .tid = 1, .prio = 20, .state = BQ_ST_READY};
            bq_event d2 = {.ts_ns = t + 400001, .kind = BQ_EV_STATE, .pid = 100,
                           .tid = 1, .prio = 30, .state = BQ_ST_OTHER};
            bq_event g2 = {.ts_ns = t + 400001, .kind = BQ_EV_STATE, .pid = 300,
                           .tid = 1, .prio = 20, .state = BQ_ST_RUNNING};
            bq_svc_ingest(&s, &r);
            bq_svc_ingest(&s, &h);
            bq_svc_ingest(&s, &r2);
            bq_svc_ingest(&s, &h2);
            bq_svc_ingest(&s, &d2);
            bq_svc_ingest(&s, &g2);
            struct bq_mark_msg mk = {.task_id = 7, .period_start_ns = t,
                                     .deadline_ns = t + 200000, .done_ns = t + 400001};
            bq_svc_mark(&s, &CTRL_SELF, &mk);
            CHECK(mk.missed == 1);
            continue;
        }
        bq_svc_ingest(&s, &d);
        bq_svc_ingest(&s, &g);
    }
    CHECK(s.trace.horizon > 3 * 1000000000ULL);
    int ctrl = bq_thread_find(&s.trace, 100, 1);
    CHECK(ctrl >= 0 && s.trace.threads[ctrl].nspans < 2 * 1300);

    union bq_why_msg m;
    memset(&m, 0, sizeof(m));
    m.req.pid = 100;
    m.req.flags = BQ_WHY_LAST_MISS;
    CHECK(bq_svc_why(&s, &CTRL_SELF, &m.req, &m.rep) == 0); /* from the cache */
    CHECK(m.rep.culprit_pid == 300);
    CHECK(strstr(m.rep.text, "culprit: hog") != NULL);
    m.req.flags = BQ_WHY_LAST_MISS | BQ_WHY_JSON;
    CHECK(bq_svc_why(&s, &CTRL_SELF, &m.req, &m.rep) == ENODATA); /* raw data gone */
    bq_svc_free(&s);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/traces";
    test_policy();
    test_replay_why(dir);
    test_live_mark(dir);
    test_ring_trim();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
