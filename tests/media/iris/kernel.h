// SPDX-License-Identifier: BSD-2-Clause-Patent
// As much of XNU and I/O Kit as PongIrisControl.c and PongVideoToolbox.cpp use, for door.cpp. build.sh gives the kernel's header names to it.
// It is strict where the kernel is: a lock that does not exist, one that is taken twice or let go by somebody else, a class
// that is made before its registration, memory given back twice or with another size: each ends the test like a panic.
#pragma once
#include <mach/kern_return.h>
#include <mach/mach_types.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/types.h>
#include <CommonCrypto/CommonDigest.h>
typedef struct task *door_task;         // pointers, as in the kernel
typedef struct thread *door_thread;
#define task_t door_task
#define thread_t door_thread
#ifdef __cplusplus
extern "C" {
#endif
void door_panic(const char *why,...) __attribute__((noreturn,format(printf,1,2)));

// ---- Locks and threads ----
typedef struct {const char *name;} lck_grp_t;
typedef struct lck_mtx {uint32_t magic; const lck_grp_t *group; pthread_mutex_t m; pthread_t owner;} lck_mtx_t;
#define DOOR_LOCK 0x6d757478u
#define LCK_GRP_DECLARE(var,text) lck_grp_t var={text}
#define LCK_MTX_DECLARE(var,grp) lck_mtx_t var={DOOR_LOCK,grp,PTHREAD_MUTEX_INITIALIZER,NULL}
typedef int wait_result_t;
enum {THREAD_UNINT=0, LCK_SLEEP_DEFAULT=0, kMicrosecondScale=1000};
void lck_mtx_lock(lck_mtx_t *l);
bool lck_mtx_try_lock(lck_mtx_t *l);
void lck_mtx_unlock(lck_mtx_t *l);
wait_result_t lck_mtx_sleep(lck_mtx_t *l,int action,const void *event,int how);
wait_result_t lck_mtx_sleep_deadline(lck_mtx_t *l,int action,const void *event,int how,uint64_t deadline);
void thread_wakeup(const void *event);
void clock_interval_to_deadline(uint32_t interval,uint32_t scale,uint64_t *deadline);
kern_return_t kernel_thread_start(void (*run)(void *,wait_result_t),void *argument,thread_t *made);
#define current_thread() ((thread_t)NULL)
void thread_deallocate(thread_t t);
kern_return_t thread_terminate(thread_t t);
void IOSleep(unsigned ms);
bool PE_parse_boot_argn(const char *name,void *to,int bytes);

// ---- Files ----
typedef struct vnode *vnode_t;
enum {VNODE_LOOKUP_NOFOLLOW_ANY=0x20};
#define vfs_context_kernel() NULL
int vnode_lookup(const char *path,int flags,vnode_t *found,void *context);
int vnode_put(vnode_t v);

// ---- Memory: all of it is counted ----
void *door_alloc(size_t n,bool zero);
void door_free(void *p,size_t n);
#define Z_WAITOK 0
#define Z_ZERO 4
#define kalloc_data(n,flags) door_alloc(n,(flags)&Z_ZERO)
#define kfree_data(p,n) door_free(p,n)

// ---- sysctl, /dev, and who asks ----
struct sysctl_req {const void *newptr; size_t newlen; char *oldptr; size_t room,used;};
struct sysctl_oid {const char *name; int kind,arg2; int (*handler)(struct sysctl_oid *oidp,void *arg1,int arg2,struct sysctl_req *req);};
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp,void *arg1,int arg2,struct sysctl_req *req)
#define SYSCTL_OUT(req,from,n) door_sysctl_out(req,from,n)
enum {CTLTYPE_INT=2, CTLTYPE_STRING=3, CTLFLAG_RD=0x80000000, CTLFLAG_WR=0x40000000, CTLFLAG_RW=0xc0000000, CTLFLAG_LOCKED=0x00800000};
#define SYSCTL_PROC(parent,number,called,access,ptr,arg,call,format,text) \
    __attribute__((constructor)) static void door_add_##called(void) {static struct sysctl_oid o={#called,(int)(access),arg,call};door_sysctl_add(&o);}
