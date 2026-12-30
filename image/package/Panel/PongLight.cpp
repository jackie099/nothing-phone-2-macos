// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native registration and ranges adapted from Opd2515Backlight and sheng
// AppleARMBacklight. Only C++ lifetime and class identity come from the KC.
// The board owns the methods, does not start Apple PWM or IOFramebuffer PM.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <sys/errno.h>
extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_light_classes() __asm__("__GLOBAL__sub_I_PongLight.cpp");
extern "C" bool pong_panel_ui_target(unsigned);
// The light sensor (../Light, from UniXNU-sheng).
extern "C" void pong_als_classes() __asm__("__GLOBAL__sub_I_ShengAlsHidService.cpp");
extern "C" IOService *sheng_als_hid_allocate(void);
extern "C" int sheng_als_hid_active(void);
extern "C" void sheng_als_hid_report_lux(uint32_t);
extern "C" void sheng_als_hid_report_cct(uint32_t);
extern const uint64_t eventServiceClass[] __asm__("__ZN17IOHIDEventService10gMetaClassE");

class AppleARMBacklight : public IOService {
    OSDeclareDefaultStructors(AppleARMBacklight)
    unsigned char storage[0x368-sizeof(IOService)];
public:
    virtual void handlePCCUpdate(int,int);
};
class IOFramebuffer;
class IODisplayConnect;
class IODisplay : public IOService {
    OSDeclareAbstractStructors(IODisplay)
    unsigned char storage[0x1b0-sizeof(IOService)];
public:
    // The GOP has no IOFramebuffer connection. No Apple PM state to initialize.
    virtual IODisplayConnect *getConnection() = 0;
    virtual IOReturn getConnectFlagsForDisplayMode(int,unsigned *) = 0;
    virtual IOReturn getGammaTableByIndex(unsigned *,unsigned *,unsigned *,void **) = 0;
    virtual IOReturn readFramebufferEDID() = 0;
    virtual IOReturn framebufferEvent(IOFramebuffer *,int,void *) = 0;
    virtual bool setForKey(OSDictionary *,const OSSymbol *,int,int,int) = 0;
    virtual bool doIntegerSet(OSDictionary *,const OSSymbol *,unsigned) = 0;
    virtual bool doDataSet(const OSSymbol *,OSData *) = 0;
    virtual bool doUpdate() = 0;
    virtual void initPowerManagement(IOService *) = 0;
    virtual void dropOneLevel() = 0;
    virtual void makeDisplayUsable() = 0;
#define PONG_RESERVED(n) virtual void _RESERVEDIODisplay##n() = 0;
    PONG_RESERVED(0) PONG_RESERVED(1) PONG_RESERVED(2) PONG_RESERVED(3) PONG_RESERVED(4)
    PONG_RESERVED(5) PONG_RESERVED(6) PONG_RESERVED(7) PONG_RESERVED(8) PONG_RESERVED(9)
    PONG_RESERVED(10) PONG_RESERVED(11) PONG_RESERVED(12) PONG_RESERVED(13) PONG_RESERVED(14)
    PONG_RESERVED(15) PONG_RESERVED(16) PONG_RESERVED(17) PONG_RESERVED(18) PONG_RESERVED(19)
#undef PONG_RESERVED
};
static_assert(sizeof(IODisplay)==0x1b0 && sizeof(AppleARMBacklight)==0x368);
namespace {
IOService *light,*display;
bool number(OSDictionary *d,const char *key,unsigned x) {
    OSNumber *n=OSNumber::withNumber(x,32);
    bool ok=n && d->setObject(key,n);
    OSSafeReleaseNULL(n);
    return ok;
}
bool range(OSDictionary *d,const char *key,unsigned low,unsigned high,unsigned x) {
    OSDictionary *r=OSDictionary::withCapacity(3);
    bool ok=r && number(r,"min",low) && number(r,"max",high) &&
            number(r,"value",x) && d->setObject(key,r);
    OSSafeReleaseNULL(r);
    return ok;
}
bool publish(IOService *s,unsigned v) {
    OSDictionary *params=OSDictionary::withCapacity(2);
    bool ok=params && range(params,"brightness",10,2048,v) &&
        range(params,"BrightnessMilliNits",2441,500000,(500000u*v+1024)/2048) &&
        s->setProperty("IODisplayParameters",params);
    OSSafeReleaseNULL(params);
    return ok;
}
IOReturn setLevel(OSObject *obj) {
    auto d=OSDynamicCast(OSDictionary,obj);
    if (!d) return kIOReturnBadArgument;
    if (auto nested=OSDynamicCast(OSDictionary,d->getObject("IODisplayParameters"))) d=nested;
    auto fixed=OSDynamicCast(OSNumber,d->getObject("brightness-nits"));
    OSObject *b=d->getObject("brightness");
    if (auto entry=OSDynamicCast(OSDictionary,b)) b=entry->getObject("value");
    auto raw=OSDynamicCast(OSNumber,b);
    if (!fixed && !raw) return d->getObject("commit") || d->getObject("FadePeriod") ?
        kIOReturnSuccess:kIOReturnUnsupported;
    unsigned v=0;
    if (fixed) {
        int nits=int(fixed->unsigned32BitValue());
        v=nits>0 ? unsigned((uint64_t(nits)*2048+(250u<<16))/(500u<<16)):0;
    } else v=raw->unsigned32BitValue();
    v=v<10?10:v>2048?2048:v;
    return pong_panel_ui_target(v)?kIOReturnSuccess:kIOReturnNotReady;
}
bool calibrated(IOService *s) {
    // Nominal 16.16 slider positions, not photometer readings.
    const unsigned nits[]={0,3,5,7,10,14,20,28,40,56,78,105,140,192,265,365,500};
    uint32_t table[17];
    for (unsigned i=0;i<17;++i) table[i]=nits[i]<<16;
    uint8_t force=1;
    OSDictionary *c=OSDictionary::withCapacity(6);
    bool ok=c && number(c,"lMinProduct",table[1]) && number(c,"lMinPanel",table[1]) &&
        number(c,"lMidProduct",table[12]) && number(c,"lMidPanel",table[12]) &&
        number(c,"lMaxProduct",table[16]) && number(c,"lMaxPanel",table[16]) &&
        s->setProperty("backlight-calibration-parameters",c) &&
        s->setProperty("backlight-marketing-table",table,sizeof table) &&
        s->setProperty("LminProduct",3ULL,32) && s->setProperty("LmidProduct",140ULL,32) &&
        s->setProperty("LmaxProduct",table+16,sizeof(uint32_t)) &&
        s->setProperty("force-brightness-control",&force,1) && s->setProperty("Built-In",true);
    OSSafeReleaseNULL(c);
    return ok;
}
bool loaded(const char *name,const OSMetaClass *expected,unsigned size) {
    auto symbol=OSSymbol::withCString(name);
    auto mc=symbol?OSMetaClass::copyMetaClassWithName(symbol):nullptr;
    OSSafeReleaseNULL(symbol);
    bool valid=mc && mc==expected && mc->getClassSize()==size && mc->getSuperClass()==IOService::metaClass;
    if (mc) mc->releaseMetaClass();
    return valid;
}
}
class PongBacklight final : public AppleARMBacklight {
    OSDeclareDefaultStructors(PongBacklight)
public:
    void handlePCCUpdate(int,int) override {}
    IOReturn setProperties(OSObject *o) override { return setLevel(o); }
};
class PongPanelDisplay final : public IODisplay {
    OSDeclareDefaultStructors(PongPanelDisplay)
public:
    IODisplayConnect *getConnection() override { return nullptr; }
    IOReturn getConnectFlagsForDisplayMode(int,unsigned *) override { return kIOReturnUnsupported; }
    IOReturn getGammaTableByIndex(unsigned *,unsigned *,unsigned *,void **) override { return kIOReturnUnsupported; }
    IOReturn readFramebufferEDID() override { return kIOReturnUnsupported; }
    IOReturn framebufferEvent(IOFramebuffer *,int,void *) override { return kIOReturnUnsupported; }
    bool setForKey(OSDictionary *,const OSSymbol *,int,int,int) override { return false; }
    bool doIntegerSet(OSDictionary *,const OSSymbol *,unsigned) override { return false; }
    bool doDataSet(const OSSymbol *,OSData *) override { return false; }
    bool doUpdate() override { return false; }
    void initPowerManagement(IOService *) override {}
    void dropOneLevel() override {}
    void makeDisplayUsable() override {}
#define PONG_RESERVED(n) void _RESERVEDIODisplay##n() override {}
    PONG_RESERVED(0) PONG_RESERVED(1) PONG_RESERVED(2) PONG_RESERVED(3) PONG_RESERVED(4)
    PONG_RESERVED(5) PONG_RESERVED(6) PONG_RESERVED(7) PONG_RESERVED(8) PONG_RESERVED(9)
    PONG_RESERVED(10) PONG_RESERVED(11) PONG_RESERVED(12) PONG_RESERVED(13) PONG_RESERVED(14)
    PONG_RESERVED(15) PONG_RESERVED(16) PONG_RESERVED(17) PONG_RESERVED(18) PONG_RESERVED(19)
#undef PONG_RESERVED
    IOReturn setProperties(OSObject *o) override { return setLevel(o); }
};
OSDefineMetaClassAndStructors(PongBacklight,AppleARMBacklight)
OSDefineMetaClassAndStructors(PongPanelDisplay,IODisplay)

