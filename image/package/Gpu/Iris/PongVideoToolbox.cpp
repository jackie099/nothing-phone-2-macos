// SPDX-License-Identifier: BSD-2-Clause-Patent
// The door that VideoToolbox looks for: a program that finds the service AppleVideoToolboxParavirtualizationDriver takes itself for
// a guest of a virtual machine and asks the "host" for decoders. The transport and the way to a program's surfaces are derived from
// UniXNU QcomIris d037ff9, kernel/VtParavirt.cpp and VtHost.cpp (same licence). Nothing is registered before kern.pong_vt is 1,
// and with 0 the service goes away: programs started then see a Mac without it.
//   selector 0  {size} -> {capacity, address of the send buffer, address of the queue}, both mapped into the program
//   selector 1, 2  a session's UUID comes and goes      selector 4  the queue was read
//   selector 3  {bytes, up to five surface numbers} -> {0}: the message that is now in the send buffer
//   notification port 0: something is in the queue
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOSharedDataQueue.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <mach/mach_port.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <kern/task.h>
#include <sys/errno.h>
#include "PongVtHost.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" {
int proc_selfpid(void);
ipc_space_t get_task_ipcspace(task_t);
extern lck_mtx_t pong_vt_lock;          // PongIrisControl.c: there since the kernel started, whatever was switched on or off
int pong_vt_switch(bool on);
void pong_vt_classes(void) __asm__("__GLOBAL__sub_I_PongVideoToolbox.cpp");
}

class AppleVideoToolboxParavirtualizationDriver : public IOService {
    OSDeclareDefaultStructors(AppleVideoToolboxParavirtualizationDriver)
public:
    bool start(IOService *provider) override
    {
        if (!IOService::start(provider)) return false;
        setProperty("IOUserClientClass","AppleVideoToolboxParavirtualizationUserClient");
        registerService(kIOServiceSynchronous);
        return true;
    }
};
OSDefineMetaClassAndStructors(AppleVideoToolboxParavirtualizationDriver,IOService)

class AppleVideoToolboxParavirtualizationUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleVideoToolboxParavirtualizationUserClient)
    typedef IOUserClient super;
    enum : uint32_t {First=0x4000, Most=24u<<20, MostOfAll=192u<<20, Queue=256*1024, Small=512, Surfaces=5};
    static uint32_t of_all;                                     // bytes of all send buffers, which are wired
    task_t owner;
    int pid;
    IOLock *lock,*out;                                          // one message at a time; one writer of the queue at a time
    IOBufferMemoryDescriptor *send; IOMemoryMap *send_map;
    IOSharedDataQueue *queue; IOMemoryMap *queue_map; mach_port_t told;     // told: a send right, ours to release
    uint64_t capacity;
    struct vt_client *host;
    IOReturn buffers(uint64_t size,uint64_t *answer);
    IOReturn message(const IOExternalMethodArguments *a);
    void leave(void);
public:
    bool initWithTask(task_t task,void *token,UInt32 type,OSDictionary *properties) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn clientClose(void) override;
    void free(void) override;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) override;
    IOReturn registerNotificationPort(mach_port_t port,UInt32 type,io_user_reference_t) override;
    bool put(const uint8_t *bytes,uint32_t n);
    task_t program(void) const {return owner;}
    int program_id(void) const {return pid;}
};
OSDefineMetaClassAndStructors(AppleVideoToolboxParavirtualizationUserClient,IOUserClient)
uint32_t AppleVideoToolboxParavirtualizationUserClient::of_all;
using Client=AppleVideoToolboxParavirtualizationUserClient;