void door_sysctl_add(struct sysctl_oid *o);
int door_sysctl_out(struct sysctl_req *req,const void *from,size_t n);
int sysctl_handle_int(struct sysctl_oid *oidp,void *value,int unused,struct sysctl_req *req);
typedef int64_t user_ssize_t;
struct uio {const uint8_t *from; user_ssize_t left;};
struct proc;
static inline user_ssize_t uio_resid(struct uio *u) {return u->left;}
int uiomove(char *to,int n,struct uio *u);
#ifndef __cplusplus
struct cdevsw {
    int (*d_open)(dev_t,int,int,struct proc *),(*d_close)(dev_t,int,int,struct proc *),(*d_write)(dev_t,struct uio *,int);
    void *d_read,*d_ioctl,*d_stop,*d_reset,*d_select,*d_mmap,*d_strategy,*d_reserved_1,*d_reserved_2;
};
int cdevsw_add(int at,const struct cdevsw *sw);
int cdevsw_remove(int at,const struct cdevsw *sw);
enum {DEVFS_CHAR, UID_ROOT=0, GID_WHEEL=0};
void *devfs_make_node(dev_t dev,int kind,int uid,int gid,int mode,const char *name);
#define eno_rdwrt NULL
#define eno_ioctl NULL
#define eno_stop NULL
#define eno_reset NULL
#define eno_select NULL
#define eno_mmap NULL
#define eno_strat NULL
#define eno_getc NULL
#define eno_putc NULL
#endif
void *kauth_cred_get(void);
int kauth_cred_issuser(void *who);
#define SHA256_CTX CC_SHA256_CTX
#define SHA256_Init CC_SHA256_Init
#define SHA256_Update CC_SHA256_Update
#define SHA256_Final CC_SHA256_Final
#ifdef __cplusplus
}

// ---- I/O Kit ----
#include <IOKit/IOReturn.h>
#include <atomic>
#include <deque>
#include <map>
#include <string>
#include <vector>
typedef uint32_t UInt32;
typedef uint32_t IOOptionBits;
typedef uint64_t io_user_reference_t;
struct kmod_info_t {char name[64];};
extern const task_t kernel_task;
#define page_size 16384ull
extern "C" {
task_t current_task(void);
void task_reference(task_t t);
void task_deallocate(task_t t);
kern_return_t mach_port_deallocate(ipc_space_t space,mach_port_name_t name);
void IOLog(const char *format,...) __attribute__((format(printf,1,2)));
}
typedef lck_mtx_t IOLock;
IOLock *IOLockAlloc(void);
void IOLockFree(IOLock *l);
#define IOLockLock lck_mtx_lock
#define IOLockUnlock lck_mtx_unlock
#define IOLockSleep(l,event,how) lck_mtx_sleep(l,LCK_SLEEP_DEFAULT,event,how)
#define IOLockSleepDeadline(l,event,until,how) lck_mtx_sleep_deadline(l,LCK_SLEEP_DEFAULT,event,how,until)
#define IOLockWakeup(l,event,one) thread_wakeup(event)
#define IOMallocZero(n) door_alloc(n,true)
#define IOMallocData(n) door_alloc(n,false)
#define IOFree(p,n) door_free(p,n)
#define IOFreeData(p,n) door_free(p,n)
inline bool OSCompareAndSwap(UInt32 a,UInt32 b,volatile UInt32 *p) {return __atomic_compare_exchange_n(p,&a,b,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);}
template <class T> bool OSCompareAndSwapPtr(std::nullptr_t,T *b,T **p) {T *a=nullptr;return __atomic_compare_exchange_n(p,&a,b,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);}

class OSObject {
    std::atomic<int> count{1};
public:
    OSObject();
    virtual ~OSObject();
    static void *operator new(size_t n) noexcept {return door_alloc(n,true);}      // noexcept: `new` may answer nullptr, as in the kernel
    static void operator delete(void *p,size_t n) {door_free(p,n);}
    virtual bool init(void) {return true;}
    virtual void free(void) {delete this;}
    void retain(void) {if (count++<1) door_panic("an object is used after its end");}
    void release(void) {const int n=--count;if (n<0) door_panic("an object is let go too often");if (!n) free();}
    int held(void) const {return count;}
};
#define OSSafeReleaseNULL(p) do {if (p) (p)->release();(p)=nullptr;} while (0)
#define OSDynamicCast(type,p) dynamic_cast<type *>(p)
#define OSTypeAlloc(type) new type
struct OSString : OSObject {std::string text;explicit OSString(const char *s):text(s) {}const char *getCStringNoCopy(void) const {return text.c_str();}};
struct OSSymbol : OSString {using OSString::OSString;static const OSSymbol *withCString(const char *s) {return new OSSymbol(s);}
    void release(void) const {const_cast<OSSymbol *>(this)->OSObject::release();}};
struct OSDictionary : OSObject {std::string wanted;};
// The classes of PongVideoToolbox.cpp. In the kernel its only static initializer registers them, and publish() calls that.
struct OSMetaClass {
    static void *preModLoad(const char *name);
    static kern_return_t postModLoad(void *load);
    static const OSMetaClass *copyMetaClassWithName(const OSSymbol *name);
    void releaseMetaClass(void) const {}
};
enum {kOSReturnSuccess=0};
struct DoorClass {const char *name; OSObject *(*make)(void);};
void door_class(DoorClass c);           // it exists in the image
void door_made(const char *name);       // panics unless it is registered
#define OSDeclareDefaultStructors(c) public: c();
#define OSDefineMetaClassAndStructors(c,parent) c::c() {door_made(#c);} static OSObject *door_make_##c(void) {return new c;} \
    __attribute__((constructor)) static void door_know_##c(void) {door_class({#c,door_make_##c});}

