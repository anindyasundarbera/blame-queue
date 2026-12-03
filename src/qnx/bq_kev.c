/*
 * bq-kev: convert a QNX 8.0 kernel trace (.kev, from tracelogger) into
 * Blame-Queue events (.bqt) using libtraceparser.
 *
 *   bq-kev [-c cycles_per_sec] [-o offset_ns] trace.kev > trace.bqt
 *
 * Record a trace in wide mode, with kernel calls, interrupts and system events
 * filtered out to keep it small:
 *
 *   tracelogger -w -s 6 -F1 -F2 -F7 -f /tmp/bq.kev
 *
 * Event payloads are taken from the QNX 8.0 SAT User's Guide, "Current Trace
 * Events and Data" (wide mode):
 *   _NTO_TRACE_THREAD  _NTO_TRACE_TH<state>   pid, tid, priority, policy
 *   _NTO_TRACE_PROCESS _NTO_TRACE_PROCTHREAD_NAME  pid, tid, name
 *   _NTO_TRACE_PROCESS _NTO_TRACE_PROCCREATE_NAME  ppid, pid, name
 *   _NTO_TRACE_COMM    _NTO_TRACE_COMM_SMSG   rcvid, pid
 *   _NTO_TRACE_COMM    _NTO_TRACE_COMM_RMSG   rcvid, pid
 *   _NTO_TRACE_COMM    _NTO_TRACE_COMM_REPLY  tid, pid
 *   _NTO_TRACE_CONTROL _NTO_TRACE_CONTROLTIME msbtime, lsbtime
 *   _NTO_TRACE_CONTROL _NTO_TRACE_CONTROLDROPPED dropped_events
 *
 * COMM events don't say which thread emitted them, so we use the thread that
 * the trace last showed RUNNING on that CPU. For a reply that is the server
 * (only a running thread can call MsgReply()), which is why the solver's main
 * edge comes from REPLY: it names the server and the client it unblocks.
 *
 * Timestamps: the callback gets the low 32 bits of ClockCycles(); the high
 * bits come from CONTROLTIME events and wrap-around. We convert cycles to ns
 * and then shift onto CLOCK_MONOTONIC using the "blame-sync" user events that
 * blame-resmgr inserts once a second, so trace times line up with the
 * deadline reports on /dev/blame/mark.
 *
 * Two passes over the file: the first finds the clock offset, the second
 * converts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/syspage.h>
#include <sys/trace.h>
#include <sys/traceparser.h>

#include "bq/core.h"
#include "bq/trace_codes.h"

#define MAX_CPUS 64

typedef struct {
    int pass;                 /* 0: read header, 1: find offset, 2: convert */
    uint64_t cps;             /* ClockCycles() per second used for conversion */
    uint64_t hdr_cps;         /* from the trace header, 0 if not found */
    uint32_t msb, last_lsb;
    int have_time;
    int64_t offset_ns;        /* add to trace ns to get CLOCK_MONOTONIC ns */
    int have_offset, offset_fixed;
    int run_pid[MAX_CPUS], run_tid[MAX_CPUS];
    int dropped_pending;
    uint64_t dropped_at;
    uint64_t last_out;
    long nout, nsync, nmiss, nrmsg_skipped;
} conv_t;

static conv_t C;

typedef struct {
    int kind;      /* bq_event_kind, or one of the specials below */
    int state;     /* for BQ_EV_STATE */
} evdesc;

enum { SP_TIME = 100, SP_DROPPED, SP_PROCNAME, SP_THNAME, SP_USER_SYNC, SP_USER_MISS };

/* ---- time ---------------------------------------------------------------- */

static uint64_t cycles_to_ns(uint64_t cyc)
{
    uint64_t s = cyc / C.cps, r = cyc % C.cps;
    return s * 1000000000ULL + r * 1000000000ULL / C.cps;
}

static uint64_t event_ns(unsigned lsb)
{
    if (C.cps == 0)
        C.cps = 1000000000ULL;
    if (C.have_time && lsb < C.last_lsb && C.last_lsb - lsb > 0x80000000u)
        C.msb++; /* low word wrapped without a CONTROLTIME event */
    C.last_lsb = lsb;
    C.have_time = 1;
    uint64_t cyc = ((uint64_t)C.msb << 32) | lsb;
    int64_t ns = (int64_t)cycles_to_ns(cyc) + C.offset_ns;
    return ns < 0 ? 0 : (uint64_t)ns;
}

/* ---- output ---------------------------------------------------------------- */

