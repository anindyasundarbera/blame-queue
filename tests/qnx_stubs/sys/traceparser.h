#ifndef STUB_TRACEPARSER_H
#define STUB_TRACEPARSER_H
struct traceparser_state;
typedef int (*tracep_callb_func_t)(struct traceparser_state *, void *, unsigned, unsigned, unsigned *, unsigned);
typedef unsigned info_modes_t;
#define _TRACEPARSER_INFO_CYCLES_PER_SEC 0x100
struct traceparser_state *traceparser_init(struct traceparser_state *);
int traceparser_cs(struct traceparser_state *, void *, tracep_callb_func_t, unsigned, unsigned);
int traceparser(struct traceparser_state *, void *, const char *);
void *traceparser_get_info(struct traceparser_state *, info_modes_t, unsigned *);
int traceparser_destroy(struct traceparser_state **);
#endif