bool Client::initWithTask(task_t task,void *token,UInt32 type,OSDictionary *properties)
{
    if (type || !super::initWithTask(task,token,type,properties)) return false;
    task_reference(task);                                       // the surfaces are closed after the program is gone
    owner=task;
    pid=proc_selfpid();
    lock=IOLockAlloc();
    out=IOLockAlloc();
    return lock && out;
}
bool Client::start(IOService *provider)
{
    if (!super::start(provider)) return false;
    retain();                                                   // the host's, until vt_os_drop
    host=vt_client_open(this);
    if (host) return true;
    release();
    super::stop(provider);
    return false;
}
void Client::leave(void)
{
    IOLockLock(lock);
    struct vt_client *h=host;
    host=nullptr;
    IOLockUnlock(lock);
    if (h) vt_client_close(h);
}
IOReturn Client::clientClose(void)
{
    leave();
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}
void Client::stop(IOService *provider)
{
    leave();
    super::stop(provider);
}
void Client::free(void)
{
    OSSafeReleaseNULL(send_map);
    OSSafeReleaseNULL(send);
    OSSafeReleaseNULL(queue_map);
    OSSafeReleaseNULL(queue);
    releaseNotificationPort(told);
    __atomic_fetch_sub(&of_all,uint32_t(capacity),__ATOMIC_RELAXED);
    if (lock) IOLockFree(lock);
    if (out) IOLockFree(out);
    if (owner) task_deallocate(owner);
    super::free();
}
IOReturn Client::buffers(uint64_t size,uint64_t *answer)        // the send buffer grows with the largest message
{
    if (size>Most) return kIOReturnNoMemory;
    size=size<First ? First : (size+page_size-1)&~uint64_t(page_size-1);
    if (!queue) {
        IOSharedDataQueue *q=IOSharedDataQueue::withCapacity(Queue);
        IOMemoryDescriptor *m=q ? q->getMemoryDescriptor() : nullptr;
        queue_map=m ? m->createMappingInTask(owner,0,kIOMapAnywhere) : nullptr;
        OSSafeReleaseNULL(m);
        if (!queue_map) {OSSafeReleaseNULL(q);return kIOReturnNoMemory;}
        IOLockLock(out);
        queue=q;
        IOLockUnlock(out);
    }
    if (!send || size>capacity) {
        if (__atomic_add_fetch(&of_all,uint32_t(size),__ATOMIC_RELAXED)>MostOfAll) {
            __atomic_fetch_sub(&of_all,uint32_t(size),__ATOMIC_RELAXED);
            return kIOReturnNoMemory;
        }
        auto b=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared),vm_size_t(size),page_size);
        if (b) bzero(b->getBytesNoCopy(),size_t(size));
        IOMemoryMap *m=b ? b->createMappingInTask(owner,0,kIOMapAnywhere) : nullptr;
        __atomic_fetch_sub(&of_all,uint32_t(m ? capacity : size),__ATOMIC_RELAXED);
        if (!m) {OSSafeReleaseNULL(b);return kIOReturnNoMemory;}
        OSSafeReleaseNULL(send_map);
        OSSafeReleaseNULL(send);
        send=b;
        send_map=m;
        capacity=size;
    }
    answer[0]=capacity;
    answer[1]=send_map->getAddress();
    answer[2]=queue_map->getAddress();
    return kIOReturnSuccess;
}
IOReturn Client::message(const IOExternalMethodArguments *a)
{
    const uint64_t n=a->scalarInput[0];
    uint32_t ids[Surfaces]; unsigned count=0;
    uint8_t small[Small];
    if (!host) return kIOReturnNotOpen;
    if (!send || n<48 || n>capacity) return kIOReturnBadArgument;
    while (count<Surfaces && count+1<a->scalarInputCount && a->scalarInput[count+1]) {ids[count]=uint32_t(a->scalarInput[count+1]);count++;}
    // The program can still write to the buffer: what is checked and used is a copy.
    auto copy=n<=Small ? small : static_cast<uint8_t *>(IOMallocData(vm_size_t(n)));
    if (!copy) return kIOReturnNoMemory;
    memcpy(copy,send->getBytesNoCopy(),size_t(n));
    const bool taken=vt_message(host,copy,uint32_t(n),ids,count);
    if (copy!=small) IOFreeData(copy,vm_size_t(n));
    return taken ? kIOReturnSuccess : kIOReturnError;
}
IOReturn Client::externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *)
{
    IOReturn r=kIOReturnUnsupported;
    if (current_task()!=owner) return kIOReturnNotPermitted;    // a connection that was handed on
    IOLockLock(lock);
    switch (selector) {
    case 0:
        r=a->scalarInputCount==1 && a->scalarOutputCount>=3 ? buffers(a->scalarInput[0],a->scalarOutput) : kIOReturnBadArgument;
        if (!r) a->scalarOutputCount=3;
        break;
    case 1: case 2: r=a->structureInputSize==16 ? kIOReturnSuccess : kIOReturnBadArgument;break;
    case 3:
        r=a->scalarInputCount>=1 && a->scalarInputCount<=1+Surfaces && a->scalarOutputCount>=1 ? message(a) : kIOReturnBadArgument;
        if (!r) {a->scalarOutput[0]=0;a->scalarOutputCount=1;}
        break;
    case 4: r=kIOReturnSuccess;break;
    }
    IOLockUnlock(lock);
    return r;
}
IOReturn Client::registerNotificationPort(mach_port_t port,UInt32 type,io_user_reference_t)
{
    uint64_t answer[3];
    if (type) return kIOReturnBadArgument;
    IOLockLock(lock);
    const IOReturn r=queue ? kIOReturnSuccess : buffers(First,answer);
    if (!r) {
        IOLockLock(out);
        const mach_port_t old=told;
        queue->setNotificationPort(port);
        told=port;
        IOLockUnlock(out);
        releaseNotificationPort(old);
    }
    IOLockUnlock(lock);
    return r;
}
bool Client::put(const uint8_t *bytes,uint32_t n)
{
    IOLockLock(out);
    const bool good=queue && queue->enqueue(const_cast<uint8_t *>(bytes),n);
    IOLockUnlock(out);
    return good;
}