static void out(bq_event *ev)
{
    if (C.pass != 2)
        return;
    if (ev->ts_ns < C.last_out)
        ev->ts_ns = C.last_out; /* keep the stream ordered */
    if (C.dropped_pending && ev->kind != BQ_EV_LOST) {
        bq_event lost;
        memset(&lost, 0, sizeof(lost));
        lost.kind = BQ_EV_LOST;
        lost.ts_ns = C.dropped_at < ev->ts_ns ? C.dropped_at : ev->ts_ns;
        lost.a = ev->ts_ns > lost.ts_ns ? ev->ts_ns - lost.ts_ns : 1;
        lost.pid = lost.tid = -1;
        bq_text_write(stdout, &lost);
        C.dropped_pending = 0;
    }
    bq_text_write(stdout, ev);
    C.last_out = ev->ts_ns;
    C.nout++;
}

static void init_ev(bq_event *ev, uint64_t ts, int cpu, int kind)
{
    memset(ev, 0, sizeof(*ev));
    ev->ts_ns = ts;
    ev->cpu = cpu;
    ev->kind = kind;
    ev->prio = -1;
    ev->rcvid = -1;
    ev->peer_pid = -1;
    ev->peer_tid = -1;
}

/* Copy a string payload out of the event's data words. */
static void payload_str(const unsigned *d, unsigned n, unsigned skip, char *buf, size_t len)
{
    size_t bytes = n > skip ? (size_t)(n - skip) * sizeof(unsigned) : 0;
    if (bytes >= len)
        bytes = len - 1;
    memcpy(buf, (const char *)(d + skip), bytes);
    buf[bytes] = '\0';
}

/* Names in .bqt can't contain spaces. */
static void sanitize(char *s)
{
    for (; *s; s++)
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '=')
            *s = '_';
}

/* ---- the one callback ------------------------------------------------------ */

static int on_event(struct traceparser_state *tp, void *userdata, unsigned header,
                    unsigned timestamp, unsigned *d, unsigned n)
{
    (void)tp;
    const evdesc *ed = userdata;
    int cpu = (int)_NTO_TRACE_GETCPU(header);
    if (cpu < 0 || cpu >= MAX_CPUS)
        cpu = 0;

    if (ed->kind == SP_TIME) {
        if (n >= 2) {
            C.msb = d[0];
            C.last_lsb = d[1];
            C.have_time = 1;
        }
        return 0;
    }
    uint64_t ts = event_ns(timestamp);
    bq_event ev;

    switch (ed->kind) {
    case BQ_EV_STATE:
        if (n < 2)
            return 0;
        init_ev(&ev, ts, cpu, BQ_EV_STATE);
        ev.pid = (int)d[0];
        ev.tid = (int)d[1];
        ev.state = ed->state;
        if (n >= 3)
            ev.prio = (int)d[2];
        if (ed->state == BQ_ST_RUNNING) {
            C.run_pid[cpu] = ev.pid;
            C.run_tid[cpu] = ev.tid;
        }
        out(&ev);
        return 0;

    case BQ_EV_SEND: /* SMSG: rcvid, pid — emitted by the sender */
        if (n < 2 || !C.run_pid[cpu])
            return 0;
        init_ev(&ev, ts, cpu, BQ_EV_SEND);
        ev.pid = C.run_pid[cpu];
        ev.tid = C.run_tid[cpu];
        ev.rcvid = (int)d[0];
        if ((int)d[1] != ev.pid)
            ev.peer_pid = (int)d[1];
        out(&ev);
        return 0;

    case BQ_EV_RECV: /* RMSG: rcvid, pid (the sender) */
        if (n < 2 || !C.run_pid[cpu])
            return 0;
        /* If the server was already waiting, the message is delivered while
         * the sender is still the running thread: we can't name the server
         * from this event. The REPLY will. */
        if (C.run_pid[cpu] == (int)d[1]) {
            C.nrmsg_skipped++;
            return 0;
        }
        init_ev(&ev, ts, cpu, BQ_EV_RECV);
        ev.pid = C.run_pid[cpu];
        ev.tid = C.run_tid[cpu];
        ev.rcvid = (int)d[0];
        ev.peer_pid = (int)d[1];
        out(&ev);
        return 0;

    case BQ_EV_REPLY: /* REPLY: tid, pid of the client — emitted by the server */
        if (n < 2 || !C.run_pid[cpu])
            return 0;
        init_ev(&ev, ts, cpu, BQ_EV_REPLY);
        ev.pid = C.run_pid[cpu];
        ev.tid = C.run_tid[cpu];
        ev.peer_tid = (int)d[0];
        ev.peer_pid = (int)d[1];
        out(&ev);
        return 0;

    case SP_DROPPED:
        if (!C.dropped_pending) {
            C.dropped_pending = 1;
            C.dropped_at = ts;
        }
        return 0;

    case SP_THNAME: /* pid, tid, name */
        if (n < 3)
            return 0;
        init_ev(&ev, ts, cpu, BQ_EV_NAME);
        ev.pid = (int)d[0];
        ev.tid = (int)d[1];
        payload_str(d, n, 2, ev.name, sizeof(ev.name));
        sanitize(ev.name);
        if (ev.name[0])
            out(&ev);
        return 0;

    case SP_PROCNAME: /* ppid, pid, name: names thread 1 until it has its own */
        if (n < 3)
            return 0;
        init_ev(&ev, ts, cpu, BQ_EV_NAME);
        ev.pid = (int)d[1];
        ev.tid = 1;
        payload_str(d, n, 2, ev.name, sizeof(ev.name));
        {
            char *base = strrchr(ev.name, '/');
            if (base)
                memmove(ev.name, base + 1, strlen(base));
        }
        sanitize(ev.name);
        if (ev.name[0])
            out(&ev);
        return 0;

    case SP_USER_SYNC:
    case SP_USER_MISS: {
        char s[256];
        payload_str(d, n, 0, s, sizeof(s));
        unsigned long long mono = 0, start = 0, deadline = 0, done = 0;
        int pid = 0, tid = 0, task = 0;
        if (ed->kind == SP_USER_SYNC) {
            if (sscanf(s, BQ_SYNC_FMT_SCAN, &mono) == 1) {
                C.nsync++;
                if (C.pass == 1 && !C.have_offset && !C.offset_fixed) {
                    /* ts was computed with offset 0 in pass 1 */
                    C.offset_ns = (int64_t)mono - (int64_t)ts;
                    C.have_offset = 1;
                }
            }
            return 0;
        }
        if (sscanf(s, BQ_MISS_FMT_SCAN, &pid, &tid, &task, &start, &deadline, &done) == 6) {
            C.nmiss++;
            init_ev(&ev, ts, cpu, BQ_EV_MISS);
            ev.pid = pid;
            ev.tid = tid;
            ev.task_id = task;
            ev.a = start;
            ev.b = deadline;
            ev.c = done;
            out(&ev);
        }
        return 0;
    }
    default:
        return 0;
    }
}

