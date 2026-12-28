// SPDX-License-Identifier: BSD-2-Clause-Patent
// The few kernel calls of PongCameraControl.c and PongCameraDevice.h, on threads of this Mac. Time runs FAST times faster.
#pragma once
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#ifndef FAST
#define FAST 20
#endif

// Who calls
struct cred {uid_t uid;};
typedef struct cred *kauth_cred_t;
static _Thread_local struct cred caller;
static kauth_cred_t kauth_cred_get(void) {return &caller;}
static bool kauth_cred_issuser(kauth_cred_t c) {return !c->uid;}
static uid_t kauth_cred_getuid(kauth_cred_t c) {return c->uid;}

// Locks, sleep, threads
typedef pthread_mutex_t lck_mtx_t;
#define LCK_GRP_DECLARE(name,text) __attribute__((unused)) int name
#define LCK_MTX_DECLARE(name,group) lck_mtx_t name=PTHREAD_MUTEX_INITIALIZER
static void lck_mtx_lock(lck_mtx_t *l) {if (pthread_mutex_lock(l)) abort();}
static void lck_mtx_unlock(lck_mtx_t *l) {if (pthread_mutex_unlock(l)) abort();}
static bool lck_mtx_try_lock(lck_mtx_t *l) {return !pthread_mutex_trylock(l);}
#define PZERO 22
#define PCATCH 0x100
static pthread_cond_t sleepers=PTHREAD_COND_INITIALIZER;
static bool signalled;              // a signal waits for the caller
static int msleep(void *channel,lck_mtx_t *l,int pri,const char *why,struct timespec *ts)
{
    (void)channel;(void)why;
    if ((pri&PCATCH) && signalled) return EINTR;
    struct timespec part={0,(ts->tv_sec*1000000000+ts->tv_nsec)/FAST};
    return pthread_cond_timedwait_relative_np(&sleepers,l,&part) ? EWOULDBLOCK : (pri&PCATCH) && signalled ? EINTR : 0;
}
static void wakeup(void *channel) {(void)channel;pthread_cond_broadcast(&sleepers);}
typedef void *thread_t;
typedef int wait_result_t;
typedef int kern_return_t;
#define KERN_SUCCESS 0
static bool no_threads;
struct start {void (*run)(void *,wait_result_t); void *arg;};
static void *thread_main(void *p) {struct start s=*(struct start *)p;free(p);s.run(s.arg,0);return NULL;}
static thread_t current_thread(void) {return pthread_self();}
static kern_return_t kernel_thread_start(void (*run)(void *,wait_result_t),void *arg,thread_t *t)
{
    struct start *s=malloc(sizeof *s);
    *s=(struct start){run,arg};
    pthread_t p;
    if (no_threads || pthread_create(&p,NULL,thread_main,s)) {free(s);return 5;}
    *t=p;
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t t) {pthread_detach(t);}
static void thread_terminate(thread_t t) {(void)t;}         // the caller returns right after it

// Copies to and from the program
struct uio {uint8_t *at; ssize_t left; bool in;};
static ssize_t uio_resid(struct uio *u) {return u->left;}
static int uiomove(const char *data,int n,struct uio *u)
{
    if (n>u->left || !u->at) return EFAULT;
    if (u->in) memcpy((void *)(uintptr_t)data,u->at,(size_t)n); else memcpy(u->at,data,(size_t)n);
    u->at+=n;u->left-=n;
    return 0;
}

// The device nodes
struct proc;
struct cdevsw {
    int (*d_open)(dev_t,int,int,struct proc *),(*d_close)(dev_t,int,int,struct proc *);
    int (*d_read)(dev_t,struct uio *,int),(*d_write)(dev_t,struct uio *,int);
    void *d_ioctl,*d_stop,*d_reset,*d_ttys,*d_select,*d_mmap,*d_strategy,*d_reserved_1,*d_reserved_2; int d_type;
};
#define eno_ioctl NULL
#define eno_stop NULL
#define eno_reset NULL
#define eno_select NULL
#define eno_mmap NULL
#define eno_strat NULL
#define eno_getc NULL
#define eno_putc NULL
static const struct cdevsw *device_switch;
static struct node {unsigned made; uid_t uid; int mode; char name[32];} node[4];
static int cdevsw_add(int at,const struct cdevsw *c) {(void)at;device_switch=c;return 40;}
#define DEVFS_CHAR 0
__attribute__((format(printf,6,7))) static void *devfs_make_node(dev_t dev,int kind,uid_t uid,gid_t gid,int mode,const char *name,...)
{
    if (major(dev)!=40 || (unsigned)minor(dev)>3 || kind!=DEVFS_CHAR || gid) return NULL;
    struct node *const n=&node[minor(dev)];
    va_list a;
    va_start(a,name);
    vsnprintf(n->name,sizeof n->name,name,a);
    va_end(a);
    n->made++;n->uid=uid;n->mode=mode;
    return n;
}

// sysctl
struct sysctl_oid;
struct sysctl_req {void *oldptr; size_t oldlen; const void *newptr; size_t newlen;};
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp,void *arg1,intptr_t arg2,struct sysctl_req *req)
#define SYSCTL_PROC(parent,number,name,access,a1,a2,handler,format,text) \
    __attribute__((unused)) static int sysctl_##name(struct sysctl_req *r) {return handler(NULL,a1,a2,r);}
#define CTLTYPE_INT 0
#define CTLTYPE_STRING 0
#define CTLTYPE_OPAQUE 0
#define CTLFLAG_RW 0
#define CTLFLAG_RD 0
#define CTLFLAG_LOCKED 0
static int sysctl_out(struct sysctl_req *r,const void *data,size_t n)
{
    if (r->oldptr) {
        if (n>r->oldlen) return ENOMEM;
        memcpy(r->oldptr,data,n);
        r->oldptr=(char *)r->oldptr+n;r->oldlen-=n;
    }
    return 0;
}
#define SYSCTL_OUT(r,p,n) sysctl_out(r,p,n)
static int sysctl_handle_int(struct sysctl_oid *o,int *value,intptr_t a,struct sysctl_req *r)
{
    (void)o;(void)a;
    const int error=sysctl_out(r,value,sizeof *value);
    if (error || !r->newptr) return error;
    if (r->newlen!=sizeof *value) return EINVAL;
    memcpy(value,r->newptr,sizeof *value);
    return 0;
}
#define Z_WAITOK 0
#define Z_ZERO 0
#define kalloc_data(n,flags) calloc(1,n)
#define kfree_data(p,n) free(p)