// ---- What PongVtHost.cpp needs ----
static bool rung;                       // under pong_vt_lock
static uint64_t after(uint64_t ns)
{
    uint64_t t;
    clock_interval_to_deadline(uint32_t(ns/1000),kMicrosecondScale,&t);
    return t;
}
extern "C" {
void vt_os_lock(void) {lck_mtx_lock(&pong_vt_lock);}
void vt_os_unlock(void) {lck_mtx_unlock(&pong_vt_lock);}
void vt_os_wake(void) {rung=true;thread_wakeup(&rung);}
void vt_os_wait(void) {lck_mtx_sleep_deadline(&pong_vt_lock,LCK_SLEEP_DEFAULT,&rung,THREAD_UNINT,after(50000000));}
void *vt_os_alloc(size_t n) {return IOMallocZero(vm_size_t(n));}
void vt_os_free(void *p,size_t n) {if (p) IOFree(p,vm_size_t(n));}
void *vt_os_bytes(size_t n) {return IOMallocData(vm_size_t(n));}
void vt_os_bytes_free(void *p,size_t n) {IOFreeData(p,vm_size_t(n));}
bool vt_os_send(void *port,const uint8_t *bytes,uint32_t n) {return static_cast<Client *>(port)->put(bytes,n);}
void vt_os_drop(void *port) {static_cast<Client *>(port)->release();}
}

