// SPDX-License-Identifier: BSD-2-Clause-Patent
// The two files that the other host tests leave out: PongIrisControl.c (sysctls, upload, who has the decoder) and
// PongVideoToolbox.cpp (I/O Kit, IOSurface, the thread), over the driver's real code, model.c's phone and kernel.h's kernel. Reads and
// writes every sysctl in every state: before kern.pong_vt was ever 1, while it is, with programs decoding, while it goes off,
// after that with programs that are still there, and so on. usage: door FIRMWARE [broken]
#include "kernel.h"
#include "vtprogram.h"
#include <unistd.h>
extern "C" {
void door_time(unsigned ms);
void pong_vt_classes(void) __asm__("__GLOBAL__sub_I_PongVideoToolbox.cpp");
int proc_selfpid(void);
ipc_space_t get_task_ipcspace(task_t t);
struct cdevsw;
}
// kern.pong_iris_status looks at the phase (a pointer to a constant string) and a counter of a running operation without the lock, on purpose.
extern "C" const char *__tsan_default_suppressions(void);
extern "C" const char *__tsan_default_suppressions(void) {return "race:^iris_text$";}
static void nap(void) {usleep(100);}                             // a millisecond of the model takes a tenth of one

// ---- The kernel ----
static pthread_mutex_t table=PTHREAD_MUTEX_INITIALIZER,events=PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t rang=PTHREAD_COND_INITIALIZER;
static std::map<const void *,uint64_t> wakes; static std::map<void *,size_t> memory; static std::map<task_t,int> tasks;
static long alloc_at; static bool no_thread,apples_own,no_load,bad_load,loading,classes;
static task_t task_number(int n) {return reinterpret_cast<task_t>(uintptr_t(n)*16);}
static int number_of(task_t t) {return int(uintptr_t(t)/16);}
static thread_local task_t task=task_number(1); static thread_local bool is_root=true;
const task_t kernel_task=task_number(1);
extern "C" {
void door_panic(const char *why,...)
{
    va_list a;
    va_start(a,why);
    printf("FAILED PANIC: ");vprintf(why,a);printf("\ndoor: %u checks, %u failures\n",checks.load(),failures.load()+1);
    fflush(stdout);
    _exit(1);
}
static void sound(const lck_mtx_t *l) {if (!l || l->magic!=DOOR_LOCK) door_panic("a lock that does not exist (%p)",static_cast<const void *>(l));}
static bool mine(const lck_mtx_t *l) {sound(l);return __atomic_load_n(&l->owner,__ATOMIC_RELAXED)==pthread_self();}
static void own(lck_mtx_t *l,pthread_t t) {__atomic_store_n(&l->owner,t,__ATOMIC_RELAXED);}
void lck_mtx_lock(lck_mtx_t *l) {if (mine(l)) door_panic("a lock taken twice");pthread_mutex_lock(&l->m);own(l,pthread_self());}
bool lck_mtx_try_lock(lck_mtx_t *l) {if (mine(l) || pthread_mutex_trylock(&l->m)) return false;own(l,pthread_self());return true;}
void lck_mtx_unlock(lck_mtx_t *l) {if (!mine(l)) door_panic("a lock let go by somebody else");own(l,nullptr);pthread_mutex_unlock(&l->m);}
static uint64_t real(void) {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
wait_result_t lck_mtx_sleep_deadline(lck_mtx_t *l,int,const void *event,int,uint64_t deadline)
{
    pthread_mutex_lock(&events);
    const uint64_t was=wakes[event],from=real();
    lck_mtx_unlock(l);
    int late=0;
    while (wakes[event]==was && !late) {
        const uint64_t now=real(),left=deadline>now ? deadline-now : 0;
        const struct timespec t={time_t(left/1000000000),long(left%1000000000)};
        late=pthread_cond_timedwait_relative_np(&rang,&events,&t);
    }
    pthread_mutex_unlock(&events);
    if (deadline!=~0ull) door_time(unsigned((real()-from)/100000)+1);
    lck_mtx_lock(l);
    return late;
}
wait_result_t lck_mtx_sleep(lck_mtx_t *l,int action,const void *event,int how)
{
    pthread_mutex_lock(&events);
    const uint64_t was=wakes[event];
    lck_mtx_unlock(l);
    while (wakes[event]==was) pthread_cond_wait(&rang,&events);
    pthread_mutex_unlock(&events);
    lck_mtx_lock(l);
    return action+how;
}
void thread_wakeup(const void *event) {pthread_mutex_lock(&events);wakes[event]++;pthread_cond_broadcast(&rang);pthread_mutex_unlock(&events);}
void clock_interval_to_deadline(uint32_t interval,uint32_t scale,uint64_t *deadline) {*deadline=real()+uint64_t(interval)*scale/10;}
struct Start {void (*run)(void *,wait_result_t); void *argument;};
static void *run_thread(void *s) {const Start x=*static_cast<Start *>(s);delete static_cast<Start *>(s);x.run(x.argument,0);return nullptr;}
kern_return_t kernel_thread_start(void (*run)(void *,wait_result_t),void *argument,thread_t *made)
{
    pthread_t t;
    if (no_thread) return KERN_RESOURCE_SHORTAGE;
    pthread_create(&t,nullptr,run_thread,new Start{run,argument});
    pthread_detach(t);
    *made=reinterpret_cast<thread_t>(uintptr_t(7));
    return KERN_SUCCESS;
}
void *door_alloc(size_t n,bool zero)
{
    pthread_mutex_lock(&table);
    const bool none=alloc_at && !--alloc_at;
    void *p=none || !n ? nullptr : malloc(n);
    if (p) {memset(p,zero ? 0 : 0xcd,n);memory[p]=n;}
    pthread_mutex_unlock(&table);
    return p;
}
void door_free(void *p,size_t n)
{
    if (!p) return;
    pthread_mutex_lock(&table);
    const auto i=memory.find(p);
    if (i==memory.end() || i->second!=n) door_panic("memory given back with %zu bytes, was %zd",n,i==memory.end() ? -1 : ssize_t(i->second));
    memory.erase(i);
    pthread_mutex_unlock(&table);
    memset(p,0xdd,n);
    free(p);
}
void *kauth_cred_get(void) {return is_root ? &is_root : nullptr;}
int kauth_cred_issuser(void *who) {return who!=nullptr;}
int proc_selfpid(void) {return number_of(task);}
task_t current_task(void) {return task;}
ipc_space_t get_task_ipcspace(task_t t) {return ipc_space_t(number_of(t));}
kern_return_t mach_port_deallocate(ipc_space_t,mach_port_name_t) {return KERN_SUCCESS;}
void task_reference(task_t t) {pthread_mutex_lock(&table);tasks[t]++;pthread_mutex_unlock(&table);}
void task_deallocate(task_t t) {pthread_mutex_lock(&table);if (--tasks[t]<0) door_panic("a task let go too often");pthread_mutex_unlock(&table);}
void IOLog(const char *,...) {}
kmod_info_t g_kernel_kmod_info={"kernel"};
}
extern kmod_info_t g_kernel_kmod_info;
IOLock *IOLockAlloc(void) {auto l=static_cast<IOLock *>(door_alloc(sizeof(IOLock),true));if (l) {l->magic=DOOR_LOCK;pthread_mutex_init(&l->m,nullptr);}return l;}
void IOLockFree(IOLock *l) {sound(l);if (l->owner) door_panic("a lock given up while it is held");door_free(l,sizeof *l);}

// ---- Classes and services ----
static std::vector<DoorClass> &known(void) {static std::vector<DoorClass> v;return v;}
void door_class(DoorClass c) {known().push_back(c);}
OSObject::OSObject() {}
OSObject::~OSObject() {if (count>0) door_panic("an object deleted while it is used");}
void door_made(const char *name) {if (!classes) door_panic("%s is made before its class is registered",name);}
void pong_vt_classes(void) {if (classes || !loading) door_panic("the classes are registered %s",classes ? "twice" : "outside of a load");classes=true;}
void *OSMetaClass::preModLoad(const char *) {if (no_load) return nullptr;loading=true;return &loading;}
kern_return_t OSMetaClass::postModLoad(void *) {loading=false;return bad_load ? KERN_FAILURE : KERN_SUCCESS;}
const OSMetaClass *OSMetaClass::copyMetaClassWithName(const OSSymbol *name)
{
    static const OSMetaClass theirs;
    for (const DoorClass &c : known()) if (name->text==c.name && (classes || apples_own)) return &theirs;
    return nullptr;
}
static pthread_mutex_t tree=PTHREAD_MUTEX_INITIALIZER;
static std::vector<IOService *> services;
IOService *IOService::getResourceService(void) {static IOService *root=new IOService;return root;}
bool IOService::attach(IOService *to) {retain();pthread_mutex_lock(&tree);provider=to;to->clients.push_back(this);pthread_mutex_unlock(&tree);return true;}
void IOService::detach(IOService *from)
{
    pthread_mutex_lock(&tree);
    auto &all=from->clients;
    bool was=false;
    for (size_t i=0;i<all.size() && !was;i++) if (all[i]==this) {all.erase(all.begin()+long(i));was=true;}
    pthread_mutex_unlock(&tree);
    if (was) release();
}
void IOService::registerService(IOOptionBits) {pthread_mutex_lock(&tree);registered=true;services.push_back(this);pthread_mutex_unlock(&tree);}
bool IOService::terminate(IOOptionBits)
{
    std::vector<IOService *> all;
    pthread_mutex_lock(&tree);
    const bool first=!inactive;
    inactive=true;
    for (size_t i=0;i<services.size();i++) if (services[i]==this) services.erase(services.begin()+long(i--));
    if (first) for (IOService *c : clients) {c->retain();all.push_back(c);}
    IOService *p=provider;
    pthread_mutex_unlock(&tree);
    if (!first) return true;
    for (IOService *c : all) {c->terminate();c->release();}
    if (p) {stop(p);detach(p);}
    return true;
}
OSIterator *IOService::getClientIterator(void)
{
    auto i=new OSIterator;
    if (!i) return nullptr;
    pthread_mutex_lock(&tree);
    for (IOService *c : clients) {c->retain();i->all.push_back(c);}
    pthread_mutex_unlock(&tree);
    return i;
}
IOReturn IOService::newUserClient(task_t,void *,UInt32,OSDictionary *,IOUserClient **) {return kIOReturnUnsupported;}
OSDictionary *IOService::serviceMatching(const char *name) {auto d=new OSDictionary;if (d) d->wanted=name;return d;}
void IOUserClient::releaseNotificationPort(mach_port_t) {}
IOMemoryMap *IOMemoryDescriptor::createMappingInTask(task_t,uint64_t,IOOptionBits) {return new IOMemoryMap(at,n);}
IOReturn IOMemoryDescriptor::prepare(void) {if (wired) door_panic("wired twice");wired=true;return kIOReturnSuccess;}
IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithOptions(task_t,IOOptionBits,vm_size_t size,uint64_t)
{
    auto at=static_cast<uint8_t *>(door_alloc(size,false));
    if (!at) return nullptr;
    auto b=new IOBufferMemoryDescriptor;
    if (!b) {door_free(at,size);return nullptr;}
    b->at=at;b->n=size;
    return b;
}
IOBufferMemoryDescriptor::~IOBufferMemoryDescriptor() {door_free(at,n);}
IOSharedDataQueue *IOSharedDataQueue::withCapacity(UInt32 n) {auto q=new IOSharedDataQueue;if (q) q->capacity=n;return q;}
IOMemoryDescriptor *IOSharedDataQueue::getMemoryDescriptor(void) {auto m=new IOMemoryDescriptor;if (m) m->at=reinterpret_cast<uint8_t *>(this);return m;}     // the program reads the object itself
bool IOSharedDataQueue::enqueue(void *from,UInt32 n)
{
    pthread_mutex_lock(&m);
    const bool room=used+n+4<=capacity;
    if (room) {auto p=static_cast<uint8_t *>(from);rows.emplace_back(p,p+n);used+=n+4;}
    pthread_mutex_unlock(&m);
    return room;
}

// ---- Programs, and IOSurface ----
struct Way {task_t t; IOUserClient *client; IOSharedDataQueue *queue; uint8_t *to; uint64_t room; IOUserClient *surfaces; unsigned refused;};
static std::map<task_t,Program *> running;                       // under `tree`
static IOReturn call(Program &p,uint32_t selector,std::vector<uint64_t> in,uint64_t *out,uint32_t outs)
{
    IOExternalMethodArguments a={};
    a.version=kIOExternalMethodArgumentsCurrentVersion;a.selector=selector;
    a.scalarInput=in.data();a.scalarInputCount=uint32_t(in.size());
    a.scalarOutput=out;a.scalarOutputCount=outs;
    const task_t was=task;
    task=p.way->t;
    const IOReturn r=p.way->client->externalMethod(selector,&a,nullptr,nullptr,nullptr);
    task=was;
    return r;
}
class SurfaceClient : public IOUserClient {
public:
    task_t owner=nullptr; std::set<uint32_t> ids;
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) override
    {
        uint32_t id=a->scalarInputCount ? uint32_t(a->scalarInput[0]) : 0;
        if (selector==0x23) {a->scalarOutput[0]=id+1000;return kIOReturnSuccess;}
        if (selector==1) return ids.erase(id) ? kIOReturnSuccess : kIOReturnBadArgument;
        if (selector==0x22) id-=1000;
        else if (selector!=4) return kIOReturnUnsupported;
        else if (id%2) return kIOReturnNotPermitted;             // of another program: only through a port
        IOReturn r=kIOReturnNotFound;
        pthread_mutex_lock(&tree);
        const auto p=running.find(owner);
        if (p!=running.end()) {
            pthread_mutex_lock(&p->second->m);
            const auto i=p->second->surfaces.find(id);
            if (i!=p->second->surfaces.end() && !ids.count(id) && a->structureOutputSize==0xc68) {
                auto to=static_cast<uint8_t *>(a->structureOutput);
                const vt_surface &s=i->second.s;
                const uint32_t two=2;
                memcpy(to,&s.base,8);memcpy(to+0x18,&s.id,4);memcpy(to+0x20,&s.size,8);memcpy(to+0x48,&s.format,4);memcpy(to+0x58,&two,4);
                for (unsigned k=0;k<2;k++) {uint8_t *q=to+0x88+k*0x98;memcpy(q,&s.plane[k].width,16);memcpy(q+0x18,&s.plane[k].offset,16);}
                ids.insert(id);
                r=kIOReturnSuccess;
            }
            pthread_mutex_unlock(&p->second->m);
        }
        pthread_mutex_unlock(&tree);
        return r;
    }
    IOReturn clientClose(void) override {terminate();return kIOReturnSuccess;}
};
class SurfaceRoot : public IOService {
public:
    IOReturn newUserClient(task_t owner,void *,UInt32,OSDictionary *,IOUserClient **made) override
    {
        auto c=new SurfaceClient;
        if (!c) return kIOReturnNoMemory;
        c->owner=owner;
        c->creator=new OSString(("pid "+std::to_string(number_of(owner))+", door").c_str());
        c->attach(this);
        *made=c;
        return kIOReturnSuccess;
    }
};
static SurfaceRoot *surface_root(void) {static auto r=new SurfaceRoot;return r;}
IOService *IOService::waitForMatchingService(OSDictionary *match,uint64_t) {if (match->wanted!="IOSurfaceRoot") return nullptr;surface_root()->retain();return surface_root();}
IOMemoryDescriptor *IOMemoryDescriptor::withAddressRange(uint64_t base,uint64_t size,IOOptionBits,task_t t)
{
    IOMemoryDescriptor *d=nullptr;
    pthread_mutex_lock(&tree);
    const auto p=running.find(t);
    if (p==running.end()) door_panic("the memory of a program that is gone is used");
    pthread_mutex_lock(&p->second->m);
    for (auto &s : p->second->surfaces) if (s.second.s.base==base && size<=s.second.memory.size()) {if ((d=new IOMemoryDescriptor)) {d->at=s.second.memory.data();d->n=size;}break;}
    pthread_mutex_unlock(&p->second->m);
    pthread_mutex_unlock(&tree);
    return d;
}
void Program::open(void)                                         // `way` stays empty if there is no such service, or if it refuses
{
    static int next=100;
    IOService *s=nullptr;
    pthread_mutex_lock(&tree);
    for (IOService *x : services) if (x->properties.count("IOUserClientClass")) {s=x;s->retain();}
    pthread_mutex_unlock(&tree);
    if (!s) return;
    IOUserClient *k=nullptr;
    bool there=false;
    for (const DoorClass &q : known()) if (s->properties["IOUserClientClass"]==q.name) {there=true;k=dynamic_cast<IOUserClient *>(q.make());}
    if (!there) door_panic("no class %s",s->properties["IOUserClientClass"].c_str());
    if (!k) {s->release();return;}
    auto w=new Way{task_number(next++),k,nullptr,nullptr,0,nullptr,0};
    pthread_mutex_lock(&tree);
    running[w->t]=this;
    pthread_mutex_unlock(&tree);
    way=w;
    task=w->t;
    bool good=k->initWithTask(w->t,nullptr,0,nullptr) && k->attach(s);
    if (good && !k->start(s)) {k->detach(s);good=false;}
    if (good) {
        uint64_t a[3]={};
        surface_root()->newUserClient(w->t,nullptr,0,nullptr,&w->surfaces);
        good=!k->registerNotificationPort(5,0,0) && !call(*this,0,{0},a,3);
        w->room=a[0];w->to=reinterpret_cast<uint8_t *>(a[1]);w->queue=reinterpret_cast<IOSharedDataQueue *>(a[2]);
        if (!good) close();
    } else {
        pthread_mutex_lock(&tree);
        running.erase(w->t);
        pthread_mutex_unlock(&tree);
        k->release();
        delete w;
        way=nullptr;
    }
    task=kernel_task;
    s->release();
}
void Program::close(void)
{
    const task_t was=task;
    task=way->t;
    way->client->clientClose();
    if (way->surfaces) {way->surfaces->clientClose();way->surfaces->release();}
    pthread_mutex_lock(&tree);
    running.erase(way->t);                                       // from here on nobody may look at its memory
    pthread_mutex_unlock(&tree);
    way->client->release();
    task=was;
    delete way;
    way=nullptr;
    gone=true;
}
static bool post(Program &p,const std::vector<uint8_t> &b,const uint32_t *ids,unsigned n)
{
    if (!p.way) return false;
    uint64_t a[3]={};
    if (b.size()>p.way->room) {
        if (call(p,0,{b.size()},a,3)) return false;
        p.way->room=a[0];p.way->to=reinterpret_cast<uint8_t *>(a[1]);
    }
    memcpy(p.way->to,b.data(),b.size());
    std::vector<uint64_t> in={b.size()};
    for (unsigned i=0;i<n;i++) in.push_back(ids[i]);
    if (!call(p,3,in,a,1)) return true;
    p.way->refused++;
    return false;
}
static std::vector<Program *> programs;
static Program &program(void) {programs.push_back(new Program);programs.back()->open();return *programs.back();}
static void turn(void)
{
    for (Program *p : programs) if (p->way) {
        IOSharedDataQueue *q=p->way->queue;
        pthread_mutex_lock(&q->m);
        for (auto &r : q->rows) p->in.push_back(std::move(r));
        q->rows.clear();q->used=0;
        pthread_mutex_unlock(&q->m);
        p->handle();
    }
    nap();
}
template <class T> static bool until(T done) {for (unsigned i=0;i<40000;i++) {if (done()) return true;turn();}return done();}

