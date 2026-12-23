// SPDX-License-Identifier: BSD-2-Clause-Patent
// The service that PongMicrophone.driver opens, included by Battery.cpp like the speaker's. One client at a time, only Core Audio's own
// processes, and they can only read the ring. Whether a program may record is decided above, by coreaudiod and the user's answer.
#include "PongMic.h"

namespace MicPoint {
static IOLock *micLock;
static IOBufferMemoryDescriptor *memory;
static PongMicPCM *ring;
static OSObject *holder;
constexpr size_t bytes=(sizeof(PongMicPCM)+16383)&~size_t(16383);
static void wipe(){ // no sound stays behind
    IOSleep(3);
    MIC_SET(ring->seed,0u);
    bzero(ring->mono,sizeof ring->mono);
}
static IOReturn power(void *,void *,UInt32 message,IOService *,void *,vm_size_t){
    switch(message){
    case kIOMessageSystemWillSleep:case kIOMessageSystemWillPowerOff:case kIOMessageSystemWillRestart:pong_mic_awake(false);break;
    case kIOMessageSystemHasPoweredOn:case kIOMessageSystemWillNotSleep:pong_mic_awake(true);break;
    }
    return kIOReturnSuccess;
}
}

class PongMicrophone : public IOService {
    OSDeclareDefaultStructors(PongMicrophone)
};
OSDefineMetaClassAndStructors(PongMicrophone,IOService)

class PongMicrophoneClient : public IOUserClient {
    OSDeclareDefaultStructors(PongMicrophoneClient)
    task_t task=nullptr;
    bool allowed(){return task==current_task() && pong_mic_authorized();}
    // Also when the program dies or Core Audio restarts: IOKit closes its connection.
    void drop(){
        using namespace MicPoint;
        IOLockLock(micLock);
        if(holder==this){
            pong_mic_stop();
            wipe();
            holder=nullptr;
        }
        IOLockUnlock(micLock);
    }
public:
    bool initWithTask(task_t t,void *s,UInt32 type,OSDictionary *p) override {
        task=t;
        return !type && allowed() && IOUserClient::initWithTask(t,s,type,p);
    }
    bool start(IOService *p) override {
        using namespace MicPoint;
        if(!OSDynamicCast(PongMicrophone,p)||!IOUserClient::start(p))return false;
        IOLockLock(micLock);
        const bool grant=!holder; // also while it is off: `online` tells the driver
        if(grant)holder=this;
        IOLockUnlock(micLock);
        return grant;
    }
    IOReturn clientClose() override {
        drop();
        terminate();
        return kIOReturnSuccess;
    }
    void free() override {
        drop();
        IOUserClient::free();
    }
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **out) override {
        using namespace MicPoint;
        if(!allowed()||type||!out||!options)return kIOReturnNotPermitted;
        IOLockLock(micLock);
        const bool grant=holder==this;
        if(grant){memory->retain();*out=memory;*options=kIOMapReadOnly;}
        IOLockUnlock(micLock);
        return grant?kIOReturnSuccess:kIOReturnNotOpen;
    }
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *a,IOExternalMethodDispatch *,OSObject *,void *) override {
        using namespace MicPoint;
        if(!allowed())return kIOReturnNotPermitted;
        if(!a||a->scalarInputCount||a->structureInputSize||a->structureInputDescriptor||a->structureOutputSize||a->structureOutputDescriptor||
           a->asyncWakePort||a->scalarOutputCount!=(selector==PongMicStart?2u:0u)||(selector!=PongMicStart && selector!=PongMicStop))
            return kIOReturnBadArgument;
        IOLockLock(micLock);
        const bool grant=holder==this && MIC_GET(ring->online);
        if(grant && selector==PongMicStart){
            const uint64_t now=mach_absolute_time();
            uint64_t ns=0;
            unsigned seed=0;
            absolutetime_to_nanoseconds(now,&ns);
            pong_mic_start(ns,&seed);
            a->scalarOutput[0]=now;
            a->scalarOutput[1]=seed;
        }else if(holder==this && selector==PongMicStop)pong_mic_stop();
        IOLockUnlock(micLock);
        return grant||selector==PongMicStop?kIOReturnSuccess:kIOReturnNotReady;
    }
};
OSDefineMetaClassAndStructors(PongMicrophoneClient,IOUserClient)

// From kern.pong_mic=7, one caller at a time. The service stays until the reboot, `online` in the ring says whether it works.
extern "C" bool pong_mic_publish(PongMicPCM **out){
    using namespace MicPoint;
    if(*out)return true;
    if(!source)return false; // the classes are registered with the battery's
    if(!micLock)micLock=IOLockAlloc();
    if(!memory)memory=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared),bytes,16384);
    if(!micLock||!memory)return false;
    ring=static_cast<PongMicPCM *>(memory->getBytesNoCopy());
    if(!ring)return false;
    bzero(ring,bytes);
    ring->magic=PongMicMagic;ring->capacity=PongMicFrames;
    static IONotifier *notifier;
    if(!notifier)notifier=registerPrioritySleepWakeInterest(power,IOService::getPlatform());
    if(!notifier)return false;
    auto p=IOService::getPlatform();
    auto s=OSTypeAlloc(PongMicrophone);
    if(!s)return false;
    if(!p||!s->init()||!s->attach(p)){s->release();return false;}
    if(!s->start(p)||!s->setProperty("IOUserClientClass","PongMicrophoneClient")){s->detach(p);s->release();return false;}
    s->setName(PONG_MIC_SERVICE);
    MIC_SET(ring->online,1u);
    s->registerService();
    s->release();
    *out=ring;
    IOLog("pong-mic: PongMicrophone ready\n");
    return true;
}
