#ifndef STUB_DISPATCH_H
#define STUB_DISPATCH_H
#include <sys/iofunc.h>
typedef struct _dispatch dispatch_t;
typedef resmgr_context_t dispatch_context_t;
#define _FTYPE_ANY 0
#define MSG_FLAG_ALLOC_PULSE 0x1
#define MSG_FLAG_SIDE_CHANNEL 0x2
dispatch_t *dispatch_create(void);
dispatch_context_t *dispatch_context_alloc(dispatch_t *);
dispatch_context_t *dispatch_block(dispatch_context_t *);
int dispatch_handler(dispatch_context_t *);
int resmgr_attach(dispatch_t *, resmgr_attr_t *, const char *, int, unsigned, const resmgr_connect_funcs_t *, const resmgr_io_funcs_t *, void *);
int pulse_attach(dispatch_t *, int, int, int (*)(message_context_t *, int, unsigned, void *), void *);
int message_connect(dispatch_t *, int);
#endif
