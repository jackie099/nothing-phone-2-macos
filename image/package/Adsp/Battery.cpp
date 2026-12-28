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
