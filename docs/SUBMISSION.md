# Devpost submission draft

**Category:** Developer Tooling & Host Tools
**Bonus:** Best Codelab/Tutorial — `docs/CODELAB.md`

## Tagline
When a real-time thread misses its deadline on QNX, Blame-Queue tells you who
made it late.

## The problem
A missed deadline on QNX leaves you with a kernel trace of thousands of events
and a manual hunt through the System Profiler for the priority inversion or the
starved server. QNX's own guide to detecting priority inversion is a manual
walkthrough.

## What it does
- A real-time task reports each cycle to `/dev/blame/mark`. On a miss,
  Blame-Queue analyses the window automatically and keeps the verdict.
- `blame why ctrl` prints the chain: *ctrl was REPLY-blocked 380 µs on iosrv;
  iosrv was READY 340 µs behind hog (priority 20); culprit hog, 89%.*
- `blame stats` shows how long a thread spent running, waiting to run, and in
  each kind of blocking.
- Lost trace events lower the confidence and are shown as unexplained time;
  the tool never guesses.
- Root and the `blamers` group may inspect any process; everyone else only
  their own.

## Why QNX
QNX services are processes that talk by synchronous message passing. A thread
blocked in `MsgSend()` can only progress when one specific server thread does,
and the kernel trace records which. That turns waiting into a chain of named
causes, which a Linux run-queue probe can't give you.

## How it uses QNX 8.0
| What | Where |
| --- | --- |
| Resource manager (`resmgr_attach`, iofunc, extended OCB, `io_devctl`, `io_read`, timer pulse) | `src/qnx/blame_resmgr.c` |
| Per-request access control from `iofunc_client_info_ext()` | `src/qnx/blame_resmgr.c`, `src/core/service.c` |
| Kernel trace capture (`tracelogger -w`) and parsing (`libtraceparser`) | `scripts/demo.sh`, `src/qnx/bq_kev.c` |
| User trace events (`TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT)`) for clock sync and misses | `src/qnx/blame_resmgr.c` |
| Message passing, `_NTO_CHF_FIXED_PRIORITY`, run masks | `src/qnx/demo/bq_demo.c` |
| Build | `qcc -Vgcc_ntox86_64`, `qnx/Makefile`; target: QNX 8.0 QEMU x86_64 |

## Built during the hackathon
All code was written between Dec 2 and Dec 15, 2026.

## What's verified
- Host: 62 + 42 unit and golden checks (gcc and clang, ASan/UBSan), including 500 fault-injected lossy traces with 0 wrong HIGH verdicts, pass in CI.
- QNX 8.0 on QEMU x86_64 (KVM, 1 vCPU): builds all 5 binaries with `qcc` (SDP 8.0, 0 warnings); `demo.sh off` misses ~50–52 of 500 cycles and `blame why` names `hog` behind `iosrv` (~85–86% of hold-up, confidence HIGH); `demo.sh on` drops misses to 0 of 500 in typical runs and reports LOW (no culprit) when host jitter slows a cycle.
- Not verified: Momentics System Profiler GUI comparison on the same window, the `blamers` group access-control check on the live target, and `aarch64le` / Raspberry Pi 5 hardware.

## Video outline (under 3 minutes)
1. (0:00) The problem, one sentence, System Profiler screenshot.
2. (0:20) `ls -l /dev/blame`; start the demo with PI off; misses scroll by.
3. (0:50) `blame why ctrl --last-miss`: the chain names hog.
4. (1:20) Same window in the System Profiler: iosrv READY while hog runs.
5. (1:45) Access control: unrelated user denied, blamers member allowed.
6. (2:10) PI on: no misses; `blame stats ctrl` shows REPLY-blocked time
   collapse.
7. (2:40) What's new vs the Profiler; limitations.
