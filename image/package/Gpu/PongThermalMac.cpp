// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tells macOS how hot the phone is, so that ProcessInfo.thermalState is right and programs can do less by themselves. PongThermalLevel.h says how that
// goes on a Mac and where it is known from. It is only a word: PongHeat.c decides about the clocks, as before.
//
// From GuangYiDing/OPPO-Pad-Mini-macOS-Release #429, board/opd2515/package/Opd2515ThermalMac.cpp, which adapts package/power/IcelandThermalLevel.cpp of the
// UniXNU port for the OnePlus Pad 3 Pro (zhangxucheng018/UniXNU-iceland, BSD-2-Clause-Patent). Different here: the level is that of our own policy.
//
// thermalmonitord looks for a service of the class AppleSMCSensorDispatcher, once a second until there is one. So ours has that name, and this file's
// constructors run with the policy's first word and only when macOS has not loaded a class of that name before.
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <string.h>
#include "PongHeat.h"
#include "PongThermalLevel.h"

namespace level = pong_thermal_level;

extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_thermal_classes(void) __asm__("__GLOBAL__sub_I_PongThermalMac.cpp");

static const char kRight[] = "com.apple.private.smcsensor.user-access";   // thermalmonitord has it, ordinary programs do not
static level::Mac gHeard;
static volatile uint32_t gOpens, gRefused, gReads, gWrites, gOdd;
static const char *gState = "not published";

static void count(volatile uint32_t *n) { (void)__atomic_add_fetch(n, 1u, __ATOMIC_RELAXED); }

class AppleSMCSensorDispatcher : public IOService {
    OSDeclareDefaultStructors(AppleSMCSensorDispatcher)
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcher, IOService)

class AppleSMCSensorDispatcherUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleSMCSensorDispatcherUserClient)

    static IOReturn sCount(OSObject *, void *, IOExternalMethodArguments *a) {
        a->scalarOutput[0] = 1u;
        return kIOReturnSuccess;
    }
    static IOReturn give(IOExternalMethodArguments *a, uint32_t first) {
        if (!a->structureOutput) return kIOReturnBadArgument;
        uint32_t out[level::kSlots];
        level::list(out, first);
        memcpy(a->structureOutput, out, sizeof(out));
        return kIOReturnSuccess;
    }
    static IOReturn sKeys(OSObject *, void *, IOExternalMethodArguments *a) { return give(a, level::kKey); }
    static IOReturn sValues(OSObject *, void *, IOExternalMethodArguments *a) {
        count(&gReads);
        return give(a, gHeard.now());
    }
    // It wants to leave values of its own in the SMC. Nobody reads them here.
    static IOReturn sWrite(OSObject *, void *, IOExternalMethodArguments *a) {
        const bool ok = level::writeOk(static_cast<const uint8_t *>(a->structureInput), a->structureInputSize);
        count(ok ? &gWrites : &gOdd);
        return ok ? kIOReturnSuccess : kIOReturnBadArgument;
    }

public:
    bool initWithTask(task_t owner, void *token, UInt32 type) override {
        OSObject *right = copyClientEntitlement(owner, kRight);
        const bool may = right == kOSBooleanTrue;
        OSSafeReleaseNULL(right);
        if (!may) {
            count(&gRefused);
            return false;
        }
        if (!IOUserClient::initWithTask(owner, token, type)) return false;
        setProperty(kIOUserClientDefaultLockingKey, kOSBooleanTrue);
        return true;
    }
    bool start(IOService *provider) override {
        if (!OSDynamicCast(AppleSMCSensorDispatcher, provider) || !IOUserClient::start(provider)) return false;
        count(&gOpens);
        return true;
    }
    IOReturn clientClose(void) override {
        if (getProvider() != nullptr) terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *a, IOExternalMethodDispatch *, OSObject *, void *) override {
        static const IOExternalMethodDispatch kMethods[level::kSelectors] = {
            {&AppleSMCSensorDispatcherUserClient::sCount, 0, 0, 1, 0},
            {&AppleSMCSensorDispatcherUserClient::sKeys, 0, 0, 0, level::kListBytes},
            {&AppleSMCSensorDispatcherUserClient::sValues, 0, 0, 0, level::kListBytes},
            {&AppleSMCSensorDispatcherUserClient::sWrite, 0, level::kWriteBytes, 0, 0},
        };
        if (selector >= level::kSelectors) {
            count(&gOdd);
            return kIOReturnUnsupported;
        }
        return IOUserClient::externalMethod(selector, a, const_cast<IOExternalMethodDispatch *>(&kMethods[selector]), this, nullptr);
    }
};
OSDefineMetaClassAndStructors(AppleSMCSensorDispatcherUserClient, IOUserClient)

static bool nameTaken(const char *name) {
    const OSSymbol *s = OSSymbol::withCString(name);
    const bool taken = !s || OSMetaClass::getMetaClassWithName(s) != nullptr;
    OSSafeReleaseNULL(s);
    return taken;
}

static const char *publish() {
    if (nameTaken("AppleSMCSensorDispatcher") || nameTaken("AppleSMCSensorDispatcherUserClient")) return "macOS has its own";
    IOService *const parent = IOService::getResourceService();
    void *load = parent ? OSMetaClass::preModLoad(g_kernel_kmod_info.name) : nullptr;
    if (!load) return "preModLoad";
    pong_thermal_classes();
    if (OSMetaClass::postModLoad(load) != KERN_SUCCESS) return "postModLoad";
    AppleSMCSensorDispatcher *svc = OSTypeAlloc(AppleSMCSensorDispatcher);
    bool attached = false, ok = false;
    if (svc && svc->init() && (attached = svc->attach(parent)) && svc->start(parent)) {
        svc->setProperty("IOUserClientClass", "AppleSMCSensorDispatcherUserClient");
        svc->registerService();
        ok = true;
    } else if (attached) {
        svc->detach(parent);
    }
    OSSafeReleaseNULL(svc);
    return ok ? "published" : "start";
}

// The policy's thread, after each reading.
void pong_thermal_hear(unsigned pressure) {
    static bool tried;
    gHeard.hear(pressure);
    if (tried) return;
    tried = true;
    gState = publish();
}
void pong_thermal_seen(struct pong_thermal_seen *s) {
    *s = {gState, gHeard.now(), gOpens, gRefused, gReads, gWrites, gOdd};
}
