#ifndef STUB_DEVCTL_H
#define STUB_DEVCTL_H
#ifndef EOK
#define EOK 0 /* in <errno.h> on QNX */
#endif
#define _DCMD_MISC 0x05
#define __DIOT(c, n, t)  ((sizeof(t) << 16) + ((c) << 8) + (n) + 0x40000000u)
#define __DIOF(c, n, t)  ((sizeof(t) << 16) + ((c) << 8) + (n) + 0x80000000u)
#define __DIOTF(c, n, t) ((sizeof(t) << 16) + ((c) << 8) + (n) + 0xC0000000u)
#define _DEVCTL_DATA(m) ((void *)(&(m) + 1))
int devctl(int, int, void *, size_t, int *);
#endif
