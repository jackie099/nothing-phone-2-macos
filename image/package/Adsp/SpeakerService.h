// SPDX-License-Identifier: BSD-2-Clause-Patent
// Registered by the same late initializer as PongBattery.
#include "Endpoint.h"
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/task.h>
extern "C" bool pong_audio_authorized(void);
extern "C" unsigned pong_audio_value(void);
#include "PongIpcc.h"

namespace Endpoint {
unsigned awake=1,available,clients,opens,starts,stops,maps,epoch,playing,stopAt,origin;
static IOLock *endpointLock;
static IOBufferMemoryDescriptor *current;
static IONotifier *notifier;
static PongPCM *data(IOBufferMemoryDescriptor *b){
    return static_cast<PongPCM *>(b->getBytesNoCopy());
}
static void count(unsigned &n){__atomic_fetch_add(&n,1u,__ATOMIC_RELAXED);}
IOBufferMemoryDescriptor *acquire(unsigned &generation){
    if(!PCM_GET(clients))return nullptr;
    IOLockLock(endpointLock);
    auto b=current;
    if(b)b->retain();
    generation=PCM_GET(epoch);
    IOLockUnlock(endpointLock);
    return b;
}
void offline(){
    PCM_SET(available,0);
    if(!endpointLock)return;
    IOLockLock(endpointLock);
    if(current)PCM_SET(data(current)->online,0);
    IOLockUnlock(endpointLock);
}
static IOReturn power(void *,void *,UInt32 msg,IOService *,void *arg,vm_size_t){
    if(msg==kIOMessageSystemWillSleep || msg==kIOMessageSystemWillPowerOff ||
       msg==kIOMessageSystemWillRestart){
        PCM_SET(awake,0);
        pong_ipcc_ring(PongIpccAdsp);
        IOLockLock(endpointLock);
        if(current)PCM_SET(data(current)->sleeping,1);
        IOLockUnlock(endpointLock);
        // Worker owns the hardware. Wait only for mute/reset, never for GLINK teardown.
        for(unsigned i=0;i<120 && pong_audio_value()>=1 && pong_audio_value()<=3;++i)IOSleep(5);
    }else if(msg==kIOMessageSystemHasPoweredOn || msg==kIOMessageSystemWillNotSleep){
        IOLockLock(endpointLock);
        PCM_SET(origin,current?PCM_GET(data(current)->put):0);PCM_SET(stopAt,PCM_GET(origin));count(epoch);
        PCM_SET(awake,1);
        if(current)PCM_SET(data(current)->sleeping,0);
        IOLockUnlock(endpointLock);
        return kIOReturnSuccess;
    }else if(msg!=kIOMessageCanSystemSleep)return kIOReturnSuccess;
    // Synchronous reply. IOServicePM initializes notify.returnValue to zero.
    return kIOReturnSuccess;
}
}

class PongSpeaker : public IOService {
    OSDeclareDefaultStructors(PongSpeaker)
};
OSDefineMetaClassAndStructors(PongSpeaker,IOService)

class PongSpeakerClient : public IOUserClient {
    OSDeclareDefaultStructors(PongSpeakerClient)
    task_t owner=nullptr;
    IOBufferMemoryDescriptor *buffer=nullptr;
    bool allowed(){return owner==current_task() && pong_audio_authorized();}
    void drop(){
        using namespace Endpoint;
        if(!buffer)return;
        IOLockLock(endpointLock);
        if(current==buffer){
            PCM_SET(data(buffer)->online,0);
            current=nullptr;
            PCM_SET(playing,0);
            PCM_SET(clients,0);
            PCM_SET(origin,0);count(epoch);
        }
        IOLockUnlock(endpointLock);
    }
public:
    bool initWithTask(task_t task,void *s,UInt32 type,OSDictionary *p) override {
        owner=task;
        return !type && allowed() && IOUserClient::initWithTask(task,s,type,p);
    }
    bool start(IOService *p) override {
        using namespace Endpoint;
        if(!OSDynamicCast(PongSpeaker,p)||!IOUserClient::start(p))return false;
        const size_t bytes=(sizeof(PongPCM)+16383)&~size_t(16383);
        buffer=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
            IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared),bytes,16384);
        if(!buffer||!data(buffer))return false;
        auto r=data(buffer);
        memset(r,0,bytes);
        r->magic=PongMagic;r->capacity=PongFrames;
        IOLockLock(endpointLock);
        bool grant=!current && PCM_GET(available);
        if(grant){
            r->online=1;r->sleeping=!PCM_GET(awake);
            current=buffer;
            PCM_SET(origin,0);PCM_SET(stopAt,0);count(epoch);count(opens);
            PCM_SET(clients,1);
        }
        IOLockUnlock(endpointLock);
        return grant;
    }
    IOReturn clientClose() override {
        drop();
        terminate();
        return kIOReturnSuccess;
    }
    void free() override {
        drop();
        OSSafeReleaseNULL(buffer);
        IOUserClient::free();
    }
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
        using namespace Endpoint;
        if(!allowed()||type||!memory||!options||!buffer)return kIOReturnNotPermitted;
        IOLockLock(endpointLock);
        bool grant=current==buffer;
        if(grant){buffer->retain();*memory=buffer;*options=0;count(maps);}
        IOLockUnlock(endpointLock);
        return grant?kIOReturnSuccess:kIOReturnNotOpen;
    }
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *a,
            IOExternalMethodDispatch *,OSObject *,void *) override {
        using namespace Endpoint;
        if(!allowed()||!buffer)return kIOReturnNotPermitted;
        if(!a||a->scalarInputCount||a->structureInputSize||a->structureInputDescriptor||
           a->scalarOutputCount||a->structureOutputSize||a->structureOutputDescriptor||
           a->asyncWakePort||(selector!=PongStart && selector!=PongStop))return kIOReturnBadArgument;
        IOLockLock(endpointLock);
        bool grant=current==buffer;
        if(grant && selector==PongStart){
            grant=PCM_GET(awake)&&PCM_GET(available);
            if(grant){PCM_SET(playing,1);count(starts);}
        }else if(grant){PCM_SET(stopAt,PCM_GET(data(buffer)->put));PCM_SET(playing,0);count(stops);}
        IOLockUnlock(endpointLock);
        if(grant)pong_ipcc_ring(PongIpccAdsp); // the worker sleeps while nothing plays
        return grant?kIOReturnSuccess:kIOReturnNotReady;
    }
};
OSDefineMetaClassAndStructors(PongSpeakerClient,IOUserClient)

bool Endpoint::publish(){
    endpointLock=IOLockAlloc();
    if(!endpointLock)return false;
    notifier=registerPrioritySleepWakeInterest(power,IOService::getPlatform());
    if(!notifier)return false;
    auto p=IOService::getPlatform();
    auto b=OSTypeAlloc(PongSpeaker);
    if(!b)return false;
    if(!p||!b->init()||!b->attach(p)){b->release();return false;}
    if(!b->start(p)||!b->setProperty("IOUserClientClass","PongSpeakerClient")){
        b->detach(p);b->release();return false;
    }
    b->setName(PONG_SERVICE);
    PCM_SET(available,1);
    b->registerService();
    b->release();
    IOLog("pong-audio: PongSpeaker ready\n");
    return true;
}
