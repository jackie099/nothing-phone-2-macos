// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/c++/OSBoolean.h>
#include <mach/kmod.h>
#include "Battery.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" void battery_init(void) __asm__("__GLOBAL__sub_I_Battery.cpp");

class PongBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(PongBattery)
    bool named=false;
    void extra(const char *key,OSObject *object) {
        const OSSymbol *name=OSSymbol::withCString(key);
        if (object && name) setPSProperty(name,object);
        OSSafeReleaseNULL(name);
    }
    void number(const char *key,int value) {
        OSNumber *n=OSNumber::withNumber((unsigned long long)value,32);
        extra(key,n);
        OSSafeReleaseNULL(n);
    }
    // Two groups that powerd and System Settings read, and a name for the battery, without which powerd keeps no history of its health
    // and complains with eight lines at each report. From UniXNU-sheng 10ff217, package/ShengBattery.cpp.
    struct Pair {const char *key;int value;};
    void group(const char *key,const Pair *pairs,unsigned count) {
        OSDictionary *d=OSDictionary::withCapacity(count);
        if (!d) return;
        for (unsigned i=0;i<count;++i) {
            OSNumber *n=OSNumber::withNumber((unsigned long long)pairs[i].value,32);
            if (n) d->setObject(pairs[i].key,n);
            OSSafeReleaseNULL(n);
        }
        extra(key,d);
        d->release();
    }
    void health(const Sample &s) {
        if (!named) {
            const OSSymbol *name=OSSymbol::withCString("PONG-BAT-0001");
            if (name) {setSerial(const_cast<OSSymbol *>(name));named=true;}
            OSSafeReleaseNULL(name);
        }
        OSString *word=OSString::withCString(s.good() ? "Good" : "Check Battery");
        extra(kIOPMPSBatteryHealthKey,word);
        OSSafeReleaseNULL(word);
        number("PermanentFailureStatus",0);
        if (s.left()) number("MaximumCapacityPercent",s.left());
        const int full=s.mah(ChargeFull);
        const Pair battery[]={{"PermanentFailureStatus",0},{"StateOfCharge",s.percent()},{"CycleCount",s.cycles()},
            {"DesignCapacity",s.mah(ChargeDesign)},{"NominalChargeCapacity",full},{"FullChargeCapacity",full}};
        group("BatteryData",battery,full && s.mah(ChargeDesign) ? 6 : 3);
        const bool charging=s.value[Status]==1;
        const Pair charger[]={{"IsCharging",charging},{"NotChargingReason",s.value[Usb] && !charging},{"SlowChargingReason",0}};
        group("ChargerData",charger,3);
    }
    void adapter(const Sample &s) {
        OSDictionary *d=OSDictionary::withCapacity(4);
        if (!d) return;
        const auto put=[d](const char *key,uint32_t value) {
            OSNumber *n=OSNumber::withNumber(value,32);
            if (n) d->setObject(key,n);
            OSSafeReleaseNULL(n);
        };
        put(kIOPMPSAdapterDetailsFamilyKey,s.value[Usb] ? s.family() : 0);
        if (s.value[Usb] && s.adapterMv() && s.adapterMa()) {
            put(kIOPMPSAdapterDetailsWattsKey,uint32_t((int64_t(s.adapterMv())*s.adapterMa()+500000)/1000000));
            put(kIOPMPSAdapterDetailsVoltage,uint32_t(s.adapterMv()));
            put(kIOPMPSAdapterDetailsAmperageKey,uint32_t(s.adapterMa()));
        }
        extra(kIOPMPSAdapterDetailsKey,d);
        d->release();
    }
public:
    void apply(const Sample &s) {
        setBatteryInstalled(true);
        setExternalConnected(s.value[Usb]);
        setExternalChargeCapable(s.value[Usb]);
        setIsCharging(s.value[Status]==1);
        setAtWarnLevel(s.low());
        setAtCriticalLevel(s.empty());
        setCurrentCapacity(s.percent());
        setMaxCapacity(100);
        setVoltage(s.mv());
        setAmperage(s.ma());
        const int minutes=s.minutes();
        setTimeRemaining(minutes<0 ? 0xffff : unsigned(minutes));
        if (s.cycles()) setCycleCount(unsigned(s.cycles()));
        if (s.mah(Charge)) number("AppleRawCurrentCapacity",s.mah(Charge));
        if (s.mah(ChargeFull)) {
            number("AppleRawMaxCapacity",s.mah(ChargeFull));
            number("NominalChargeCapacity",s.mah(ChargeFull));
        }
        if (s.mah(ChargeDesign)) number("DesignCapacity",s.mah(ChargeDesign));
        health(s);
        adapter(s);
        number("InstantAmperage",s.ma());
        extra("FullyCharged",s.value[Status]==4 ? kOSBooleanTrue : kOSBooleanFalse);
        extra("USBOnline",s.value[Usb] ? kOSBooleanTrue : kOSBooleanFalse);
        extra("PongBatteryStale",kOSBooleanFalse);
        if (s.temp()) number("Temperature",s.value[Temperature]);
        else {
            properties->removeObject("Temperature");
            removeProperty("Temperature");
        }
        updateStatus();
    }
    void stale() {
        extra("PongBatteryStale",kOSBooleanTrue);
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(PongBattery, IOPMPowerSource)
static PongBattery *source;
bool publishBattery(const Sample &s)
{
    if (!s.complete()) return false;
    if (source) {source->apply(s);return true;}
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    battery_init();
    if (OSMetaClass::postModLoad(handle)!=kOSReturnSuccess) return false;
    PongBattery *b=OSTypeAlloc(PongBattery);
    if (!b) return false;
    IOService *parent=IOService::getPlatform();
    if (!parent || !b->init() || !b->attach(parent)) {b->release();return false;}
    b->setName("PongBattery");
    b->apply(s);
    b->registerService();
    source=b;
    return true;
}
void staleBattery()
{
    if (!source) return;
    source->stale();
    source->terminate();
    source->release();
    source=nullptr;
}
#include "SpeakerService.h"
#include "MicService.h"
