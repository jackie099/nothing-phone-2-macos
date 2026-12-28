// Host stand-ins for the kernel parts Slpi.cpp and SlpiControl.c use. No real hardware anywhere.
#pragma once
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <pthread.h>
#include <string>
#include <sys/types.h>
#include <sys/param.h>
#include <unistd.h>
#include <CommonCrypto/CommonDigest.h>
#define KERNEL 1
#undef PAGE_SIZE
#define PAGE_SIZE 16384
using boolean_t=int; using ppnum_t=uint32_t;
using IOByteCount=size_t; using IOOptionBits=unsigned; using IOReturn=int;
constexpr unsigned kIODirectionInOut=1,kIOMemoryPhysicallyContiguous=2,kIOMemoryMapperNone=4,kIOMapInhibitCache=16,kIOMapWriteCombineCache=32,kIOMapAnywhere=64;
constexpr int kernel_task=0;
static std::string logbuf;
static pthread_mutex_t mock_lock=PTHREAD_MUTEX_INITIALIZER;    // the stand-ins themselves
struct Mock {Mock() {pthread_mutex_lock(&mock_lock);} ~Mock() {pthread_mutex_unlock(&mock_lock);}};
static void IOLog(const char *f,...) __attribute__((format(printf,1,2)));
static void IOLog(const char *f,...) {
    char line[600]; va_list ap; va_start(ap,f); vsnprintf(line,sizeof line,f,ap); va_end(ap);
    Mock m; logbuf+=line; if (getenv("SHOW")) fputs(line,stdout);
}
static uint64_t mach_absolute_time() {timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return uint64_t(t.tv_sec)*1000000000+uint64_t(t.tv_nsec);}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n) {*n=t;}
static void IODelay(unsigned) {}
static void IOSleep(unsigned);                       // the simulated DSP runs here
// Physical memory and registers, by address.
static uintptr_t physical_window(uint64_t pa,size_t n);
struct IOMemoryMap {
    uintptr_t va; size_t n;
    size_t getLength() {return n;} uintptr_t getVirtualAddress() {return va;} void release() {}
};
struct IOMemoryDescriptor {
    uint64_t pa; size_t n;
    static IOMemoryDescriptor *withPhysicalAddress(uint64_t pa,size_t n,unsigned) {assert(!(pa&16383)&&!(n&16383)); return new IOMemoryDescriptor{pa,n};}
    IOMemoryMap *map(unsigned) {return new IOMemoryMap{physical_window(pa,n),n};}
    void release() {delete this;}
};
struct IOMapper {static IOMapper *gSystem;};
IOMapper *IOMapper::gSystem=nullptr;
static std::map<uint64_t,uint8_t *> ram;              // 16 KiB pages handed out
static uint64_t next_page=0x880000000ull;
struct IOBufferMemoryDescriptor {
    uint8_t *va; uint64_t pa;
    static IOBufferMemoryDescriptor *inTaskWithOptions(int,unsigned o,size_t n,size_t a) {
        assert(n==16384&&a==16384&&o==(kIODirectionInOut|kIOMemoryPhysicallyContiguous|kIOMemoryMapperNone));
        auto p=(uint8_t *)aligned_alloc(16384,16384); memset(p,0x5a,16384);
        Mock m; next_page+=3*16384; ram[next_page]=p; return new IOBufferMemoryDescriptor{p,next_page};
    }
    uint64_t getPhysicalSegment(int,IOByteCount *n,unsigned) {*n=16384; return pa;}
    void *getBytesNoCopy() {return va;}
    void release() {}
};
using thread_t=void *; using wait_result_t=int;
constexpr int KERN_SUCCESS=0;
static pthread_t worker_thread; static bool worker_made;
struct Start {void (*f)(void *,int);};
static int kernel_thread_start(void (*f)(void *,int),void *,thread_t *) {
    if (worker_made) pthread_join(worker_thread,nullptr);
    worker_made=true;
    return pthread_create(&worker_thread,nullptr,[](void *p)->void * {auto s=(Start *)p; s->f(nullptr,0); delete s; return nullptr;},new Start{f});
}
static void thread_deallocate(thread_t) {} static void *current_thread() {return nullptr;} static void thread_terminate(void *) {}
// bsd
typedef pthread_mutex_t lck_mtx_t;
#define LCK_GRP_DECLARE(a,b) int a __attribute__((unused))
#define LCK_MTX_DECLARE(a,b) lck_mtx_t a=PTHREAD_ERRORCHECK_MUTEX_INITIALIZER
static void lck_mtx_lock(lck_mtx_t *m) {assert(!pthread_mutex_lock(m));}
static void lck_mtx_unlock(lck_mtx_t *m) {assert(!pthread_mutex_unlock(m));}
static pthread_cond_t cv=PTHREAD_COND_INITIALIZER;
static void wakeup(void *) {pthread_cond_broadcast(&cv);}
#undef PZERO
#undef PCATCH
#define PZERO 22
#define PCATCH 256
static int msleep(void *,lck_mtx_t *m,int,const char *,timespec *t) {
    int rc=pthread_cond_timedwait_relative_np(&cv,m,t);
    return rc==ETIMEDOUT ? EWOULDBLOCK : rc;
}
static bool is_root=true;
static int kauth_cred_get() {return 0;} static bool kauth_cred_issuser(int) {return is_root;}
enum {Z_WAITOK=1,Z_ZERO=2};
struct Any {void *p; template<class T> operator T *() {return (T *)p;}};
static Any kalloc_data(size_t n,int f) {return {f&Z_ZERO?calloc(1,n):malloc(n)};}
static void kfree_data(void *p,size_t) {free(p);}
enum uio_rw_t {UIO_READ,UIO_WRITE};
typedef long long user_ssize_t;
struct uio {uint8_t *p; user_ssize_t n; off_t at; uio_rw_t rw;};
static user_ssize_t uio_resid(uio *u) {return u->n;} static off_t uio_offset(uio *u) {return u->at;} static uio_rw_t uio_rw(uio *u) {return u->rw;}
static int uiomove(const char *k,int n,uio *u) {
    if (n>u->n) n=(int)u->n;
    if (u->rw==UIO_READ) memcpy(u->p,k,n); else memcpy((char *)k,u->p,n);
    u->p+=n; u->n-=n; u->at+=n; return 0;
}
#define FREAD 1
#define FWRITE 2
#define IO_NDELAY 0x10
struct proc;
struct cdevsw {int (*d_open)(dev_t,int,int,proc *); int (*d_close)(dev_t,int,int,proc *); int (*d_read)(dev_t,uio *,int); int (*d_write)(dev_t,uio *,int);
    int d_ioctl,d_stop,d_reset,d_select,d_mmap,d_strategy,d_reserved_1,d_reserved_2;};
