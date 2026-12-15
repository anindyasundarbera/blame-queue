# Blame-Queue

**Deadline forensics for QNX 8.0.** When a real-time thread misses its
deadline, Blame-Queue tells you *who made it late*, as a chain you can read:

```
ctrl [pid 100 tid 1] (prio 30): window 452.0 us, missed its deadline by 52.0 us
  ran 72.0 us, held up 380.0 us
  ctrl       REPLY-blocked       380.0 us  on server iosrv (prio 15)
    iosrv      READY               340.0 us  behind hog (prio 20)
    iosrv      RUNNING              40.0 us  doing the work
  culprit: hog (prio 20), 340.0 us = 89% of the time ctrl was held up
  confidence: HIGH
```

Today a missed deadline on QNX leaves you with a kernel trace of thousands of
events and a manual hunt through the System Profiler. Blame-Queue does the hunt
automatically, on the target, at the moment the deadline is missed.

## Why this only works on QNX

QNX is a microkernel: drivers, file systems and services are ordinary
processes, and clients talk to them with **synchronous message passing**
(`MsgSend()` / `MsgReceive()` / `MsgReply()`). A client that is SEND- or
REPLY-blocked can make progress only when *one specific server thread* does.
The kernel trace records which server received each message (through the
receive id, `rcvid`), so every blocked interval is a **causal edge** to a named
thread. Blame-Queue follows those edges:

| The thread was... | Blame-Queue asks... |
| --- | --- |
| READY (in the run queue) | Who was running instead? That thread is charged. |
| SEND/REPLY-blocked on server S | What was S doing over the same interval? Recurse into S. |
| RUNNING | Its own work (for a server: service time, not blame). |
| Anything the trace can't show | Reported as *unexplained*, never guessed. |

On Linux, a run-queue probe can tell you a thread waited. It can't tell you
*which* server it was waiting on, or that the server was itself preempted by a
logger. On QNX that information is in the trace.

## How it fits together

```
 QNX 8.0 target (QEMU x86_64 or Raspberry Pi 5)
 ┌──────────────────────────────────────────────────────────────────┐
 │  procnto (instrumented) ──kernel trace──► tracelogger             │
 │                                              │ .kev               │
 │  rt task ──devctl──► /dev/blame/mark ──┐     ▼                    │
 │                                        ├─► blame-resmgr ◄── libbq (core: this PR)
 │  blame CLI ──devctl──► /dev/blame ─────┘   (resource manager,     │
 │                                             uid/gid access checks)│
 └──────────────────────────────────────────────────────────────────┘
 Host (Linux/macOS/Windows): blame-replay on a recorded trace, same core.
```

- **`src/core/`, `include/bq/core.h`** — the portable core (C99, libc only):
  per-thread state timelines, per-state time totals, the wait-for graph and
  the blame solver. Compiles on the host and with `qcc` for QNX.
- **`tools/blame_replay.c`** — offline analysis of a recorded trace.
- **`src/qnx/blame_resmgr.c`** — the `blame-resmgr` resource manager. It
  registers `/dev/blame/ctl` and `/dev/blame/mark` in the QNX path space and
  answers `devctl()` queries (ABI in `include/bq/abi.h`). Who may inspect whom
  is decided per request from the kernel's view of the caller
  (`iofunc_client_info_ext()`): root and the `blamers` group may inspect any
  process, everyone else only their own. A task that reports a missed deadline
  on `/dev/blame/mark` gets it analysed automatically, and the verdict is kept
  even after the raw trace has aged out of the ring. `cat /dev/blame/ctl` shows
  recent verdicts.
- **`src/core/service.c`** — the logic behind `/dev/blame`, with no QNX
  dependencies, so the access rules and the miss handling are tested on the host.