struct IOMemoryMap : OSObject {uint8_t *at; uint64_t n;IOMemoryMap(uint8_t *a,uint64_t b):at(a),n(b) {}
    uint64_t getAddress(void) const {return uint64_t(uintptr_t(at));}uint64_t getVirtualAddress(void) const {return getAddress();}uint64_t getLength(void) const {return n;}};
enum : IOOptionBits {kIODirectionInOut=3, kIOMemoryKernelUserShared=0x10000, kIOMapAnywhere=1, kIOServiceSynchronous=2};
struct IOMemoryDescriptor : OSObject {
    uint8_t *at=nullptr; uint64_t n=0; bool wired=false;
    static IOMemoryDescriptor *withAddressRange(uint64_t base,uint64_t size,IOOptionBits way,task_t task);
    ~IOMemoryDescriptor() override {if (wired) door_panic("memory given up while it is wired");}
    IOReturn prepare(void);
    IOReturn complete(void) {if (!wired) door_panic("complete without prepare");wired=false;return kIOReturnSuccess;}
    IOMemoryMap *createMappingInTask(task_t task,uint64_t where,IOOptionBits options);
};
struct IOBufferMemoryDescriptor : IOMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(task_t task,IOOptionBits options,vm_size_t size,uint64_t align);
    ~IOBufferMemoryDescriptor() override;
    void *getBytesNoCopy(void) const {return at;}
};
struct IOSharedDataQueue : OSObject {
    pthread_mutex_t m=PTHREAD_MUTEX_INITIALIZER; std::deque<std::vector<uint8_t>> rows; size_t capacity,used=0; mach_port_t port=0;
    static IOSharedDataQueue *withCapacity(UInt32 n);
    IOMemoryDescriptor *getMemoryDescriptor(void);
    void setNotificationPort(mach_port_t p) {port=p;}
    bool enqueue(void *from,UInt32 n);
};
class IOUserClient;
struct OSIterator : OSObject {std::vector<OSObject *> all; size_t at=0;~OSIterator() override {for (OSObject *o : all) o->release();}OSObject *getNextObject(void) {return at<all.size() ? all[at++] : nullptr;}};
class IOService : public OSObject {
public:
    std::map<std::string,std::string> properties; OSString *creator=nullptr; std::vector<IOService *> clients; IOService *provider=nullptr; bool inactive=false,registered=false;
    virtual bool start(IOService *) {return true;}
    virtual void stop(IOService *) {}
    bool attach(IOService *to);
    void detach(IOService *from);
    virtual bool terminate(IOOptionBits options=0);
    bool isInactive(void) const {return inactive;}
    void registerService(IOOptionBits options=0);
    void setProperty(const char *key,const char *value) {properties[key]=value;}
    OSObject *getProperty(const char *key) const {return strcmp(key,"IOUserClientCreator") ? nullptr : creator;}
    ~IOService() override {OSSafeReleaseNULL(creator);}
    OSIterator *getClientIterator(void);
    virtual IOReturn newUserClient(task_t owner,void *token,UInt32 type,OSDictionary *properties,IOUserClient **made);
    static IOService *getResourceService(void);
    static OSDictionary *serviceMatching(const char *name);
    static IOService *waitForMatchingService(OSDictionary *match,uint64_t ns);
};
#define kIOUserClientCreatorKey "IOUserClientCreator"
struct IOExternalMethodDispatch;
struct IOExternalMethodArgumentsOpaque;
struct IOExternalMethodArguments {
    uint32_t version,selector; const uint64_t *scalarInput; uint32_t scalarInputCount; const void *structureInput; uint32_t structureInputSize;
    uint64_t *scalarOutput; uint32_t scalarOutputCount; void *structureOutput; uint32_t structureOutputSize;
};
enum {kIOExternalMethodArgumentsCurrentVersion=2};
class IOUserClient : public IOService {
public:
    virtual bool initWithTask(task_t,void *,UInt32,OSDictionary *) {return true;}
    virtual IOReturn clientClose(void) {return kIOReturnUnsupported;}
    virtual IOReturn externalMethod(uint32_t,IOExternalMethodArguments *,IOExternalMethodDispatch *,OSObject *,void *) {return kIOReturnUnsupported;}
    virtual IOReturn registerNotificationPort(mach_port_t,UInt32,io_user_reference_t) {return kIOReturnUnsupported;}
    IOReturn callExternalMethod(uint32_t selector,IOExternalMethodArguments *a) {return externalMethod(selector,a,nullptr,nullptr,nullptr);}
    static void releaseNotificationPort(mach_port_t p);
};
class IOUserClient2022 : public IOUserClient {public: using IOUserClient::externalMethod;virtual IOReturn externalMethod(uint32_t,IOExternalMethodArgumentsOpaque *) {return kIOReturnUnsupported;}};
#endif