namespace {
bool uiFail(const char *stage, unsigned rc=0) {
    IOLog("pong-panel: UI failed step=%s rc=0x%x\n",stage,rc);
    return false;
}
bool startServices(IOService *parent,OSData *edid,unsigned v) {
    if (parent->isInactive()) return uiFail("framebuffer-inactive");
    if (!edid || edid->getLength()!=256) return uiFail("NativeDisplayEDID");
    const uint8_t *bytes=static_cast<const uint8_t *>(edid->getBytesNoCopy());
    if (!bytes || bytes[126]!=1) return uiFail("EDID-layout");
    for (unsigned offset=0;offset<256;offset+=128) {
        unsigned sum=0;
        for (unsigned i=0;i<128;++i) sum+=bytes[offset+i];
        if (sum&255) return uiFail("EDID-checksum",offset);
    }
    // Both classes must have their real 26C5035r identity and layout before
    // the deferred subclass constructors run. A resident family can report
    // a load error, so use its metaclass as the authoritative test.
    OSReturn rc=OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
    if (!loaded("IODisplay",&IODisplay::gMetaClass,0x1b0))
        return uiFail("class-IODisplay",unsigned(rc));
    rc=OSKextLoadKextWithIdentifier("com.apple.driver.AppleARMPlatform");
    if (!loaded("AppleARMBacklight",&AppleARMBacklight::gMetaClass,0x368))
        return uiFail("class-AppleARMBacklight",unsigned(rc));
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return uiFail("preModLoad");
    pong_light_classes();
    rc=OSMetaClass::postModLoad(handle);
    if (rc!=kOSReturnSuccess) return uiFail("postModLoad",unsigned(rc));

    auto bl=new PongBacklight;
    auto ed=new PongPanelDisplay;
    auto match=OSDictionary::withCapacity(1);
    auto props=OSDictionary::withCapacity(1);
    bool attached=false,linked=false,started=false;
    const char *failure=nullptr;
    if (!bl) failure="alloc-backlight";
    else if (!ed) failure="alloc-display";
    else if (!match) failure="alloc-match";
    else if (!props) failure="alloc-props";
    else if (!bl->init()) failure="init-backlight";
    else if (!ed->init()) failure="init-display";
    else if (!props->setObject("backlight-control",kOSBooleanTrue)) failure="match-control";
    else if (!match->setObject("IOPropertyMatch",props)) failure="IOPropertyMatch";
    else if (!ed->setProperty("IODisplayEDID",edid)) failure="IODisplayEDID";
    else if (!ed->setProperty("DisplayVendorID",uint64_t(bytes[8]<<8|bytes[9]),32)) failure="DisplayVendorID";
    else if (!ed->setProperty("DisplayProductID",uint64_t(bytes[10]|bytes[11]<<8),32)) failure="DisplayProductID";
    else {
        ed->setName("NativeDisplay");
        bl->setName("Pong NT37705 Backlight");
        if (!publish(ed,v)) failure="publish-display";
        else if (!publish(bl,v)) failure="publish-backlight";
        else if (!calibrated(bl)) failure="calibration";
        else if (!(linked=ed->attach(parent))) failure="attach-display";
        else if (!(attached=bl->attach(parent))) failure="attach-backlight";
        else if (!(started=bl->start(parent))) failure="start-backlight";
        else if (!bl->setProperty("backlight-control",true)) failure="backlight-control";
        else if (!parent->setProperty("BacklightMatching",match)) failure="BacklightMatching";
    }
    OSSafeReleaseNULL(match);
    OSSafeReleaseNULL(props);
    if (failure) {
        if (started) bl->stop(parent);
        if (attached) bl->detach(parent);
        if (linked) ed->detach(parent);
        OSSafeReleaseNULL(ed);
        OSSafeReleaseNULL(bl);
        return uiFail(failure);
    }
    // IODisplayForFramebuffer searches attached children. Do not run
    // IODisplay::start (requires an IOFramebuffer connection).
    display=ed;
    light=bl;
    bl->registerService();
    IOLog("pong-panel: IODisplay + AppleARMBacklight ready DBV=%u\n",v);
    return true;
}
IOService *findService(const char *name) {
    auto match=IOService::serviceMatching(name);
    IOService *service=match?IOService::copyMatchingService(match):nullptr;
    OSSafeReleaseNULL(match);
    return service;
}
}
extern "C" void pong_light_publish(unsigned v) {
    if (light && display) {
        bool ed=publish(display,v),bl=publish(light,v);
        if (!ed || !bl) IOLog("pong-panel: UI refresh display=%u backlight=%u\n",unsigned(ed),unsigned(bl));
    }
}
extern "C" bool pong_light_start(unsigned v) {
    // Single attempt by the worker after opt-in. This is the same service
    // matched by PongDigitizer. IODisplay itself is abstract on 26C5035r.
    IOService *parent=findService("NativeLegacyDisplay");
    if (!parent) return uiFail("framebuffer-match");
    OSObject *property=parent->copyProperty("NativeDisplayEDID");
    bool ok=startServices(parent,OSDynamicCast(OSData,property),v);
    OSSafeReleaseNULL(property);
    parent->release();
    return ok;
}

