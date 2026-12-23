// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
namespace bt {
static IOService *radio;
static uint8_t local[6];
static bool property(IORegistryEntry *node,const char *name,unsigned expected) {
    OSData *d=OSDynamicCast(OSData,node->getProperty(name));
    return d && d->getLength()==4 && !memcmp(d->getBytesNoCopy(),&expected,4);
}
static bool advertiseTransport() {
    IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
    IORegistryEntry *dt=IORegistryEntry::fromPath("/arm-io/bluetooth",gIODTPlane);
    OSData *id=chosen?OSDynamicCast(OSData,chosen->getProperty("unique-chip-id")):nullptr;
    bool ok=false;
    if (dt && id && id->getLength()>=8 && id->getLength()<=32 &&
        property(dt,"transport-encoding",1) && property(dt,"transport-speed",3200000)) {
        const uint8_t *p=static_cast<const uint8_t *>(id->getBytesNoCopy());
        unsigned any=0;
        for (unsigned i=0;i<id->getLength();i++) any|=p[i];
        if (any) {
            bt_identity(p,id->getLength(),local);
            IOService *r=new IOService;
            if (r && r->init()) {
                r->setName("bluetooth");
                IOService *provider=IOService::getPlatform();
                ok=provider && r->setProperty("device_type","bluetooth") &&
                   r->setProperty("transport-encoding",dt->getProperty("transport-encoding")) &&
                   r->setProperty("transport-speed",dt->getProperty("transport-speed")) &&
                   r->setProperty("local-mac-address",local,6) &&
                   dt->setProperty("local-mac-address",local,6) &&
                   chosen->setProperty("mac-address-bluetooth0",local,6) && r->attach(provider);
                if (ok) { radio=r; r->registerService(kIOServiceAsynchronous); }
            }
            if (r && !ok) r->release();
        }
    }
    if (chosen) chosen->release();
    if (dt) dt->release();
    return ok;
}
}
