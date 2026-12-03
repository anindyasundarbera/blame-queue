#ifndef STUB_NEUTRINO_H
#define STUB_NEUTRINO_H
#include <sys/iofunc.h>
#include <signal.h>
#include <pthread.h>
#define SIGEV_PULSE_PRIO_INHERIT (-1)
#define SIGEV_PULSE_INIT(e, c, p, code, v) ((void)(e), (void)(c), (void)(p), (void)(code))
int MsgReplyv(int, long, const iov_t *, size_t);
int MsgSend(int, const void *, size_t, void *, size_t);
int MsgReceive(int, void *, size_t, struct _msg_info *);
int MsgReply(int, long, const void *, size_t);
int ChannelCreate(unsigned);
int ConnectAttach(uint32_t, pid_t, int, unsigned, int);
#define _NTO_CHF_FIXED_PRIORITY 0x0002
#define _NTO_SIDE_CHANNEL 0x40000000
#define ND_LOCAL_NODE 0
uint64_t ClockCycles(void);
#define _NTO_TCTL_RUNMASK 4
int ThreadCtl(int, void *);
int pthread_setname_np(pthread_t, const char *);
#endif
