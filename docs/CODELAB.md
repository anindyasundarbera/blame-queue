# Codelab: a QNX 8.0 resource manager that answers questions with devctl()

**Time:** about 45 minutes. **You need:** QNX SDP 8.0 on your PC and a QNX 8.0
target (the QEMU x86_64 quick-start image is fine).

On QNX, a "driver" doesn't have to touch hardware. Any process can register a
name such as `/dev/blame/ctl` in the path space, and every `open()`, `read()`
and `devctl()` that other programs do on that name arrives as a message. This
codelab builds a small one from scratch, using the same pieces as
`src/qnx/blame_resmgr.c` in this repository:

1. register a name with `resmgr_attach()`
2. answer `read()` so `cat` works
3. define a `devctl()` command and answer it
4. decide per request who may ask, from the kernel's view of the caller

> **Status:** written alongside Blame-Queue on Dec 2–3, 2026, against the
> QNX 8.0 library reference. Every step will be run on QEMU and corrected before
> submission; until then, treat compile errors as bugs in this page.

## Step 1: register a name

Create `hello_resmgr.c`:

```c
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

int main(void)
{
    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return 1; }

    /* Fill both tables with the POSIX defaults (open, close, stat, ...). */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    if (resmgr_attach(dpp, &rattr, "/dev/hello", _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach (run as root)");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        ctp = dispatch_block(ctp);   /* wait for a message */
        dispatch_handler(ctp);       /* route it to the right handler */
    }
}
```

Build and run it on the target:

```sh
source ~/qnx800/qnxsdp-env.sh
qcc -Vgcc_ntox86_64 -o hello_resmgr hello_resmgr.c
# copy to the target, then as root:
./hello_resmgr &
ls -l /dev/hello
```

`/dev/hello` now exists, and `cat /dev/hello` returns nothing: the default
read handler has no data. Note what just happened: no kernel module, no reboot.
If this process crashes, only `/dev/hello` goes away.

## Step 2: answer read()

Add a handler and plug it into the I/O table before `resmgr_attach()`:

```c
static const char greeting[] = "hello from a QNX resource manager\n";

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;

    size_t off = (size_t)ocb->offset;
    size_t left = off < sizeof(greeting) - 1 ? sizeof(greeting) - 1 - off : 0;
    size_t n = left < msg->i.nbytes ? left : msg->i.nbytes;

    _IO_SET_READ_NBYTES(ctp, n);     /* what read() will return */
    ocb->offset += n;                /* so the next read() gets EOF */
    return _RESMGR_PTR(ctp, greeting + off, n);
}

/* in main(), after iofunc_func_init(): */
io_funcs.read = io_read;
```

`cat /dev/hello` now prints the greeting. The offset lives in the OCB (open
control block), one per `open()`, so two readers don't disturb each other.

## Step 3: a devctl() command

`devctl()` is QNX's typed, bidirectional `ioctl()`. Put the command in a header
that both sides include:

```c
/* hello_abi.h */
#include <devctl.h>
#include <stdint.h>
struct hello_add { int32_t a, b, sum; };
#define DCMD_HELLO_ADD __DIOTF(_DCMD_MISC, 0x01, struct hello_add)
```

`__DIOTF` means data goes **to** the server and comes back **from** it. Handle
it in the resource manager:

```c
#include <sys/neutrino.h>
#include "hello_abi.h"

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT)
        return status;               /* a standard command, already handled */
    if ((unsigned)msg->i.dcmd != (unsigned)DCMD_HELLO_ADD)
        return ENOTTY;
    if (msg->i.nbytes < sizeof(struct hello_add))
        return EINVAL;

    /* Read the payload into our own buffer: safe whatever our receive
     * buffer size is. */
    struct hello_add m;
    if (resmgr_msgread(ctp, &m, sizeof(m), sizeof(msg->i)) != (ssize_t)sizeof(m))
        return EFAULT;
    m.sum = m.a + m.b;

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = sizeof(m);
    iov_t iov[2];
    SETIOV(&iov[0], &msg->o, sizeof(msg->o));
    SETIOV(&iov[1], &m, sizeof(m));
    MsgReplyv(ctp->rcvid, EOK, iov, 2);
    return _RESMGR_NOREPLY;          /* we replied ourselves */
}

/* in main(): */
io_funcs.devctl = io_devctl;
```

And a client:

```c
#include <fcntl.h>
#include <stdio.h>
#include <devctl.h>
#include "hello_abi.h"

int main(void)
{
    int fd = open("/dev/hello", O_RDWR);
    struct hello_add m = {.a = 2, .b = 40};
    int err = devctl(fd, DCMD_HELLO_ADD, &m, sizeof(m), NULL);
    if (err != EOK) { printf("devctl: %d\n", err); return 1; }
    printf("2 + 40 = %d\n", m.sum);
    return 0;
}
```

The client's `devctl()` is a `MsgSend()` underneath: it blocks (SEND-blocked,
then REPLY-blocked) until the server replies. That blocking is exactly the
causal edge Blame-Queue follows in a kernel trace.

## Step 4: decide who may ask

File permissions decide who may `open()`. To decide per *request* — for
example "you may ask about your own process, but only root may ask about
others" — ask the kernel who the caller is:

```c
static int caller_is_root(resmgr_context_t *ctp)
{
    struct _client_info *info = NULL;
    if (iofunc_client_info_ext(ctp, 0, &info) != EOK)
        return 0;
    int root = info->cred.euid == 0;
    iofunc_client_info_ext_free(&info);
    return root;
}
```

`ctp->info.pid` and `ctp->info.tid` name the calling thread. These come from
the kernel, so a client can't lie about them in its message. Blame-Queue's
`/dev/blame/mark` uses that: a task can only ever report its own deadlines.

## Where to go next

- `src/qnx/blame_resmgr.c` adds an extended OCB, a second name, and a timer
  pulse so one thread both serves clients and reads trace data.
- `src/core/service.c` shows how to keep the logic testable on any host by
  passing it plain values (caller uid/gid/pid) instead of QNX structures.
