/*
 * blame-resmgr: the Blame-Queue resource manager for QNX 8.0.
 *
 * Registers two names in the QNX path space:
 *   /dev/blame/ctl   devctl(): WHY, STATS, SET_WINDOW.  read(): recent verdicts.
 *   /dev/blame/mark  devctl(): MARK - a real-time task reports a deadline.
 *
 * It is a standard QNX resource manager built on the iofunc/dispatch layer:
 * an extended OCB per open, an io_devctl handler for the ABI in
 * include/bq/abi.h, an io_read handler for `cat /dev/blame/ctl`, and a timer
 * pulse that pulls new trace events in. Who may ask about whom is decided per
 * request from the kernel's view of the client (iofunc_client_info_ext()),
 * never from the message. A fault in this process cannot affect the threads it
 * watches: it is an ordinary process that only reads trace data.
 *
 * Usage:
 *   blame-resmgr [-g group] [-w seconds] [-u uid:gid] [-d] (-r trace.bqt | -f trace.bqt)
 *     -g  group whose members may inspect any process (default "blamers", else root only)
 *     -w  seconds of trace history to keep (default 10)
 *     -u  drop to this uid:gid after registering the names
 *     -d  run in the background
 *     -r  replay a finished recording
 *     -f  follow a growing trace file (written by blame-trace, see README)
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

struct bq_ocb;
#define IOFUNC_OCB_T struct bq_ocb
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/trace.h>
#include <devctl.h>

#include "bq/abi.h"
#include "bq/service.h"
#include "bq/trace_codes.h"

#define DUMP_MAX (64 * 1024)
#define POLL_MS 50

struct bq_ocb {
    iofunc_ocb_t hdr;
    char        *dump;     /* snapshot for read(), taken at offset 0 */
    size_t       dump_len;
};

static bq_service      svc;
static iofunc_attr_t   ctl_attr, mark_attr;
static FILE           *follow;          /* -f: trace file we tail */
static char            follow_line[512];
static size_t          follow_have;

/* ---- OCB allocation (extended OCB) --------------------------------------- */

static IOFUNC_OCB_T *ocb_calloc(resmgr_context_t *ctp, IOFUNC_ATTR_T *attr)
{
    (void)ctp;
    (void)attr;
    return calloc(1, sizeof(struct bq_ocb));
}

static void ocb_free(IOFUNC_OCB_T *ocb)
{
    free(ocb->dump);
    free(ocb);
}

static iofunc_funcs_t ocb_funcs = {
    .nfuncs = _IOFUNC_NFUNCS, .ocb_calloc = ocb_calloc, .ocb_free = ocb_free,
};
static iofunc_mount_t mountpoint = {.funcs = &ocb_funcs};

/* ---- who is calling ------------------------------------------------------- */

static int caller_of(resmgr_context_t *ctp, bq_caller *c)
{
    struct _client_info *info = NULL;
    memset(c, 0, sizeof(*c));
    int rc = iofunc_client_info_ext(ctp, 0, &info, IOFUNC_CLIENTINFO_GETGROUPS);
    if (rc != EOK)
        return rc;
    c->uid = info->cred.euid;
    c->gid = info->cred.egid;
    c->ngroups = info->cred.ngroups < BQ_SVC_MAX_GROUPS ? info->cred.ngroups
                                                         : BQ_SVC_MAX_GROUPS;
    for (int i = 0; i < c->ngroups; i++)
        c->groups[i] = info->cred.grouplist[i];
    iofunc_client_info_ext_free(&info);
    c->pid = ctp->info.pid;
    c->tid = ctp->info.tid;
    return EOK;
}

/* ---- devctl --------------------------------------------------------------- */