// ---- sysctl ----
static std::vector<sysctl_oid *> &all(void) {static std::vector<sysctl_oid *> v;return v;}
extern "C" {
void door_sysctl_add(struct sysctl_oid *o) {all().push_back(o);}
int door_sysctl_out(struct sysctl_req *req,const void *from,size_t n)
{
    int error=0;
    if (req->oldptr) {
        const size_t left=req->room-req->used,some=n<left ? n : left;
        memcpy(req->oldptr+req->used,from,some);
        if (some<n) error=ENOMEM;
    }
    req->used+=n;
    return error;
}
int sysctl_handle_int(struct sysctl_oid *,void *value,int,struct sysctl_req *req)
{
    const int error=door_sysctl_out(req,value,4);
    if (error || !req->newptr) return error;
    if (req->newlen!=4) return EINVAL;
    memcpy(value,req->newptr,4);
    return 0;
}
int uiomove(char *to,int n,struct uio *u) {memcpy(to,u->from,size_t(n));u->from+=n;u->left-=n;return 0;}
struct node {int (*open)(dev_t,int,int,struct proc *),(*close)(dev_t,int,int,struct proc *),(*write)(dev_t,struct uio *,int);};      // how cdevsw begins
static const node *device;
int cdevsw_add(int,const struct cdevsw *sw) {device=reinterpret_cast<const node *>(sw);return 9;}
int cdevsw_remove(int,const struct cdevsw *) {device=nullptr;return 9;}
void *devfs_make_node(dev_t,int,int,int,int,const char *) {return &device;}
}
struct Answer {int error; std::string out;};
static Answer ask(sysctl_oid *o,const int *write,size_t room=65536)      // as userland_sysctl does it
{
    if (write && !(o->kind&int(CTLFLAG_WR))) return {EPERM,""};
    std::string out(room,'?');
    sysctl_req q={write,4,room ? &out[0] : nullptr,room,0};
    const int e=o->handler(o,nullptr,o->arg2,&q);
    CHECK(e!=EAGAIN && e>=0,"%s answers %d: the kernel calls it again, for ever",o->name,e);
    out.resize(q.used<room ? q.used : room);
    return {e,out};
}
static sysctl_oid *named(const char *name) {for (sysctl_oid *o : all()) if (!strcmp(o->name,name)) return o;door_panic("no sysctl %s",name);}
static int set(const char *name,int v) {return ask(named(name),&v).error;}
static std::string text(const char *name) {return ask(named(name),nullptr).out.c_str();}
#define SET(name,value,want) do {const int e_=set(name,value);CHECK(e_==(want),"%s: %s=%d gives %d, not %d; %s",state,name,int(value),e_,int(want),text("pong_iris_status").c_str());} while (0)
static const char *state="";                                     // for the messages
static void walk(const char *now)                                // everything that does not change the state
{
    state=now;
    CHECK(all().size()==9,"%zu sysctls",all().size());
    for (sysctl_oid *o : all()) {
        const bool number=(o->kind&15)==CTLTYPE_INT;
        const Answer a=ask(o,nullptr);
        CHECK(!a.error && (number ? a.out.size()==4 : a.out.size()>10 && !a.out.back() && a.out.size()==strlen(a.out.c_str())+1),"%s: %s gives %d, %zu bytes",now,o->name,a.error,a.out.size());
        CHECK(!ask(o,nullptr,0).error && ask(o,nullptr,3).error==ENOMEM,"%s: %s with little room",now,o->name);
        for (int v : {-2147483647-1,-1,13,99,1000000}) if (strcmp(o->name,"pong_iris_debug")) CHECK(ask(o,&v).error==(number ? EINVAL : EPERM),"%s: %s=%d was taken",now,o->name,v);
        is_root=false;
        const int one=1;
        CHECK(ask(o,nullptr).error==EPERM && ask(o,&one).error==EPERM,"%s: %s is for root only",now,o->name);
        is_root=true;
    }
    for (int v : {338,366,240}) SET("pong_iris_rate",v,0);
    for (int v : {31,0,11}) SET("pong_iris_debug",v,0);
}
static int upload(int kind,const std::vector<uint8_t> &data)
{
    int e=set("pong_iris_upload",kind);
    if (e) return e;
    if (device->open(0,FREAD|FWRITE,0,nullptr)!=EPERM) return -1;
    if ((e=device->open(0,FWRITE,0,nullptr))) return e;
    for (size_t at=0;!e && at<data.size();at+=100000) {
        uio u={data.data()+at,int64_t(data.size()-at<100000 ? data.size()-at : 100000)};
        e=device->write(0,&u,0);
    }
    const int end=set("pong_iris_upload",0);
    return e ? e : end;
}
static std::vector<uint8_t> file(const char *name)
{
    std::vector<uint8_t> v;
    if (FILE *f=fopen(name,"rb")) {int c;while ((c=getc(f))!=EOF) v.push_back(uint8_t(c));fclose(f);}
    return v;
}
static bool service(void) {Program p;p.open();const bool there=p.way;if (there) p.close();return there;}
struct Later {const char *name; int value; std::atomic<int> error;};
static void *later(void *l) {auto x=static_cast<Later *>(l);x->error=set(x->name,x->value);return nullptr;}
static int while_they_run(const char *name,int value)            // sysctl, while the programs go on
{
    Later l={name,value,{-1}};
    pthread_t t;
    pthread_create(&t,nullptr,later,&l);
    CHECK(until([&] {return l.error>=0;}),"%s=%d does not come back",name,value);
    pthread_join(t,nullptr);
    return l.error;
}
static std::atomic<bool> enough;
static void *hammer(void *) {while (!enough) {for (sysctl_oid *o : all()) ask(o,nullptr);set("pong_vt",1);set("pong_iris",1);nap();}return nullptr;}
static void frames(Program &p,unsigned n,unsigned first,unsigned count,bool async)
{
    Stream &s=stream(p,n);
    for (unsigned i=first;i<first+count;i++) {const unsigned before=s.replies;give_frame(p,n,i,i,async);CHECK(until([&] {return s.replies>before;}),"%s: no answer to a frame",state);}
}
static const Kind k={0,640,360,false};
static Stream &session(Program &p,unsigned n,const Kind &kind=k) {ask_start(p,n,kind);Stream &s=stream(p,n);until([&] {return s.start_error<=0;});return s;}

