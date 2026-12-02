# Plan to a demo-ready build

**Hackathon:** QNX Global Hackathon. Submissions close **Dec 15, 2026, 2:00 pm
Eastern** (Dec 16, 00:30 IST). Rules read from qnx.devpost.com/rules on
Dec 2, 2026.

**Category:** Developer Tooling & Host Tools ("tools that make building for QNX
easier, on the host or on the target"). The QNX Driver Development Kit is
named only for the Low-level Software category. The rule that matters for us is
that the repository must show the project **genuinely builds for or runs on
QNX 8.0**, so the QNX-native parts (resource manager, kernel trace capture,
demo on QEMU) are the centre of the project, not an add-on.

## Pull requests

| PR | What | Can be verified in the cloud? |
| --- | --- | --- |
| 1 | Portable core: state timelines, per-state totals, wait-for chain, blame solver, `blame replay`, tests, CI | Yes, fully |
| 2 | `blame-resmgr`: `/dev/blame` (why, stats, dump via `devctl()` and `read()`), `/dev/blame/mark` (deadline marker), access control with `iofunc` checks | Logic yes (host tests behind a small shim); QNX build needs `qcc` |
| 3 | Demo workload: `ctrl` (periodic, deadline marker), `iosrv` (message-passing server, PI on/off with `_NTO_CHF_FIXED_PRIORITY`), `hog` | QNX build needs `qcc` |
| 4 | Kernel trace reader (`libtraceparser` on target, `.kev` → `.bqt`), `blame` CLI, QNX makefiles, QEMU image build file, one-command demo script | QNX build needs `qcc` |
| 5 | Codelab ("Write a QNX resource manager that answers questions about the scheduler"), README polish, video script | Yes |

Every PR has a short plain-language review summary at the top of its
description.

## What only the person can do

These need your own sign-in or your hands, so they can't be done for you.

**From your phone, before Dec 13 (about 10 minutes):**
1. Request the free non-commercial QNX licence at qnx.com/getqnx. Approval can
   take time, so do this early.

**On Dec 13 (about 13.7 hours at the desk):**

| Hours | Step |
| --- | --- |
| 1.5 | Install QNX Software Center, QNX SDP 8.0 and the QEMU x86_64 quick-start image on bera-pc. |
| 1.0 | `source ~/qnx800/qnxsdp-env.sh && make qnx`. Fix compile errors together with an agent (the QNX code has not been compiled before this point). |
| 2.0 | Boot QEMU, run `scripts/demo.sh`. Check that the kernel trace shows the inversion and that `blame why ctrl --last-miss` names `hog`. |
| 1.5 | Compare one window against the Momentics System Profiler (ground truth), fix any mismatch with an agent. |
| 1.0 | Access-control check as root, a `blamers` member and an unrelated user. |
| 3.0 | Record and edit the video (under 3 minutes), upload to YouTube as public. |
| 1.5 | Devpost write-up (draft will be in `docs/SUBMISSION.md`), screenshots. |
| 0.5 | Make the GitHub repo public, check the licence shows in the About box. |
| 1.7 | Buffer. |

## Risks and what we do about them

- **The QNX code can't be compiled until SDP is installed.** It is written
  against the QNX 8.0 documentation, kept small, and the logic sits in the
  host-tested core. Budget 1 hour on Dec 13 for compile fixes.
- **Kernel trace details on 8.0 differ from the docs.** The demo also works
  in replay mode: record a `.kev` with `tracelogger`, then `blame replay`.
- **Lossy trace buffers.** Lost events lower the confidence and are reported
  as unexplained time. Fault-injection tests guard this.
- **Overlap with the System Profiler.** We claim only what is new: an
  automatic chain, triggered by a missed deadline, queried on the target with
  access control. The write-up uses the Profiler as ground truth.
