// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongUsbIrq.c and the log's bell from serial_console.c, both cut out of the real files by run.sh, with what they need from the kernel.
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "kernel.h"
#define KERNEL 1
#define printf(...) ((void)0)
typedef pthread_mutex_t lck_mtx_t;
#define LCK_GRP_DECLARE(name,text) int name __attribute__((unused))
#define LCK_MTX_DECLARE(name,group) lck_mtx_t name=PTHREAD_MUTEX_INITIALIZER
#define lck_mtx_lock pthread_mutex_lock
#define lck_mtx_unlock pthread_mutex_unlock
struct request {int value;bool newptr;char *out;size_t size;};
#define SYSCTL_HANDLER_ARGS (void *oidp,void *arg1,int arg2,struct request *req)
#define SYSCTL_PROC(...)
static int sysctl_handle_int(void *o,int *value,int n,struct request *req) {(void)o;(void)n;if (req->newptr) *value=req->value;return 0;}
#define SYSCTL_OUT(req,text,length) (strlcpy((req)->out,text,(req)->size),(void)(length),0)
#define kauth_cred_get() 0
#define kauth_cred_issuser(x) 1
extern unsigned host_bootarg;
static bool PE_parse_boot_argn(const char *name,void *out,int size) {(void)name;(void)size;if (host_bootarg>1) return false;*(unsigned *)out=host_bootarg;return true;}
#define __builtin_arm_dsb(x) __atomic_thread_fence(__ATOMIC_SEQ_CST)
// The log's part
#define get_preemption_level() host_preemption
#define ml_get_interrupts_enabled() true
extern _Thread_local int host_preemption;
enum {kernel_debugger_entry_count=0,pong_panic_reset_ran=0};
void pong_log_knock(void);
#include "log-bell.c"
#include "PongUsbIrq.body.c"
void host_allow(int value) {struct request r={.value=value,.newptr=true};usbirq_control(0,0,0,&r);}
void host_status(char *out,size_t size) {struct request r={.out=out,.size=size};usbirq_status(0,0,0,&r);}
unsigned host_late(void) {return LOOK(usb.late);}
unsigned host_naps(void) {return LOOK(usb.naps);}