// ---- Surfaces. The program's own connection to IOSurface answers for those that it made itself with an error (the framework only
// asks for ones that it does not know), so we open one more in its name, and look them up there. ----
namespace {
enum : uint32_t {SurfaceRelease=1, SurfaceLookup=4, SurfaceFromPort=0x22, SurfacePort=0x23, SurfaceAnswer=0xc68};
struct Surfaces {IOUserClient *client,*holder; int pid;};
IOService *surface_root(void)
{
    static IOService *root;
    if (!root) {
        OSDictionary *match=IOService::serviceMatching("IOSurfaceRoot");
        IOService *found=match ? IOService::waitForMatchingService(match,1000000000ULL) : nullptr;
        OSSafeReleaseNULL(match);
        if (found && !OSCompareAndSwapPtr(nullptr,found,&root)) found->release();
    }
    return root;
}
IOReturn surface_call(IOUserClient *client,uint32_t selector,const uint64_t *in,uint32_t ins,uint64_t *out,uint32_t outs,void *answer,uint32_t bytes)
{
    IOExternalMethodArguments a={};
    a.version=kIOExternalMethodArgumentsCurrentVersion;
    a.selector=selector;
    a.scalarInput=in;a.scalarInputCount=ins;
    a.scalarOutput=out;a.scalarOutputCount=outs;
    a.structureOutput=answer;a.structureOutputSize=bytes;
    IOUserClient2022 *now=OSDynamicCast(IOUserClient2022,client);
    return now ? now->externalMethod(selector,reinterpret_cast<IOExternalMethodArgumentsOpaque *>(&a)) : client->callExternalMethod(selector,&a);
}
// The connection that the program opened itself. It has the surfaces that others gave to the program (WebKit's pools).
IOUserClient *own_client(int pid)
{
    IOService *root=surface_root();
    OSIterator *all=root ? root->getClientIterator() : nullptr;
    IOUserClient *found=nullptr;
    char prefix[24];
    if (!all) return nullptr;
    snprintf(prefix,sizeof prefix,"pid %d,",pid);
    while (OSObject *o=all->getNextObject()) {
        IOUserClient *c=OSDynamicCast(IOUserClient,o);
        OSString *creator=c ? OSDynamicCast(OSString,c->getProperty(kIOUserClientCreatorKey)) : nullptr;
        if (!creator || strncmp(creator->getCStringNoCopy(),prefix,strlen(prefix))) continue;
        c->retain();
        found=c;
        break;
    }
    all->release();
    return found;
}
}
extern "C" {
void *vt_os_surfaces(void *port)                                // on the program's thread, like the next one
{
    auto p=static_cast<Client *>(port);
    IOService *root=surface_root();
    IOUserClient *c=nullptr;
    if (!root || current_task()!=p->program() || root->newUserClient(p->program(),p->program(),0,nullptr,&c)!=kIOReturnSuccess || !c) return nullptr;
    auto s=static_cast<Surfaces *>(IOMallocZero(sizeof(Surfaces)));
    if (!s) {c->clientClose();c->release();return nullptr;}
    s->client=c;
    s->pid=p->program_id();
    return s;
}
bool vt_os_surface(void *surfaces,uint32_t id,struct vt_surface *to)
{
    auto s=static_cast<Surfaces *>(surfaces);
    auto answer=static_cast<uint8_t *>(IOMallocZero(SurfaceAnswer));
    if (!answer) return false;
    const uint64_t in=id;
    IOReturn r=surface_call(s->client,SurfaceLookup,&in,1,nullptr,0,answer,SurfaceAnswer);
    if (r==kIOReturnNotPermitted) {                             // made by another program: through a port, as programs do it
        if (!s->holder) s->holder=own_client(s->pid);
        const uint64_t make[2]={id,0};
        uint64_t port=0;
        if (s->holder && surface_call(s->holder,SurfacePort,make,2,&port,1,nullptr,0)==kIOReturnSuccess) {
            r=surface_call(s->client,SurfaceFromPort,&port,1,nullptr,0,answer,SurfaceAnswer);
            mach_port_deallocate(get_task_ipcspace(current_task()),mach_port_name_t(port));
        }
    }
    bool good=false;
    if (r==kIOReturnSuccess) {
        const auto u64=[&](uint32_t at) {uint64_t v;memcpy(&v,answer+at,8);return v;};
        const auto u32=[&](uint32_t at) {uint32_t v;memcpy(&v,answer+at,4);return v;};
        *to={u32(0x18),u32(0x48),u64(0),u64(0x20),{}};
        for (unsigned p=0;p<2;p++) {const uint32_t at=0x88+p*0x98;to->plane[p]={u64(at),u64(at+8),u64(at+0x18),u64(at+0x20)};}
        good=to->id==id && to->base && to->size && to->size<=(256u<<20) && u32(0x58)==2;
        if (!good) vt_os_surface_done(surfaces,id);
    }
    IOFree(answer,SurfaceAnswer);
    return good;
}
void vt_os_surface_done(void *surfaces,uint32_t id)
{
    const uint64_t in=id;
    surface_call(static_cast<Surfaces *>(surfaces)->client,SurfaceRelease,&in,1,nullptr,0,nullptr,0);
}
void vt_os_surfaces_close(void *surfaces)
{
    auto s=static_cast<Surfaces *>(surfaces);
    s->client->clientClose();
    s->client->release();
    OSSafeReleaseNULL(s->holder);
    IOFree(s,sizeof *s);
}
// Wired and mapped for this picture only: the program's pool may give a surface up at any time.
bool vt_os_copy(void *port,const struct vt_surface *s,const struct iris_picture *p)
{
    IOMemoryDescriptor *m=IOMemoryDescriptor::withAddressRange(s->base,s->size,kIODirectionInOut,static_cast<Client *>(port)->program());
    if (!m) return false;
    bool good=false;
    if (m->prepare()==kIOReturnSuccess) {
        IOMemoryMap *map=m->createMappingInTask(kernel_task,0,kIOMapAnywhere);
        if (map && map->getLength()>=s->size) good=vt_copy(reinterpret_cast<uint8_t *>(map->getVirtualAddress()),s,p);
        OSSafeReleaseNULL(map);
        m->complete();
    }
    m->release();
    return good;
}
}

