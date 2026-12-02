#ifndef STUB_SYSPAGE_H
#define STUB_SYSPAGE_H
#include <stdint.h>
struct qtime_entry { uint64_t cycles_per_sec; };
extern struct qtime_entry *_stub_qtime;
#define SYSPAGE_ENTRY(x) _stub_##x
#endif
