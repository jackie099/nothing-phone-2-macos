#pragma once
/* What Awdl.cpp takes from the kernel, for awdl_test.c. The clock is the test's. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
typedef int boolean_t;
struct IOSimpleLock { bool held; };
static inline IOSimpleLock *IOSimpleLockAlloc() { return new IOSimpleLock{}; }
static inline boolean_t IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { if (l->held) abort(); l->held = true; return 1; }
static inline void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, boolean_t) { if (!l->held) abort(); l->held = false; }
#define IOMallocType(T) static_cast<T *>(calloc(1, sizeof(T)))
#define IOMallocData(n) malloc(n)
#define IOFreeData(p, n) free(p)
extern "C" void IOLog(const char *, ...);
extern "C" uint64_t test_ns(void);
static inline uint64_t mach_absolute_time() { return test_ns(); }
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
