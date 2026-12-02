/*
 * blame: ask blame-resmgr why a thread was late.
 *
 *   blame why   <name|pid|pid/tid> [--last-miss | --window t0,t1] [--json]
 *   blame stats <name|pid|pid/tid> [--window t0,t1]
 *   blame dump                      (same as: cat /dev/blame/ctl)
 *   blame window <seconds>          (root: how much trace history to keep)
 *
 * With no window, `why` uses the thread's last missed deadline if it has one.
 * For offline analysis on any OS, use blame-replay on a .bqt file.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <devctl.h>

#include "bq/abi.h"
#include "bq/core.h"

static int usage(void)
{
    fprintf(stderr,
            "usage: blame why   <name|pid|pid/tid> [--last-miss | --window t0,t1] [--json]\n"
            "       blame stats <name|pid|pid/tid> [--window t0,t1]\n"
            "       blame dump\n"
            "       blame window <seconds>\n");
    return 2;
}

static void parse_target(const char *spec, int32_t *pid, int32_t *tid, char *name)
{
    int p, t;
    char extra;
    *pid = *tid = 0;
    name[0] = '\0';
    if (sscanf(spec, "%d/%d%c", &p, &t, &extra) == 2) {
        *pid = p;
        *tid = t;
    } else if (sscanf(spec, "%d%c", &p, &extra) == 1) {
        *pid = p;
    } else {
        snprintf(name, BQ_ABI_NAME_MAX, "%s", spec);
    }
}

static int explain(int err, const char *what)
{
    switch (err) {
    case EACCES:
        fprintf(stderr, "blame: %s: permission denied (you may inspect only your own "
                        "process unless you are root or in the blamers group)\n", what);
        break;
    case ENOENT:
        fprintf(stderr, "blame: %s: no such thread in the trace\n", what);
        break;
    case ENODATA:
        fprintf(stderr, "blame: %s: no missed deadline recorded, or that window has aged "
                        "out of the trace ring\n", what);
        break;
    case EAGAIN:
        fprintf(stderr, "blame: %s: the trace hasn't caught up with that miss yet; try "
                        "again in a moment\n", what);
        break;
    default:
        fprintf(stderr, "blame: %s: %s\n", what, strerror(err));
    }
    return 1;
}

static int open_ctl(void)
{
    int fd = open(BQ_PATH_CTL, O_RDWR);
    if (fd == -1)
        fprintf(stderr, "blame: %s: %s (is blame-resmgr running?)\n", BQ_PATH_CTL,
                strerror(errno));
    return fd;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    const char *cmd = argv[1];

    if (strcmp(cmd, "dump") == 0) {
        int fd = open(BQ_PATH_CTL, O_RDONLY);
        if (fd == -1)
            return explain(errno, BQ_PATH_CTL);
        char buf[4096];
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0)
            fwrite(buf, 1, (size_t)n, stdout);
        close(fd);
        return 0;
    }

    if (strcmp(cmd, "window") == 0) {
        if (argc != 3)
            return usage();
        int fd = open_ctl();
        if (fd == -1)
            return 1;
        struct bq_window_msg w = {.ring_seconds = (uint32_t)strtoul(argv[2], NULL, 10)};
        int err = devctl(fd, DCMD_BLAME_SET_WINDOW, &w, sizeof(w), NULL);
        close(fd);
        return err == EOK ? 0 : explain(err, "window");
    }

    if ((strcmp(cmd, "why") != 0 && strcmp(cmd, "stats") != 0) || argc < 3)
        return usage();
    const char *who = argv[2];
    uint64_t t0 = 0, t1 = 0;
    int json = 0, last_miss = 0, have_window = 0;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[i], "--last-miss") == 0) {
            last_miss = 1;
        } else if (strcmp(argv[i], "--window") == 0 && i + 1 < argc) {
            unsigned long long a, b;
            if (sscanf(argv[++i], "%llu,%llu", &a, &b) != 2 || b <= a)
                return usage();
            t0 = a;
            t1 = b;
            have_window = 1;
        } else {
            return usage();
        }
    }

    int fd = open_ctl();
    if (fd == -1)
        return 1;

    if (strcmp(cmd, "stats") == 0) {
        union bq_stats_msg m;
        memset(&m, 0, sizeof(m));
        parse_target(who, &m.req.pid, &m.req.tid, m.req.name);
        m.req.t0_ns = t0;
        m.req.t1_ns = t1;
        int err = devctl(fd, DCMD_BLAME_STATS, &m, sizeof(m), NULL);
        close(fd);
        if (err != EOK)
            return explain(err, who);
        double span = (double)(m.rep.t1_ns - m.rep.t0_ns);
        printf("%s [pid %d tid %d] over %.1f us:\n", who, (int)m.rep.pid, (int)m.rep.tid,
               span / 1000.0);
        for (int s = BQ_ST_RUNNING; s < BQ_ABI_NSTATES; s++)
            if (m.rep.ns[s])
                printf("  %-16s %10.1f us  %5.1f%%\n", bq_state_name(s),
                       (double)m.rep.ns[s] / 1000.0, 100.0 * (double)m.rep.ns[s] / span);
        if (m.rep.lost_ns)
            printf("  (events lost for %.1f us of this window)\n",
                   (double)m.rep.lost_ns / 1000.0);
        return 0;
    }

    union bq_why_msg m;
    memset(&m, 0, sizeof(m));
    parse_target(who, &m.req.pid, &m.req.tid, m.req.name);
    m.req.t0_ns = t0;
    m.req.t1_ns = t1;
    m.req.flags = (json ? BQ_WHY_JSON : 0) | (last_miss || !have_window ? BQ_WHY_LAST_MISS : 0);
    int err = devctl(fd, DCMD_BLAME_WHY, &m, sizeof(m), NULL);
    if (err == ENODATA && !last_miss && !have_window) {
        /* No miss recorded: explain the whole trace window instead. */
        memset(&m, 0, sizeof(m));
        parse_target(who, &m.req.pid, &m.req.tid, m.req.name);
        m.req.flags = json ? BQ_WHY_JSON : 0;
        err = devctl(fd, DCMD_BLAME_WHY, &m, sizeof(m), NULL);
    }
    close(fd);
    if (err != EOK)
        return explain(err, who);
    fputs(m.rep.text, stdout);
    return 0;
}
