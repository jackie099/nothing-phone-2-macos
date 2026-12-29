/* As much of the kernel as PongMemVote.c, PongCpuFreq.c, PongTemps.c, PongHeat.c, PongLlcc.c and PongClockIdle.c use. */
#ifndef STUB_KERNEL_H
#define STUB_KERNEL_H
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t; typedef int vm_prot_t,kern_return_t,wait_result_t; typedef void *event_t,*thread_t;
enum { VM_PROT_READ=1,KERN_SUCCESS=0,THREAD_UNINT=0,THREAD_AWAKENED=0,Z_WAITOK=0,Z_ZERO=0,NSEC_PER_MSEC=1000000 };
#define THREAD_CONTINUE_NULL NULL
#define LCK_GRP_DECLARE(n,s) int n __attribute__((unused))
#define LCK_MTX_DECLARE(n,g) int n
static inline void lck_mtx_lock(int *l) {if((*l)++)abort();}
static inline void lck_mtx_unlock(int *l) {if(--*l)abort();}
static inline size_t scnprintf(char *b,size_t n,const char *f,...) {va_list a;va_start(a,f);int r=vsnprintf(b,n,f,a);va_end(a);if((size_t)r>=n)abort();return (size_t)r;}
#define kalloc_data(n,f) calloc(1,n)
#define kfree_data(p,n) free(p)
#define kauth_cred_get() 0
extern int root; static inline int kauth_cred_issuser(int c) {(void)c;return root;}
struct sysctl_req { const void *oldptr;const void *newptr; };
struct sysctl_oid { int x; };
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp,void *arg1,int arg2,struct sysctl_req *req)
#define SYSCTL_PROC(...) struct unused_oid
extern char out[8192];
static inline int SYSCTL_OUT(struct sysctl_req *r,const void *p,size_t n) {(void)r;if(p)memcpy(out,p,n);return 0;}
static inline int sysctl_handle_int(struct sysctl_oid *o,int *v,int a,struct sysctl_req *r) {(void)o;(void)a;memcpy(out,v,4);if(r->newptr)memcpy(v,r->newptr,4);return 0;}
extern uint64_t clock_now; static inline uint64_t mach_absolute_time(void) {return clock_now;}
static inline uint64_t mach_continuous_time(void) {return clock_now;}
static inline void nanoseconds_to_absolutetime(uint64_t n,uint64_t *t) {*t=n*12/625;}
static inline void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n) {*n=t*625/12;} // 19.2 MHz
extern unsigned slept; extern int wakeups; extern bool no_thread;
static inline int assert_wait_timeout(event_t e,int i,unsigned ms,unsigned s) {(void)e;(void)i;(void)s;slept=ms;return 0;}
static inline int assert_wait(event_t e,int i) {(void)e;(void)i;slept=0;return 0;}
static inline void clear_wait(thread_t t,int r) {(void)t;(void)r;}
static inline thread_t current_thread(void) {return NULL;}
extern void blocked(void);
static inline void thread_block(void *c) {(void)c;blocked();}
static inline void thread_wakeup(event_t e) {(void)e;wakeups++;}
static inline int kernel_thread_start(void (*f)(void *,wait_result_t),void *a,thread_t *t) {(void)f;(void)a;*t=(void *)1;return no_thread;}
#endif
