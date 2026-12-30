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
#include "Opd2515BatteryPack.h"
extern kmod_info_t g_kernel_kmod_info;
extern "C" void battery_init(void) __asm__("__GLOBAL__sub_I_Battery.cpp");

// powerd judges the health by a pack with a bank below the battery, as in Apple's laptops; without them System Information recommends a service and
// System Settings shows a capacity of 0 %. From GuangYiDing/OPPO-Pad-Mini-macOS-Release, board/opd2515/package/Opd2515Battery.cpp.
class AppleSmartBatteryPack : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryPack)
};
OSDefineMetaClassAndStructors(AppleSmartBatteryPack, IOService)
class AppleSmartBatteryBank : public IOService {
    OSDeclareDefaultStructors(AppleSmartBatteryBank)
};
OSDefineMetaClassAndStructors(AppleSmartBatteryBank, IOService)

class PongBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(PongBattery)
    bool named=false;
    AppleSmartBatteryPack *pack=nullptr;
    AppleSmartBatteryBank *bank=nullptr;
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
    void data(const Sample &s) {
        OSDictionary *d=OSDictionary::withCapacity(20);
        if (!d) return;
        struct {
            OSDictionary *d;
            void put(const char *key,OSObject *o) const {if (o) d->setObject(key,o); OSSafeReleaseNULL(o);}
            void operator()(const char *key,int64_t value) const {put(key,OSNumber::withNumber((unsigned long long)value,64));}
            void operator()(const char *key,const char *value) const {put(key,OSString::withCString(value));}
        } into={d};
        opd2515_battery::describePack({s.percent(),s.mv(),s.ma(),s.temp() ? s.value[Temperature] : INT64_MIN,s.mah(Charge),s.mah(ChargeFull),s.mah(ChargeDesign),s.cycles(),
            s.value[Status]==4},into);
        extra("BatteryData",d);
        const bool fresh=!pack;
        if (fresh) join();
        if (pack) {
            pack->setProperty("BatteryData",d);
            bank->setProperty("BatteryData",d);
            if (fresh) {pack->registerService(); bank->registerService();}  // only now: powerd reads BatteryData as soon as it sees them
        }
        d->release();
    }
    void join() {
        AppleSmartBatteryPack *p=OSTypeAlloc(AppleSmartBatteryPack);
        AppleSmartBatteryBank *b=OSTypeAlloc(AppleSmartBatteryBank);
        const bool attached=p && b && p->init() && b->init() && p->setProperty("ID",0ull,32) && p->setProperty("BankCount",1ull,32) && b->setProperty("ID",0ull,32) && p->attach(this);
        if (attached && b->attach(p)) {pack=p; bank=b; return;}
        if (attached) p->detach(this);
        OSSafeReleaseNULL(b);
        OSSafeReleaseNULL(p);
    }
    void health(const Sample &s,bool held) {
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
        // The gauge's own numbers, or none: 0 mAh would be a dead battery.
        if (s.mah(Charge) && s.mah(ChargeFull) && s.mah(ChargeDesign)) data(s);
        else {
            const Pair battery[]={{"PermanentFailureStatus",0},{"StateOfCharge",s.percent()},{"CycleCount",s.cycles()}};
            group("BatteryData",battery,3);
        }
        const bool charging=s.value[Status]==1 && !held;
        const Pair charger[]={{"IsCharging",charging},{"NotChargingReason",held ? 1<<24 : s.value[Usb] && !charging},{"SlowChargingReason",0}};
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
    void apply(const Sample &s,bool held) {
        setBatteryInstalled(true);
        setExternalConnected(s.value[Usb]);
        setExternalChargeCapable(s.value[Usb]);
        setIsCharging(s.value[Status]==1 && !held);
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
        health(s,held);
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
    // Before the sound processor answers: a battery, and the level of the last run. Only the cable is certain, no other way starts this image.
    void early(unsigned percent) {
        setBatteryInstalled(true);
        setExternalConnected(true);
        setExternalChargeCapable(true);
        setIsCharging(false);
        setCurrentCapacity(percent);
        setMaxCapacity(100);
        extra("PongBatteryStale",kOSBooleanTrue);
        updateStatus();
    }
    void stale() {
        extra("PongBatteryStale",kOSBooleanTrue);
        updateStatus();
        if (!pack) return;
        bank->terminate(); pack->terminate();
        OSSafeReleaseNULL(bank);
        OSSafeReleaseNULL(pack);
    }
};
OSDefineMetaClassAndStructors(PongBattery, IOPMPowerSource)
static PongBattery *source;
template <class First> static bool publish(First first)
{
    pong_smc_publish();
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    battery_init();
    if (OSMetaClass::postModLoad(handle)!=kOSReturnSuccess) return false;
    PongBattery *b=OSTypeAlloc(PongBattery);
    if (!b) return false;
    IOService *parent=IOService::getPlatform();
    if (!parent || !b->init() || !b->attach(parent)) {b->release();return false;}
    b->setName("PongBattery");
    first(b);
    b->registerService();
    source=b;
    return true;
}
bool publishBattery(const Sample &s,bool held)
{
    if (!s.complete()) return false;
    if (!source) return publish([&](PongBattery *b){b->apply(s,held);});
    source->apply(s,held);
    return true;
}
// macOS's charge manager asks once, when it starts, whether there is a battery. Without one it never offers the charge limit, and the sound
// processor, which knows the battery, is nine seconds too late for it.
extern "C" void pong_battery_early(unsigned percent)
{
    if (!source && percent<=100) publish([=](PongBattery *b){b->early(percent);});
}
extern "C" void pong_battery_never(void) {staleBattery();}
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
