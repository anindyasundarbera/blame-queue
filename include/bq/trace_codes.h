/*
 * User trace events that blame-resmgr inserts into the QNX kernel trace with
 * TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, code, string), and bq-kev reads back.
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BQ_TRACE_CODES_H
#define BQ_TRACE_CODES_H

/* Once a second: the CLOCK_MONOTONIC time at insertion, so the trace's
 * ClockCycles() timestamps can be shifted onto the clock that deadline
 * reports use. */
#define BQ_TRACE_USER_SYNC 0xB0
#define BQ_SYNC_FMT        "blame-sync mono=%llu"
#define BQ_SYNC_FMT_SCAN   "blame-sync mono=%llu"

/* On every missed deadline reported to /dev/blame/mark. Times are
 * CLOCK_MONOTONIC ns. */
#define BQ_TRACE_USER_MISS 0xB1
#define BQ_MISS_FMT        "blame-miss pid=%d tid=%d task=%d start=%llu deadline=%llu done=%llu"
#define BQ_MISS_FMT_SCAN   "blame-miss pid=%d tid=%d task=%d start=%llu deadline=%llu done=%llu"

#endif