- **`src/qnx/demo/bq_demo.c`** — the demo system: `ctrl` (priority 30, 10 ms
  period, 4 ms deadline) calls `iosrv` (priority 15) with `MsgSend()` every
  cycle; `hog` (priority 20) burns 8 ms of CPU every 100 ms. With priority
  inheritance off (`_NTO_CHF_FIXED_PRIORITY` on iosrv's channel), every tenth
  cycle misses its deadline; with it on (the QNX default), none do. All three
  are pinned to CPU 0, and work is measured in CPU time, so preemption really
  stretches it.

## Status

| Part | State |
| --- | --- |
| Core: state accounting, wait-for chain, blame solver | Verified on host (62 + 42 checks, 500 fault-injected traces, 0 wrong HIGH) and on QNX 8.0 |
| Offline `blame-replay` (Perfetto JSON + JUnit CI gate) | Verified on host and built for QNX 8.0 |
| `/dev/blame` logic (access rules, miss handling, ring) | Verified in host unit tests (`test_service`); running in `blame-resmgr` on QNX 8.0 |
| `blame-resmgr` QNX 8.0 resource manager | Built with `qcc` (QNX SDP 8.0, 0 warnings); verified running `/dev/blame/{ctl,mark}` on QNX 8.0 QEMU x86_64 |
| Demo workload (`bq-demo`) | Verified on QNX 8.0 QEMU x86_64 (~50/500 misses with PI off; 0/500 in typical runs with PI on) |
| `bq-kev` kernel trace reader (`libtraceparser`) | Built with `qcc` (static `libtraceparser`); verified converting `tracelogger -w` `.kev` traces on QNX 8.0 |
| `blame` CLI, `scripts/demo.sh` | Verified end-to-end on QNX 8.0 QEMU x86_64 (`blame why` names `hog` behind `iosrv`, 85–86%, HIGH) |
| `aarch64le` (Raspberry Pi 5) & System Profiler comparison | Cross-build target in `qnx/Makefile`, not yet run on Pi 5 hardware; Momentics GUI comparison and target `blamers` group test not yet run |

Host core, service rules, and golden outputs are verified continuously by `make test` in CI.
QNX 8.0 target build and QEMU verification steps are documented in [docs/RUN_ON_QEMU.md](docs/RUN_ON_QEMU.md).

## Build and test on the host

```sh
make test          # unit tests (with AddressSanitizer) + golden-output tests
make               # builds build/host/blame-replay
make qnx-syntax    # type-checks the QNX sources against stand-in headers (not a QNX build)
build/host/blame-replay tests/traces/inversion_pi_off.bqt why ctrl --last-miss
build/host/blame-replay tests/traces/inversion_pi_on.bqt  why ctrl --last-miss
build/host/blame-replay tests/traces/inversion_pi_off.bqt stats iosrv --window 1000000,1452000
```

The tests include fault injection: 500 runs that drop 5–30% of the trace
events at random. The solver may lose the culprit, but it must never name a
wrong one with HIGH confidence.

## Build for QNX 8.0

```sh
source ~/qnx800/qnxsdp-env.sh
make qnx                  # x86_64 for the QEMU image -> build/qnx-x86_64/blame-resmgr
make qnx ARCH=aarch64le   # Raspberry Pi 5
```

Copy `build/qnx-x86_64/` to the target and run, as root:

```sh
./demo.sh off     # priority inheritance off: misses, and the chain naming hog
./demo.sh on      # priority inheritance on: no misses
```

The script starts `blame-resmgr`, records the kernel trace with
`tracelogger -w`, runs `bq-demo`, converts the trace with `bq-kev` and asks
`blame why`. Step-by-step notes for the first run are in
[docs/RUN_ON_QEMU.md](docs/RUN_ON_QEMU.md).

How the pieces line up in time: deadline reports use `CLOCK_MONOTONIC`, kernel
trace events use `ClockCycles()`. `blame-resmgr` drops a `blame-sync` user event
into the trace once a second with the monotonic time, and `bq-kev` uses it to
shift the trace onto the same clock. Each reported miss is also written into
the trace as a `blame-miss` user event, so it shows up in the System Profiler.

## See it in a browser (Perfetto)

```sh
build/host/blame-replay /tmp/blame-demo/trace.bqt perfetto trace.json
```

Open `trace.json` at [ui.perfetto.dev](https://ui.perfetto.dev) (or
`chrome://tracing`). Every thread gets a track with its scheduling states.
Each missed deadline shows as a **MISSED DEADLINE** slice on the victim's
track, with the culprit and the whole chain in its details. The culprit's
track gets a marker, and places where the kernel dropped events are marked
too. Nothing to install: anyone on the team can look at a QNX kernel trace
without the QNX IDE.

## Catch timing regressions in CI

Record a trace in a hardware-in-the-loop or QEMU test run, convert it with
`bq-kev`, and gate the build on it:

```sh
blame-replay trace.bqt check --junit blame-report.xml   # exit 1 on any missed deadline
blame-replay trace.bqt check --allow 2                  # tolerate up to 2
```

Each miss is printed with its full chain, so a red build already says who
caused it. The JUnit report shows up as failed tests in Jenkins, GitLab and
GitHub Actions. `blame-replay` is a host tool, so the gate runs on an ordinary
Linux CI runner.

## Trace format

The core reads a simple text format (`.bqt`, documented in
`src/core/text.c`) so traces can be written by hand for tests. On QNX, a small
reader converts kernel trace events into the same events.

## License

Apache License 2.0. See [LICENSE](LICENSE).
