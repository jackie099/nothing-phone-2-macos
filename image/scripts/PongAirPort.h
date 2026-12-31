// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS type-0 user client and ioctl ABI adapted from UniXNU-sheng
// 358df514 package/ShengEthernet.cpp. Infrastructure only. See LICENSE.sheng.
#pragma once
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <sys/systm.h>
#include "PongAirFrame.h"
static_assert(sizeof(IOEthernetInterface)==PONG_ETHERNET_INTERFACE_SIZE);
extern "C" int pong_air_admin(void);
extern "C" int pong_air_public(int32_t);
#include "PongAwdlPort.h"

struct AirBuffer {
    AirFrame *frame = static_cast<AirFrame *>(IOMallocData(sizeof(AirFrame)));
    ~AirBuffer() {
        if (!frame) return;
        auto p = reinterpret_cast<volatile uint8_t *>(frame);
        for (unsigned i=0;i<sizeof(AirFrame);i++) p[i]=0;
        IOFreeData(frame,sizeof(AirFrame));
    }
};
class PongAirClient : public IOUserClient {
    OSDeclareDefaultStructors(PongAirClient)
    unsigned cursor = 0; // serialized with the scan snapshot
    AwdlPipe pipe;
    static bool read(IOExternalMethodArguments *a, AirFrame *f) {
        if (auto d=a->structureInputDescriptor) {
            if (d->getLength()!=sizeof(*f) || d->prepare()!=kIOReturnSuccess) return false;
            bool ok=d->readBytes(0,f,sizeof(*f))==sizeof(*f);
            d->complete();
            return ok;
        }
        if (!a->structureInput || a->structureInputSize!=sizeof(*f)) return false;
        memcpy(f,a->structureInput,sizeof(*f));
        return true;
    }
public:
    bool awdl = false;
    IOReturn clientMemoryForType(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **memory) override {
        return awdl ? pipe.memory(type,options,memory) : kIOReturnUnsupported;
    }
    void free() override {
        pipe.end();
        IOUserClient::free();
    }
    IOReturn clientClose() override {
        pipe.stop();
        if (!isInactive()) terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector,IOExternalMethodArguments *a,
                            IOExternalMethodDispatch *,OSObject *,void *) override {
        if (!pong_air_admin()) return kIOReturnNotPrivileged;
        if (!a || isInactive()) return kIOReturnBadArgument;
        if (selector==1 || selector==5 || selector==7) {
            if (!a->structureOutput || !a->structureOutputSize) return kIOReturnBadArgument;
            *static_cast<uint8_t *>(a->structureOutput) = selector==1 || (selector==5 && awdl); // UC requests, KEV events (awdl0: the pipe), no DriverKit
            a->structureOutputSize=1;
            return kIOReturnSuccess;
        }
        if (awdl && selector==2) return pipe.listen(a);
        if (awdl && selector==3) return pipe.start();
        if (awdl && selector==4) { pipe.stop(); return kIOReturnSuccess; }
        if (selector!=0) return kIOReturnUnsupported;
        AirBuffer storage;
        auto f=storage.frame;
        if (!f) return kIOReturnNoMemory;
        if (!read(a,f)) return kIOReturnBadArgument;
        auto out=a->structureOutputDescriptor;
        uint32_t room=out ? a->structureOutputDescriptorSize : a->structureOutputSize;
        uint32_t bytes=0;
        int rc=awdl && !awdlAnswer ? ENXIO : airFrame(*f,room,&cursor,bytes,awdl ? awdlAnswer : nullptr);
        if (rc || !bytes) return rc;
        if (out) {
            if (out->getLength()<bytes || out->prepare()!=kIOReturnSuccess) return kIOReturnVMError;
            bool ok=out->writeBytes(0,f->data,bytes)==bytes;
            out->complete();
            if (!ok) return kIOReturnVMError;
            a->structureOutputDescriptorSize=bytes;
        } else {
            if (!a->structureOutput) return kIOReturnBadArgument;
            memcpy(a->structureOutput,f->data,bytes);
            a->structureOutputSize=bytes;
        }
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(PongAirClient, IOUserClient)

// Apple's right to the wireless driver's own connection, which System Information and the Wi-Fi settings have. As on a Mac it is enough for questions.
static bool airTrusted()
{
    auto right=IOUserClient::copyClientEntitlement(current_task(),"com.apple.security.iokit-user-client-class");
    auto list=OSDynamicCast(OSArray,right);
    bool yes=false;
    for (unsigned i=0;list && i<list->getCount();i++) {
        auto name=OSDynamicCast(OSString,list->getObject(i));
        yes|=name && name->isEqualTo("IO80211APIUserClient");
    }
    OSSafeReleaseNULL(right);
    return yes;
}

class PongAirInterface : public IOEthernetInterface {
    OSDeclareDefaultStructors(PongAirInterface)
    unsigned ioctlCursor = 0;
public:
    bool awdl = false;
    const char *getNamePrefix() const override { return awdl ? "awdl" : IOEthernetInterface::getNamePrefix(); }
    IOReturn attachToDataLinkLayer(IOOptionBits options,void *parameter) override {
        if (!setInterfaceSubType(IFNET_SUBFAMILY_WIFI)) return kIOReturnError;
        auto rc=IOEthernetInterface::attachToDataLinkLayer(options,parameter);
        if (rc==kIOReturnSuccess) {
            char name[16]={};
            snprintf(name,sizeof name,"%s%u",getNamePrefix(),getUnitNumber());
            setProperty("IOInterfaceName",name);
            // What macOS asks of this interface by flags: local net private, its own neighbour discovery, restricted
            // receive, AWDL, no ACK priority. As in UniXNU's ShengEthernet.cpp.
            if (awdl && getIfnet()) ifnet_set_eflags(getIfnet(),0x003e0000,0x003e0000);
        }
        return rc;
    }
    SInt32 performCommand(IONetworkController *controller,unsigned long cmd,void *arg0,void *arg1) override {
        if (cmd!=AirSet && cmd!=AirGet)
            return IOEthernetInterface::performCommand(controller,cmd,arg0,arg1);
        auto q=static_cast<AirRequest *>(arg1);
        if (!pong_air_admin()) {
            const int who=!awdl && cmd==AirGet && q ? pong_air_public(q->type) : 0;     // 1 everybody, 2 programs with Apple's right
            if (who!=1 && !(who==2 && airTrusted())) return EPERM;
        }
        if (!q || q->length>AirMax || (q->length && !q->address)) return EINVAL;
        AirBuffer storage;
        auto f=storage.frame;
        if (!f) return ENOMEM;
        memset(f,0,sizeof(*f));
        f->request=*q;
        f->op=static_cast<uint32_t>(cmd);
        f->sent=q->length;
        if (cmd==AirSet && q->length && copyin(q->address,f->data,q->length)) return EFAULT;
        uint32_t n=0;
        int rc=awdl && !awdlAnswer ? ENXIO : airFrame(*f,q->length ? q->length : 4,&ioctlCursor,n,awdl ? awdlAnswer : nullptr);
        if (!rc && cmd==AirGet) {
            if (q->length && n && (n>q->length || copyout(f->data,q->address,n))) return EFAULT;
            q->value=f->request.value;
            q->length=f->request.length;
        }
        return rc;
    }
    IOReturn newUserClient(task_t task,void *security,UInt32 type,IOUserClient **handler) override {
        if (type) return IOEthernetInterface::newUserClient(task,security,type,handler);
        if (!pong_air_admin() || IOUserClient::clientHasPrivilege(security,kIOClientPrivilegeAdministrator))
            return kIOReturnNotPrivileged;
        auto client=OSTypeAlloc(PongAirClient);
        if (!client) return kIOReturnNoMemory;
        client->awdl=awdl;
        if (!client->initWithTask(task,security,type) || !client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *handler=client;
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(PongAirInterface, IOEthernetInterface)