enum {eno_ioctl,eno_stop,eno_reset,eno_select,eno_mmap,eno_strat,eno_getc,eno_putc};
static const cdevsw *registered;
static int cdevsw_add(int,const cdevsw *c) {assert(!registered); registered=c; return 30;}
static int cdevsw_remove(int,const cdevsw *) {return 0;}
enum {DEVFS_CHAR,UID_ROOT=0,GID_WHEEL=0};
static int made;
static void *devfs_make_node(dev_t,int,int,int,int mode,const char *,const char *) {assert(!(mode&077)); made++; return &made;}
static void devfs_remove(void *) {}
#define SHA256_CTX CC_SHA256_CTX
#define SHA256_Init CC_SHA256_Init
#define SHA256_Update CC_SHA256_Update
#define SHA256_Final CC_SHA256_Final
struct sysctl_oid {}; struct sysctl_req {const void *newptr; size_t newlen; void *oldptr; size_t oldlen;};
#define SYSCTL_HANDLER_ARGS (sysctl_oid *oidp,void *arg1,int arg2,sysctl_req *req)
#define SYSCTL_PROC(...)
static int SYSCTL_OUT(sysctl_req *r,const void *p,size_t n) {if (r->oldptr) {assert(n<=r->oldlen); memcpy(r->oldptr,p,n);} return 0;}
static int SYSCTL_IN(sysctl_req *r,void *p,size_t n) {memcpy(p,r->newptr,n); return 0;}
static int sysctl_handle_int(sysctl_oid *,int *v,int,sysctl_req *r) {
    SYSCTL_OUT(r,v,4); if (r->newptr) memcpy(v,r->newptr,4); return 0;
}