/* ---- registration ---------------------------------------------------------- */

static const struct { unsigned event; int state; } TH_EVENTS[] = {
    {_NTO_TRACE_THRUNNING, BQ_ST_RUNNING},   {_NTO_TRACE_THREADY, BQ_ST_READY},
    {_NTO_TRACE_THSEND, BQ_ST_SEND},         {_NTO_TRACE_THREPLY, BQ_ST_REPLY},
    {_NTO_TRACE_THRECEIVE, BQ_ST_RECEIVE},   {_NTO_TRACE_THDEAD, BQ_ST_DEAD},
    {_NTO_TRACE_THSTOPPED, BQ_ST_OTHER},     {_NTO_TRACE_THWAITPAGE, BQ_ST_OTHER},
    {_NTO_TRACE_THSIGSUSPEND, BQ_ST_OTHER},  {_NTO_TRACE_THSIGWAITINFO, BQ_ST_OTHER},
    {_NTO_TRACE_THNANOSLEEP, BQ_ST_OTHER},   {_NTO_TRACE_THMUTEX, BQ_ST_OTHER},
    {_NTO_TRACE_THCONDVAR, BQ_ST_OTHER},     {_NTO_TRACE_THJOIN, BQ_ST_OTHER},
    {_NTO_TRACE_THINTR, BQ_ST_OTHER},        {_NTO_TRACE_THSEM, BQ_ST_OTHER},
};
#define NTH (sizeof(TH_EVENTS) / sizeof(TH_EVENTS[0]))

static evdesc th_desc[NTH];
static evdesc d_send = {BQ_EV_SEND, 0}, d_recv = {BQ_EV_RECV, 0}, d_reply = {BQ_EV_REPLY, 0};
static evdesc d_time = {SP_TIME, 0}, d_drop = {SP_DROPPED, 0};
static evdesc d_thname = {SP_THNAME, 0}, d_procname = {SP_PROCNAME, 0};
static evdesc d_sync = {SP_USER_SYNC, 0}, d_miss = {SP_USER_MISS, 0};

