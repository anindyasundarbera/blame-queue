/* Minimal stand-ins for QNX 8.0 headers, used ONLY to syntax/type-check the
 * QNX sources on a Linux CI runner. They are written from the QNX 8.0 docs and
 * are not a substitute for building with qcc against the real SDP headers. */
#ifndef STUB_IOFUNC_H
#define STUB_IOFUNC_H
#include <stdint.h>
#include <sys/types.h>
#include <stddef.h>
#ifndef EOK
#define EOK 0
#endif
typedef struct { void *iov_base; size_t iov_len; } iov_t;
#define SETIOV(_i, _b, _l) ((_i)->iov_base = (void *)(_b), (_i)->iov_len = (_l))
struct _msg_info { pid_t pid; int32_t tid; int32_t chid; int32_t scoid; int32_t coid; size_t msglen; size_t srcmsglen; };
typedef struct _resmgr_context { int rcvid; struct _msg_info info; void *msg; size_t size; int status; } resmgr_context_t;
typedef resmgr_context_t message_context_t;
struct _cred_info { uid_t ruid, euid, suid; gid_t rgid, egid, sgid; uint32_t ngroups; gid_t grouplist[8]; };
struct _client_info { uint32_t nd; pid_t pid; pid_t sid; uint32_t flags; struct _cred_info cred; };
typedef struct _iofunc_mount iofunc_mount_t;
typedef struct _iofunc_attr { iofunc_mount_t *mount; uint32_t flags; mode_t mode; uid_t uid; gid_t gid; } iofunc_attr_t;
#ifndef IOFUNC_ATTR_T
#define IOFUNC_ATTR_T iofunc_attr_t
#endif
typedef struct _iofunc_ocb { IOFUNC_ATTR_T *attr; int32_t ioflag; int64_t offset; } iofunc_ocb_t;
#ifndef IOFUNC_OCB_T
#define IOFUNC_OCB_T iofunc_ocb_t
#endif
#define RESMGR_OCB_T IOFUNC_OCB_T
typedef struct _iofunc_funcs { unsigned nfuncs; IOFUNC_OCB_T *(*ocb_calloc)(resmgr_context_t *, IOFUNC_ATTR_T *); void (*ocb_free)(IOFUNC_OCB_T *); } iofunc_funcs_t;
#define _IOFUNC_NFUNCS 2
struct _iofunc_mount { uint32_t flags; uint32_t conf; dev_t dev; int32_t blocksize; iofunc_funcs_t *funcs; void *conn; };
#define IOFUNC_ATTR_ATIME 0x2
typedef union { struct { uint16_t type, combine_len; int32_t dcmd; uint32_t nbytes; int32_t zero; } i; struct { uint32_t ret_val; uint32_t nbytes; int32_t zero; int32_t zero2; } o; } io_devctl_t;
typedef union { struct { uint16_t type, combine_len; uint32_t nbytes; uint32_t xtype; uint32_t zero; } i; } io_read_t;
#define _IO_XTYPE_MASK 0xff
#define _IO_XTYPE_NONE 0
#define _IO_SET_READ_NBYTES(_c, _n) ((_c)->status = (int)(_n))
#define _RESMGR_DEFAULT (-1)
#define _RESMGR_NOREPLY (-2)
#define _RESMGR_NPARTS(_n) (-((_n) + 3))
#define _RESMGR_PTR(_c, _p, _n) (((_c)->msg = (void *)(_p)), _RESMGR_NPARTS(1) + 0 * (int)(_n))
typedef struct { unsigned nfuncs; int (*open)(void); } resmgr_connect_funcs_t;
typedef struct { unsigned nfuncs; int (*read)(resmgr_context_t *, io_read_t *, RESMGR_OCB_T *); int (*devctl)(resmgr_context_t *, io_devctl_t *, RESMGR_OCB_T *); } resmgr_io_funcs_t;
#define _RESMGR_CONNECT_NFUNCS 8
#define _RESMGR_IO_NFUNCS 30
typedef struct { unsigned flags; unsigned nparts_max; size_t msg_max_size; } resmgr_attr_t;
void iofunc_func_init(unsigned, resmgr_connect_funcs_t *, unsigned, resmgr_io_funcs_t *);
void iofunc_attr_init(iofunc_attr_t *, mode_t, iofunc_attr_t *, struct _client_info *);
int iofunc_devctl_default(resmgr_context_t *, io_devctl_t *, iofunc_ocb_t *);
int iofunc_read_verify(resmgr_context_t *, io_read_t *, iofunc_ocb_t *, int *);
#define IOFUNC_CLIENTINFO_GETGROUPS 0x01
int iofunc_client_info_ext(resmgr_context_t *, int, struct _client_info **, int);
int iofunc_client_info_ext_free(struct _client_info **);
ssize_t resmgr_msgread(resmgr_context_t *, void *, size_t, size_t);
#endif
