# Running Blame-Queue on QNX 8.0 (QEMU)

This is the checklist for the first run on a real QNX target. Nothing in it
has been done yet: the QNX code has only been type-checked against stand-in
headers. Expect a few compile fixes.

## 1. Host setup (needs your own QNX sign-in)

1. Get the free non-commercial licence at qnx.com/getqnx.
2. Install the QNX Software Center, then **QNX SDP 8.0**.
3. Create the QEMU x86_64 quick-start target (QNX Everywhere). Note how you
   copy files to it (scp, or the QNX Toolkit for VS Code).

## 2. Build

```sh
source ~/qnx800/qnxsdp-env.sh
make test                 # host tests first, they must pass
make qnx                  # -> build/qnx-x86_64/{blame-resmgr,blame,bq-kev,bq-demo,blame-replay,demo.sh}
```

Things most likely to need a fix on the first compile, all marked in the code:
- `bq_kev.c`: the type returned by `traceparser_get_info(..._CYCLES_PER_SEC)`.
  If it is not text, read it as a number, or just pass `-c` (the script falls
  back to the running system's clock rate anyway).
- `blame_resmgr.c`: the `iofunc_mount_t` initialiser and `_client_info`
  field names, if they differ in the 8.0 headers.

## 3. Run

Copy `build/qnx-x86_64/` to the target (for example to `/data/home/root/blame`),
then as root on the target:

```sh
cd /data/home/root/blame
./demo.sh off     # expect: misses, and `blame why` naming hog behind iosrv
./demo.sh on      # expect: no misses
```

What to check:
- `bq-kev` prints how many events, sync marks and misses it found. Sync marks
  must be > 0, or trace times won't line up with the deadline reports.
- `blame why` names `hog` as the culprit with iosrv as the server hop.
- Open `/tmp/blame-demo/trace.kev` in the Momentics System Profiler and look
  at the same window: iosrv READY while hog RUNNING. That is the ground truth.

## 4. Access control (for the video)

```sh
echo 'blamers:x:120:qnxuser' >> /etc/group      # or edit /etc/group by hand
# as an unrelated user:      blame why <ctrl pid>   -> permission denied
# as a member of blamers:    blame why <ctrl pid>   -> the chain
# any user, own process:     works
```

## If live tracing misbehaves

The demo already works from a recording: `blame-replay /tmp/blame-demo/trace.bqt
why <ctrl pid> --last-miss` gives the same answer on the target or on your PC.
