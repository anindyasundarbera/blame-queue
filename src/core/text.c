/*
 * The .bqt text event format: one event per line, easy to write by hand for
 * tests and easy to produce from a QNX kernel trace (.kev).
 *
 *   # comment
 *   <ts_ns> <cpu> STATE pid=<p> tid=<t> state=<RUNNING|READY|SEND|REPLY|RECEIVE|...> [prio=<n>]
 *   <ts_ns> <cpu> SEND  pid=<p> tid=<t> rcvid=<r> peer=<server pid> [prio=<n>]
 *   <ts_ns> <cpu> RECV  pid=<p> tid=<t> rcvid=<r> peer=<client pid>
 *   <ts_ns> <cpu> REPLY pid=<p> tid=<t> [rcvid=<r>] [peer=<client pid> ptid=<client tid>]
 *   <ts_ns> <cpu> NAME  pid=<p> tid=<t> name=<name>
 *   <ts_ns> <cpu> LOST  dur=<ns>
 *   <ts_ns> <cpu> MISS  pid=<p> tid=<t> task=<id> start=<ns> deadline=<ns> done=<ns>
 *   <ts_ns> <cpu> END
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "bq/core.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *n; int k; } KINDS[] = {
    {"STATE", BQ_EV_STATE}, {"SEND", BQ_EV_SEND}, {"RECV", BQ_EV_RECV},
    {"REPLY", BQ_EV_REPLY}, {"NAME", BQ_EV_NAME}, {"LOST", BQ_EV_LOST},
    {"MISS", BQ_EV_MISS},   {"END", BQ_EV_END},
};

/* QNX thread state names map onto the solver's states. Everything that is
 * not running, ready or a message-passing block is OTHER-blocked. */
static const struct { const char *n; int s; } STATES[] = {
    {"RUNNING", BQ_ST_RUNNING}, {"READY", BQ_ST_READY},
    {"SEND", BQ_ST_SEND},       {"REPLY", BQ_ST_REPLY},
    {"RECEIVE", BQ_ST_RECEIVE}, {"DEAD", BQ_ST_DEAD},
    {"OTHER", BQ_ST_OTHER},     {"MUTEX", BQ_ST_OTHER},
    {"CONDVAR", BQ_ST_OTHER},   {"SEM", BQ_ST_OTHER},
    {"NANOSLEEP", BQ_ST_OTHER}, {"SIGSUSPEND", BQ_ST_OTHER},
    {"SIGWAITINFO", BQ_ST_OTHER}, {"STOPPED", BQ_ST_OTHER},
    {"JOIN", BQ_ST_OTHER},      {"INTR", BQ_ST_OTHER},
    {"WAITTHREAD", BQ_ST_OTHER}, {"WAITPAGE", BQ_ST_OTHER},
    {"WAITCTX", BQ_ST_OTHER},   {"NET_SEND", BQ_ST_OTHER},
    {"NET_REPLY", BQ_ST_OTHER}, {"STACK", BQ_ST_OTHER},
};

static int parse_state(const char *s)
{
    for (size_t i = 0; i < sizeof(STATES) / sizeof(STATES[0]); i++)
        if (strcmp(STATES[i].n, s) == 0)
            return STATES[i].s;
    return -1;
}

int bq_text_parse_line(const char *line, bq_event *ev)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", line);
    char *p = buf;
    while (isspace((unsigned char)*p))
        p++;
    if (*p == '\0' || *p == '#')
        return 0;

    memset(ev, 0, sizeof(*ev));
    ev->prio = -1;
    ev->rcvid = -1;
    ev->peer_pid = -1;
    ev->peer_tid = -1;

    char *save = NULL;
    char *tok = strtok_r(p, " \t\r\n", &save);
    char *end;
    if (!tok)
        return -1;
    ev->ts_ns = strtoull(tok, &end, 10);
    if (*end)
        return -1;
    tok = strtok_r(NULL, " \t\r\n", &save);
    if (!tok)
        return -1;
    ev->cpu = (int)strtol(tok, &end, 10);
    if (*end)
        return -1;
    tok = strtok_r(NULL, " \t\r\n", &save);
    if (!tok)
        return -1;
    ev->kind = 0;
    for (size_t i = 0; i < sizeof(KINDS) / sizeof(KINDS[0]); i++)
        if (strcmp(KINDS[i].n, tok) == 0)
            ev->kind = KINDS[i].k;
    if (!ev->kind)
        return -1;

    int have_state = 0;
    while ((tok = strtok_r(NULL, " \t\r\n", &save)) != NULL) {
        if (*tok == '#')
            break;
        char *eq = strchr(tok, '=');
        if (!eq)
            return -1;
        *eq = '\0';
        const char *k = tok, *v = eq + 1;
        if (strcmp(k, "name") == 0) {
            snprintf(ev->name, sizeof(ev->name), "%s", v);
            continue;
        }
        if (strcmp(k, "state") == 0) {
            ev->state = parse_state(v);
            if (ev->state < 0)
                return -1;
            have_state = 1;
            continue;
        }
        unsigned long long n = strtoull(v, &end, 10);
        if (*end || *v == '\0')
            return -1;
        if (strcmp(k, "pid") == 0) ev->pid = (int)n;
        else if (strcmp(k, "tid") == 0) ev->tid = (int)n;
        else if (strcmp(k, "prio") == 0) ev->prio = (int)n;
        else if (strcmp(k, "rcvid") == 0) ev->rcvid = (int)n;
        else if (strcmp(k, "peer") == 0) ev->peer_pid = (int)n;
        else if (strcmp(k, "ptid") == 0) ev->peer_tid = (int)n;
        else if (strcmp(k, "task") == 0) ev->task_id = (int)n;
        else if (strcmp(k, "dur") == 0 || strcmp(k, "start") == 0) ev->a = n;
        else if (strcmp(k, "deadline") == 0) ev->b = n;
        else if (strcmp(k, "done") == 0) ev->c = n;
        else return -1;
    }
    if (ev->kind == BQ_EV_STATE && !have_state)
        return -1;
    return 1;
}