union any_msg {
    union bq_why_msg     why;
    union bq_stats_msg   stats;
    struct bq_window_msg win;
    struct bq_mark_msg   mark;
};

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, &ocb->hdr);
    if (status != _RESMGR_DEFAULT)
        return status;

    const unsigned dcmd = (unsigned)msg->i.dcmd;
    const size_t inbytes = msg->i.nbytes;
    const int is_mark = ocb->hdr.attr == &mark_attr;
    size_t need, outbytes;

    switch (dcmd) {
    case DCMD_BLAME_WHY:        need = sizeof(union bq_why_msg);     break;
    case DCMD_BLAME_STATS:      need = sizeof(union bq_stats_msg);   break;
    case DCMD_BLAME_SET_WINDOW: need = sizeof(struct bq_window_msg); break;
    case DCMD_BLAME_MARK:       need = sizeof(struct bq_mark_msg);   break;
    default:                    return ENOTTY;
    }
    /* MARK only on the mark node, everything else only on the control node. */
    if ((dcmd == (unsigned)DCMD_BLAME_MARK) != is_mark)
        return ENOTTY;
    if (inbytes < need)
        return EINVAL;

    /* Read the request into our own buffer, whatever the receive buffer size. */
    static union any_msg m;
    memset(&m, 0, sizeof(m));
    if (resmgr_msgread(ctp, &m, need, sizeof(msg->i)) != (ssize_t)need)
        return EFAULT;

    bq_caller c;
    int rc = caller_of(ctp, &c);
    if (rc != EOK)
        return rc;

    switch (dcmd) {
    case DCMD_BLAME_WHY:
        rc = bq_svc_why(&svc, &c, &m.why.req, &m.why.rep);
        outbytes = sizeof(m.why.rep);
        break;
    case DCMD_BLAME_STATS:
        rc = bq_svc_stats(&svc, &c, &m.stats.req, &m.stats.rep);
        outbytes = sizeof(m.stats.rep);
        break;
    case DCMD_BLAME_SET_WINDOW:
        rc = bq_svc_set_window(&svc, &c, &m.win);
        outbytes = 0;
        break;
    default: /* DCMD_BLAME_MARK */
        rc = bq_svc_mark(&svc, &c, &m.mark);
        outbytes = sizeof(m.mark);
        if (rc == EOK && m.mark.missed) {
            /* Put the miss into the kernel trace too, so it lines up with the
             * scheduling events in the System Profiler. Best effort. */
            char note[160];
            snprintf(note, sizeof(note), BQ_MISS_FMT, (int)c.pid, (int)c.tid,
                     (int)m.mark.task_id, (unsigned long long)m.mark.period_start_ns,
                     (unsigned long long)m.mark.deadline_ns,
                     (unsigned long long)m.mark.done_ns);
            (void)TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, BQ_TRACE_USER_MISS, note);
        }
        break;
    }
    if (rc != EOK)
        return rc;

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.ret_val = 0;
    msg->o.nbytes = outbytes;
    iov_t iov[2];
    SETIOV(&iov[0], &msg->o, sizeof(msg->o));
    SETIOV(&iov[1], &m, outbytes);
    MsgReplyv(ctp->rcvid, EOK, iov, outbytes ? 2 : 1);
    return _RESMGR_NOREPLY;
}

/* ---- read: `cat /dev/blame/ctl` -------------------------------------------- */

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, &ocb->hdr, NULL);
    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    if (ocb->hdr.attr != &ctl_attr) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }

    if (ocb->hdr.offset == 0 || !ocb->dump) {
        bq_caller c;
        int rc = caller_of(ctp, &c);
        if (rc != EOK)
            return rc;
        if (!ocb->dump && !(ocb->dump = malloc(DUMP_MAX)))
            return ENOMEM;
        ocb->dump_len = bq_svc_dump(&svc, &c, ocb->dump, DUMP_MAX);
    }

    size_t off = (size_t)ocb->hdr.offset;
    size_t left = off < ocb->dump_len ? ocb->dump_len - off : 0;
    size_t n = left < msg->i.nbytes ? left : msg->i.nbytes;
    _IO_SET_READ_NBYTES(ctp, n);
    ocb->hdr.offset += n;
    if (n)
        ocb->hdr.attr->flags |= IOFUNC_ATTR_ATIME;
    return _RESMGR_PTR(ctp, ocb->dump + off, n);
}

/* ---- trace input ----------------------------------------------------------- */

static void feed_line(const char *line)
{
    bq_event ev;
    if (bq_text_parse_line(line, &ev) == 1)
        bq_svc_ingest(&svc, &ev);
}

/* Pull whatever the trace writer has appended since the last tick. */
static int timer_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp;
    (void)code;
    (void)flags;
    (void)handle;
    /* Once a second, drop a clock sync mark into the kernel trace (if one is
     * being recorded) so bq-kev can line trace time up with CLOCK_MONOTONIC. */
    static unsigned ticks;
    if (ticks++ % (1000 / POLL_MS) == 0) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        char note[64];
        snprintf(note, sizeof(note), BQ_SYNC_FMT,
                 (unsigned long long)now.tv_sec * 1000000000ULL +
                     (unsigned long long)now.tv_nsec);
        (void)TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, BQ_TRACE_USER_SYNC, note);
    }
    if (!follow)
        return 0;
    for (int budget = 1 << 20; budget > 0; budget--) { /* ~1 MB per tick: a converted 5 s demo trace is >1 MB */
        int ch = fgetc(follow);
        if (ch == EOF) {
            clearerr(follow); /* keep following the growing file */
            break;
        }
        if (follow_have < sizeof(follow_line) - 1)
            follow_line[follow_have++] = (char)ch;
        if (ch == '\n') {
            follow_line[follow_have] = '\0';
            feed_line(follow_line);
            follow_have = 0;
        }
    }
    return 0;
}