// The decoder's own start: the file of root's folder, which comes when the disk is mounted.
static struct {const std::vector<uint8_t> *file; std::atomic<int> after{-1},ended{0},slept{0}; bool paused,refused;} disk;     // after: naps until it is there
extern "C" {
void pong_vt_auto_probe(void);
int pong_owner_file(const char *directory,const char *name,void *bytes,uint32_t size);
int pong_owner_file(const char *directory,const char *name,void *bytes,uint32_t size)
{
    CHECK(!strcmp(directory,"/private/var/root/.pong-iris") && !strcmp(name,"vpu20_4v.mbn"),"another file: %s %s",directory,name);
    if (disk.after<0 || disk.slept<disk.after) return ENOENT;
    if (disk.file->size()!=size) return EINVAL;
    if (bytes) memcpy(bytes,disk.file->data(),size);
    return 0;
}
void IOSleep(unsigned ms) {disk.slept++;usleep(ms);}
void thread_deallocate(thread_t) {}
kern_return_t thread_terminate(thread_t) {disk.ended++;return KERN_SUCCESS;}
bool PE_parse_boot_argn(const char *name,void *to,int bytes)
{
    CHECK(!strcmp(name,"pong-vt") && bytes==4,"boot argument %s",name);
    if (disk.refused) memset(to,0,4);
    return disk.refused;
}
int vnode_lookup(const char *path,int,vnode_t *found,void *)
{
    CHECK(!strcmp(path,"/private/var/tmp/pong-video.pause"),"path %s",path);
    if (disk.paused) *found=reinterpret_cast<vnode_t>(&disk);
    return disk.paused ? 0 : ENOENT;
}
int vnode_put(vnode_t v) {CHECK(v==reinterpret_cast<vnode_t>(&disk),"a vnode of somebody else");return 0;}
}
static void own_start(const std::vector<uint8_t> *file,int after)
{
    disk.file=file;disk.after=after;disk.slept=disk.ended=0;
    pong_vt_auto_probe();
    for (int i=0;i<5000 && !disk.ended && !disk.refused;i++) usleep(1000);
    CHECK(disk.ended==!disk.refused,"the start did not end");
}
int main(int argc,char **argv)
{
    const bool broken=argc>2 && !strcmp(argv[2],"broken");
    setvbuf(stdout,nullptr,_IOLBF,0);
    if (argc<2 || !model_firmware(argv[1])) {printf("no firmware image\n");return 2;}
    model_quiet(true);
    model_reset();
    const std::vector<uint8_t> firmware=file(argv[1]);
    uint32_t bytes=0;
    uint8_t *c=model_clip(0,640,360,false,12,&bytes);
    const std::vector<uint8_t> clip(c,c+bytes);
    free(c);

    walk("before anything");
    CHECK(!text("pong_vt_status").compare(0,3,"off"),"status: %s",text("pong_vt_status").c_str());
    SET("pong_iris",11,ENOTSUP);
    CHECK(text("pong_iris_status").find("op=11 REFUSED: operation 1 (")==0,"%s",text("pong_iris_status").c_str());
    SET("pong_iris",1,0);SET("pong_iris",11,ENOTSUP);
    CHECK(text("pong_iris_status").find("operation 2 (")!=std::string::npos && text("pong_iris_status").find("before that: op=1 ")!=std::string::npos,"%s",text("pong_iris_status").c_str());
    SET("pong_iris_stop",1,0);SET("pong_iris_upload",0,0);SET("pong_iris_upload",3,0);
    SET("pong_vt",0,0);SET("pong_vt",1,ENOENT);
    // By itself: no file, another file, one that is not ours, the pause file, the boot argument.
    std::vector<uint8_t> other=firmware;
    other[other.size()/2]^=1;
    own_start(&firmware,-1);CHECK(disk.slept==480 && !vt_is_on(),"no disk: %d naps",disk.slept.load());
    own_start(&clip,0);own_start(&other,0);
    walk("by itself, nothing to use");
    CHECK(!vt_is_on(),"on with a wrong file");
    SET("pong_vt",1,ENOENT);
    disk.refused=true;own_start(&firmware,0);disk.refused=false;
    SET("pong_vt",1,ENOENT);
    disk.paused=true;own_start(&firmware,3);disk.paused=false;
    CHECK(!vt_is_on() && disk.slept==3,"on in spite of the pause file, %d naps",disk.slept.load());
    SET("pong_iris_upload",3,0);SET("pong_vt",1,ENOENT);
    CHECK(upload(1,clip)==EAUTH && upload(2,firmware)==EAUTH,"%s: the wrong way round",state);
    SET("pong_vt",1,ENOENT);
    CHECK(!upload(1,firmware) && !upload(2,clip),"upload");
    walk("with firmware");
    CHECK(!service(),"a service before kern.pong_vt=1");
    if (broken) {
        bad_load=true;
        SET("pong_vt",1,ENXIO);walk("classes refused");SET("pong_vt",1,ENXIO);SET("pong_vt",0,0);
        CHECK(!service(),"a service without classes");
        walk("still refused");
        printf("door, broken: %u checks, %u failures\n",checks.load(),failures.load());
        return failures!=0;
    }
    no_thread=true;SET("pong_vt",1,ENOMEM);walk("no thread");no_thread=false;
    apples_own=true;SET("pong_vt",1,EEXIST);walk("macOS has it");apples_own=false;
    no_load=true;SET("pong_vt",1,ENOMEM);walk("no load");no_load=false;
    CHECK(!service() && !vt_is_on(),"on after an error");

    for (unsigned round=0;round<3;round++) {
        SET("pong_vt",1,0);SET("pong_vt",1,0);walk("on");
        CHECK(service() && vt_is_on(),"no service");
        SET("pong_iris",1,0);                                    // nobody decodes: operations go on working
        Program &p=program();
        walk("a program");
        Stream &s=session(p,1);
        CHECK(s.started,"no session: %d; %s",s.start_error,text("pong_vt_status").c_str());
        walk("a session");
        SET("pong_iris",1,EBUSY);SET("pong_iris",9,EBUSY);SET("pong_iris_upload",1,EBUSY);SET("pong_iris_upload",3,EBUSY);SET("pong_vt",1,0);
        frames(p,1,0,10,round&1);
        CHECK(until([&] {return all_back(s);}) && s.right==10,"%u right",s.right);
        // Everything at once.
        enough=false;
        pthread_t t[2];
        for (auto &x : t) pthread_create(&x,nullptr,hammer,nullptr);
        Program &q=program();
        Stream &u=session(q,1,{2,848,480,false});
        CHECK(u.started,"second program: %d",u.start_error);
        for (unsigned i=0;i<30;i++) {give_frame(p,1,20+i,i%10,true);give_frame(q,1,i,i%12,true);turn();}
        CHECK(until([&] {return all_back(s) && all_back(u);}) && s.right==40 && u.right==30,"both: %u and %u right",s.right,u.right);
        enough=true;
        for (auto &x : t) pthread_join(x,nullptr);
        // One is killed, one ends its session in the middle, and it goes off in the middle.
        Program &r=program();
        CHECK(session(r,1).started,"third program");
        for (unsigned i=0;i<4;i++) give_frame(r,1,i,i,true);
        r.close();
        CHECK(session(q,2).started,"another session");
        for (unsigned i=0;i<5;i++) give_frame(q,2,i,i,true);
        plain(q,2,cc("dinv"));
        CHECK(until([&] {return stream(q,2).invalid;}) && all_back(stream(q,2)),"cut off");
        walk("two programs");
        for (unsigned i=0;i<5;i++) {give_frame(p,1,100+i,i,true);give_frame(q,1,100+i,i,true);}
        CHECK(!while_they_run("pong_vt",0),"off in the middle");
        walk("off, with programs");
        CHECK(!vt_is_on() && !service(),"a service after 0");
        CHECK(until([&] {return all_back(s) && all_back(u);}),"off: frames are missing");
        give_frame(p,1,200,0,true);give_frame(q,1,200,0,false);  // the connection is dead: VideoToolbox hands these back itself
        CHECK(s.untaken==1 && u.untaken==1,"taken after 0");
        if (round==1) SET("pong_vt",1,0);                        // on again, with the old connections still there
        p.close();
        walk("one is gone");
        q.close();
        walk("both are gone");
        if (round==1) CHECK(!while_they_run("pong_vt",0),"off");
        if (!round) for (int op=1;op<=11;op++) SET("pong_iris",op,0);    // the block is free, and in order
    }
    // Every piece of memory that is not there, one after the other.
    SET("pong_vt",1,0);
    int places=0;
    for (long at=1;;at++) {
        state="memory";
        pthread_mutex_lock(&table);
        alloc_at=at;
        pthread_mutex_unlock(&table);
        Program &p=program();
        if (p.way) {
            ask_start(p,1,k);
            Stream &s=stream(p,1);
            until([&] {return s.start_error<=0 || p.way->refused;});
            for (unsigned i=0;i<6 && s.started;i++) give_frame(p,1,i,i,true);
            CHECK(until([&] {return all_back(s);}) && !s.wrong,"memory %ld: %zu given, %zu came back",at,s.want.size(),s.given.size());
            p.close();
        }
        pthread_mutex_lock(&table);
        const bool through=alloc_at>0;
        alloc_at=0;
        pthread_mutex_unlock(&table);
        if (through) break;
        places++;
    }
    CHECK(!while_they_run("pong_vt",0),"off at the end");
    SET("pong_iris_upload",3,0);SET("pong_vt",1,ENOENT);
    own_start(&firmware,2);                                      // by itself, and a program that comes next decodes
    CHECK(vt_is_on() && service() && disk.slept==2,"not on by itself, %d naps",disk.slept.load());
    own_start(&firmware,0);                                      // once more changes nothing
    {
        Program &p=program();
        Stream &s=session(p,1);
        CHECK(s.started,"no session after its own start: %d",s.start_error);
        frames(p,1,0,5,true);
        CHECK(until([&] {return all_back(s);}) && s.right==5,"%u right after its own start",s.right);
        p.close();
    }
    CHECK(!while_they_run("pong_vt",0),"off after its own start");
    SET("pong_iris_upload",3,0);
    walk("at the end");
    const char *left="";
    CHECK(model_is_off(&left) && !seen.violations,"the phone: %s, %u violations",left,seen.violations);
    for (const auto &t : tasks) CHECK(!t.second,"task %d is still held",number_of(t.first));
    CHECK(services.empty() && IOService::getResourceService()->clients.empty() && surface_root()->clients.empty(),"services are left");
    size_t more=0;
    for (const auto &m : memory) more+=m.first!=IOService::getResourceService() && m.first!=surface_root();
    CHECK(!more,"%zu pieces of memory are left",more);
    CHECK(places>20,"%d places",places);
    printf("door: %u checks, %u failures\n",checks.load(),failures.load());
    return failures!=0;
}