static int run_pass(const char *path, int pass)
{
    struct traceparser_state *tp = traceparser_init(NULL);
    if (!tp) {
        perror("traceparser_init");
        return -1;
    }
    int rc = 0;
    for (size_t i = 0; i < NTH; i++) {
        th_desc[i].kind = BQ_EV_STATE;
        th_desc[i].state = TH_EVENTS[i].state;
        rc |= traceparser_cs(tp, &th_desc[i], on_event, _NTO_TRACE_THREAD, TH_EVENTS[i].event);
    }
    rc |= traceparser_cs(tp, &d_send, on_event, _NTO_TRACE_COMM, _NTO_TRACE_COMM_SMSG);
    rc |= traceparser_cs(tp, &d_recv, on_event, _NTO_TRACE_COMM, _NTO_TRACE_COMM_RMSG);
    rc |= traceparser_cs(tp, &d_reply, on_event, _NTO_TRACE_COMM, _NTO_TRACE_COMM_REPLY);
    rc |= traceparser_cs(tp, &d_time, on_event, _NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLTIME);
    rc |= traceparser_cs(tp, &d_drop, on_event, _NTO_TRACE_CONTROL, _NTO_TRACE_CONTROLDROPPED);
    rc |= traceparser_cs(tp, &d_thname, on_event, _NTO_TRACE_PROCESS, _NTO_TRACE_PROCTHREAD_NAME);
    rc |= traceparser_cs(tp, &d_procname, on_event, _NTO_TRACE_PROCESS, _NTO_TRACE_PROCCREATE_NAME);
    rc |= traceparser_cs(tp, &d_sync, on_event, _NTO_TRACE_USER, BQ_TRACE_USER_SYNC);
    rc |= traceparser_cs(tp, &d_miss, on_event, _NTO_TRACE_USER, BQ_TRACE_USER_MISS);
    if (rc) {
        perror("traceparser_cs");
        traceparser_destroy(&tp);
        return -1;
    }

    /* Reset per-pass state. */
    C.pass = pass;
    C.msb = C.last_lsb = 0;
    C.have_time = 0;
    memset(C.run_pid, 0, sizeof(C.run_pid));
    memset(C.run_tid, 0, sizeof(C.run_tid));
    C.dropped_pending = 0;
    C.last_out = 0;

    rc = traceparser(tp, NULL, path);
    if (rc == -1)
        perror(path);
    if (pass == 0) {
        /* Header keyword CYCLES_PER_SEC (see traceparser_get_info()). VERIFY ON
         * TARGET: the docs don't say whether this is text or a number, so
         * accept text and sanity-check the result. */
        const char *v = traceparser_get_info(tp, _TRACEPARSER_INFO_CYCLES_PER_SEC, NULL);
        if (v) {
            unsigned long long x = strtoull(v, NULL, 10);
            if (x >= 1000000ULL && x <= 100000000000ULL)
                C.hdr_cps = x;
        }
    }
    traceparser_destroy(&tp);
    return rc;
}

int main(int argc, char **argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "c:o:")) != -1) {
        switch (opt) {
        case 'c': C.cps = strtoull(optarg, NULL, 10); break;
        case 'o':
            C.offset_ns = strtoll(optarg, NULL, 10);
            C.offset_fixed = C.have_offset = 1;
            break;
        default:
            fprintf(stderr, "usage: bq-kev [-c cycles_per_sec] [-o offset_ns] trace.kev\n");
            return 2;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: bq-kev [-c cycles_per_sec] [-o offset_ns] trace.kev\n");
        return 2;
    }
    const char *path = argv[optind];

    /* Pass 0: read the trace header. Pass 1: find the clock offset. Pass 2: convert. */
    uint64_t given = C.cps;
    int64_t fixed = C.offset_ns;
    C.cps = 1000000000ULL;
    C.offset_ns = 0;
    if (run_pass(path, 0) == -1)
        return 1;
    if (given) {
        C.cps = given;
    } else if (C.hdr_cps) {
        C.cps = C.hdr_cps;
    } else {
        /* Converting on the machine that recorded the trace: ask the kernel. */
        C.cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
        fprintf(stderr, "bq-kev: no CYCLES_PER_SEC in the trace header; using this "
                        "system's %" PRIu64 " (use -c if the trace came from elsewhere)\n",
                C.cps);
    }
    if (C.offset_fixed) {
        C.offset_ns = fixed;
    } else {
        C.nsync = 0;
        if (run_pass(path, 1) == -1)
            return 1;
        if (!C.have_offset)
            fprintf(stderr, "bq-kev: no blame-sync events (was blame-resmgr running?); "
                            "trace times are not aligned with deadline reports\n");
    }
    long nsync = C.nsync;
    C.nmiss = 0;
    if (run_pass(path, 2) == -1)
        return 1;
    printf("%" PRIu64 " 0 END\n", C.last_out);
    fprintf(stderr, "bq-kev: %ld events written, %ld sync marks, %ld misses, offset %" PRId64
                    " ns, %" PRIu64 " cycles/s, %ld receive events without a known server\n",
            C.nout, nsync, C.nmiss, C.offset_ns, C.cps, C.nrmsg_skipped);
    return 0;
}