int bq_text_load(FILE *in, bq_trace *t)
{
    char line[512];
    long lineno = 0;
    uint64_t prev = 0;
    while (fgets(line, sizeof(line), in)) {
        lineno++;
        bq_event ev;
        int r = bq_text_parse_line(line, &ev);
        if (r == 0)
            continue;
        if (r < 0) {
            fprintf(stderr, "blame: line %ld: cannot parse: %s", lineno, line);
            return -1;
        }
        if (ev.ts_ns < prev) {
            fprintf(stderr, "blame: line %ld: timestamps go backwards\n", lineno);
            return -1;
        }
        prev = ev.ts_ns;
        if (bq_trace_apply(t, &ev) < 0) {
            fprintf(stderr, "blame: out of memory\n");
            return -1;
        }
    }
    bq_trace_close(t);
    return 0;
}

static const char *state_token(int s)
{
    switch (s) {
    case BQ_ST_RUNNING: return "RUNNING";
    case BQ_ST_READY:   return "READY";
    case BQ_ST_SEND:    return "SEND";
    case BQ_ST_REPLY:   return "REPLY";
    case BQ_ST_RECEIVE: return "RECEIVE";
    case BQ_ST_DEAD:    return "DEAD";
    default:            return "OTHER";
    }
}

void bq_text_write(FILE *out, const bq_event *ev)
{
    fprintf(out, "%llu %d ", (unsigned long long)ev->ts_ns, ev->cpu);
    switch (ev->kind) {
    case BQ_EV_STATE:
        fprintf(out, "STATE pid=%d tid=%d state=%s", ev->pid, ev->tid,
                state_token(ev->state));
        if (ev->prio >= 0)
            fprintf(out, " prio=%d", ev->prio);
        break;
    case BQ_EV_SEND:
        fprintf(out, "SEND pid=%d tid=%d rcvid=%d peer=%d", ev->pid, ev->tid,
                ev->rcvid, ev->peer_pid);
        break;
    case BQ_EV_RECV:
        fprintf(out, "RECV pid=%d tid=%d rcvid=%d peer=%d", ev->pid, ev->tid,
                ev->rcvid, ev->peer_pid);
        break;
    case BQ_EV_REPLY:
        fprintf(out, "REPLY pid=%d tid=%d", ev->pid, ev->tid);
        if (ev->rcvid >= 0)
            fprintf(out, " rcvid=%d", ev->rcvid);
        if (ev->peer_pid >= 0 && ev->peer_tid >= 0)
            fprintf(out, " peer=%d ptid=%d", ev->peer_pid, ev->peer_tid);
        break;
    case BQ_EV_NAME:
        fprintf(out, "NAME pid=%d tid=%d name=%s", ev->pid, ev->tid, ev->name);
        break;
    case BQ_EV_LOST:
        fprintf(out, "LOST dur=%llu", (unsigned long long)ev->a);
        break;
    case BQ_EV_MISS:
        fprintf(out, "MISS pid=%d tid=%d task=%d start=%llu deadline=%llu done=%llu",
                ev->pid, ev->tid, ev->task_id, (unsigned long long)ev->a,
                (unsigned long long)ev->b, (unsigned long long)ev->c);
        break;
    default:
        fprintf(out, "END");
        break;
    }
    fputc('\n', out);
}