static unsigned colour;                                 // of the light, in kelvin; 0 until the sensor has said
extern "C" void pong_als_colour(unsigned kelvin) {
    __atomic_store_n(&colour,kelvin,__ATOMIC_RELAXED);
    sheng_als_hid_report_cct(kelvin);                   // nothing before the service exists
}

// The daemon has a reading of the light sensor. The first one makes it a sensor of macOS, built into this display: from then on macOS has its own
// automatic brightness, and the slider and HDR go by the same value. One attempt per start.
extern "C" int pong_als_report(unsigned millilux) {
    static unsigned once;
    if (!sheng_als_hid_active()) {
        unsigned none=0;
        if (!__atomic_compare_exchange_n(&once,&none,1u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return EIO;
        OSReturn rc=OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
        if (!loaded("IOHIDEventService",reinterpret_cast<const OSMetaClass *>(eventServiceClass),0xc8)) return uiFail("class-IOHIDEventService",unsigned(rc)),ENXIO;
        IOService *resource=findService("IOHIDResource");
        void *handle=resource?OSMetaClass::preModLoad(g_kernel_kmod_info.name):nullptr;
        if (handle) pong_als_classes();
        IOService *sensor=handle && OSMetaClass::postModLoad(handle)==kOSReturnSuccess?sheng_als_hid_allocate():nullptr;
        bool linked=sensor && sensor->init() && sensor->attach(resource),started=linked && sensor->start(resource);
        if (linked && !started) sensor->detach(resource);
        if (!started) OSSafeReleaseNULL(sensor);
        OSSafeReleaseNULL(resource);
        IOLog("pong-panel: light sensor attached=%u started=%u\n",unsigned(linked),unsigned(started));
        if (!started) return ENXIO;
        sheng_als_hid_report_cct(__atomic_load_n(&colour,__ATOMIC_RELAXED));
    }
    sheng_als_hid_report_lux(millilux);
    return 0;
}

// Only the panel worker calls this, following a real HID report. These are
// separate commands in IOHIDSystem::setProperties, each returning early.
extern "C" bool pong_panel_activity(bool wake) {
    IOService *hid=findService("IOHIDSystem");
    if (!hid || hid->isInactive()) {
        OSSafeReleaseNULL(hid);
        IOLog("pong-panel: no active IOHIDSystem\n");
        return false;
    }
    auto idle=OSDictionary::withCapacity(1);
    IOReturn a=idle && number(idle,"IOHIDActivityUserIdle",0)?
        hid->setProperties(idle):kIOReturnNoMemory;
    OSSafeReleaseNULL(idle);
    IOReturn b=kIOReturnSuccess;
    if (wake) {
        auto tickle=OSDictionary::withCapacity(1);
        b=tickle && number(tickle,"DisplayTickle",0)?
            hid->setProperties(tickle):kIOReturnNoMemory;
        OSSafeReleaseNULL(tickle);
    }
    hid->release();
    if (a || b) IOLog("pong-panel: HID activity idle=0x%x tickle=0x%x\n",unsigned(a),unsigned(b));
    return !a && !b;
}