// ---- On and off ----
static void decoder_thread(void *,wait_result_t)
{
    for (;;) {
        const uint32_t wait=vt_round();
        vt_os_lock();
        if (!rung && wait==VtForever) lck_mtx_sleep(&pong_vt_lock,LCK_SLEEP_DEFAULT,&rung,THREAD_UNINT);
        else if (!rung && wait) lck_mtx_sleep_deadline(&pong_vt_lock,LCK_SLEEP_DEFAULT,&rung,THREAD_UNINT,after(uint64_t(wait)*1000000));
        rung=false;
        vt_os_unlock();
    }
}
static AppleVideoToolboxParavirtualizationDriver *driver;
static int publish(void)
{
    static bool tried,known;            // a second registration of the same classes would be a panic
    if (!known) {
        if (tried) return ENXIO;
        // If macOS itself brings these classes one day, they are not ours to define.
        static const char *const names[]={"AppleVideoToolboxParavirtualizationDriver","AppleVideoToolboxParavirtualizationUserClient"};
        for (const char *n : names) {
            const OSSymbol *name=OSSymbol::withCString(n);
            const OSMetaClass *there=name ? OSMetaClass::copyMetaClassWithName(name) : nullptr;
            OSSafeReleaseNULL(name);
            if (there) {there->releaseMetaClass();return EEXIST;}
        }
        void *load=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (!load) return ENOMEM;
        tried=true;
        pong_vt_classes();
        if (OSMetaClass::postModLoad(load)!=kOSReturnSuccess) return ENXIO;
        known=true;
    }
    IOService *root=IOService::getResourceService();
    auto d=OSTypeAlloc(AppleVideoToolboxParavirtualizationDriver);
    if (!d || !root || !d->init() || !d->attach(root)) {OSSafeReleaseNULL(d);return ENOMEM;}
    if (!d->start(root)) {d->detach(root);d->release();return ENXIO;}
    driver=d;
    return 0;
}
int pong_vt_switch(bool on)                                     // from sysctl, which lets one in at a time
{
    static thread_t thread;
    static int32_t busy;
    if (!OSCompareAndSwap(0,1,reinterpret_cast<volatile UInt32 *>(&busy))) return EBUSY;
    int e=0;
    if (on) {
        if (!thread && kernel_thread_start(decoder_thread,nullptr,&thread)!=KERN_SUCCESS) {thread=nullptr;e=ENOMEM;}
        if (!e) e=vt_switch(true);
        if (!e && !driver && (e=publish())) vt_switch(false);
    } else {
        e=vt_switch(false);             // first: the end of the service closes the connections, and nobody gets a frame back through a closed one
        if (driver) {
            driver->terminate();
            driver->release();
            driver=nullptr;
        }
    }
    OSCompareAndSwap(1,0,reinterpret_cast<volatile UInt32 *>(&busy));
    if (!e) IOLog("pong-vt: %s\n",on ? "on" : "off");
    return e;
}