static int load_replay(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return -1;
    }
    char line[512];
    while (fgets(line, sizeof(line), f))
        feed_line(line);
    fclose(f);
    bq_svc_finish_replay(&svc);
    return 0;
}

/* ---- main ------------------------------------------------------------------ */

static void usage(void)
{
    fprintf(stderr, "usage: blame-resmgr [-g group] [-w seconds] [-u uid:gid] [-d] "
                    "(-r trace.bqt | -f trace.bqt)\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *group = "blamers", *replay = NULL, *follow_path = NULL;
    unsigned ring = 10;
    int background = 0, drop = 0;
    uid_t uid = 0;
    gid_t gid = 0;
    int opt;
    while ((opt = getopt(argc, argv, "g:w:u:r:f:d")) != -1) {
        switch (opt) {
        case 'g': group = optarg; break;
        case 'w': ring = (unsigned)strtoul(optarg, NULL, 10); break;
        case 'r': replay = optarg; break;
        case 'f': follow_path = optarg; break;
        case 'd': background = 1; break;
        case 'u': {
            unsigned u, g;
            if (sscanf(optarg, "%u:%u", &u, &g) != 2)
                usage();
            uid = (uid_t)u;
            gid = (gid_t)g;
            drop = 1;
            break;
        }
        default: usage();
        }
    }
    if (!replay == !follow_path)
        usage();

    /* Without the group, only root and the process itself may inspect. */
    struct group *gr = getgrnam(group);
    uint32_t blamers = gr ? (uint32_t)gr->gr_gid : (uint32_t)-1;
    if (!gr)
        fprintf(stderr, "blame-resmgr: no group '%s'; only root may inspect other processes\n",
                group);
    bq_svc_init(&svc, blamers, ring);

    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        perror("dispatch_create");
        return 1;
    }

    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.devctl = io_devctl;
    io_funcs.read = io_read;

    /* Anyone may open both nodes; what they may ask is checked per request. */
    iofunc_attr_init(&ctl_attr, S_IFCHR | 0666, NULL, NULL);
    iofunc_attr_init(&mark_attr, S_IFCHR | 0666, NULL, NULL);
    ctl_attr.mount = &mountpoint;
    mark_attr.mount = &mountpoint;
    if (gr)
        ctl_attr.gid = gr->gr_gid;

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 2;
    rattr.msg_max_size = 2048;

    if (resmgr_attach(dpp, &rattr, BQ_PATH_CTL, _FTYPE_ANY, 0, &connect_funcs, &io_funcs,
                      &ctl_attr) == -1 ||
        resmgr_attach(dpp, &rattr, BQ_PATH_MARK, _FTYPE_ANY, 0, &connect_funcs, &io_funcs,
                      &mark_attr) == -1) {
        perror("resmgr_attach (are you root?)");
        return 1;
    }

    if (replay && load_replay(replay) < 0)
        return 1;
    if (follow_path && !(follow = fopen(follow_path, "r"))) {
        perror(follow_path);
        return 1;
    }

    /* A periodic pulse drives trace input from the same single thread that
     * serves clients, so the service state needs no locking. */
    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, timer_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (code == -1 || coid == -1) {
        perror("pulse_attach/message_connect");
        return 1;
    }
    struct sigevent sev;
    SIGEV_PULSE_INIT(&sev, coid, SIGEV_PULSE_PRIO_INHERIT, code, 0);
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &sev, &timer) == -1) {
        perror("timer_create");
        return 1;
    }
    struct itimerspec its = {
        .it_value = {0, POLL_MS * 1000000L},
        .it_interval = {0, POLL_MS * 1000000L},
    };
    timer_settime(timer, 0, &its, NULL);

    /* The names are registered; nothing below needs root. */
    if (drop && (setgid(gid) == -1 || setuid(uid) == -1)) {
        perror("dropping privileges");
        return 1;
    }
    if (background && procmgr_daemon(EXIT_SUCCESS, PROCMGR_DAEMON_NOCLOSE) == -1) {
        perror("procmgr_daemon");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if (!(ctp = dispatch_block(ctp))) {
            perror("dispatch_block");
            return 1;
        }
        dispatch_handler(ctp);
    }
}
