// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stand-in for Apple's SMC, so that the charge limit of System Settings > Battery works. What it answers and why: Opd2515SmcProto.h.
//
// From GuangYiDing/OPPO-Pad-Mini-macOS-Release, board/opd2515/package/Opd2515Smc.cpp. Different here: no High Power mode, because this phone's clocks
// have nothing to offer beyond the automatic one, so that key does not exist; and the classes are made as in Gpu/PongThermalMac.cpp, only when
// macOS has none of these names. The limit goes to the battery's code (Hold in Battery.h).
//
// IOUSBHostFamily would take any AppleSMC for Apple's own class when the device tree's product node has "usb-c-smc-pwr" (ours has not); then
// nothing is published.
#include "Opd2515SmcProto.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include "Battery.h"

namespace smc = opd2515_smc;

extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_smc_classes(void) __asm__("__GLOBAL__sub_I_PongSmc.cpp");

// powerd has it (apple-oss-distributions/PowerManagement, pmconfigd/entitlements.plist). Without it the limit can be read, not written.
static const char kMayLimit[] = "com.apple.private.iokit.soc-limit";
static const char kMayAsk[] = "com.apple.private.applesmc.user-access";   // thermalmonitord; it reads only, here as well
static volatile uint32_t gLimit;   // as macOS wrote it last: percent, flags << 8

class AppleSMC : public IOService {
    OSDeclareDefaultStructors(AppleSMC)
};
OSDefineMetaClassAndStructors(AppleSMC, IOService)

class AppleSMCClient : public IOUserClient {
    OSDeclareDefaultStructors(AppleSMCClient)

    static IOReturn sNothing(OSObject *, void *, IOExternalMethodArguments *) { return kIOReturnSuccess; }
    static IOReturn sCall(OSObject *target, void *, IOExternalMethodArguments *a) {
        const uint8_t *in = static_cast<const uint8_t *>(a->structureInput);
        uint8_t *out = static_cast<uint8_t *>(a->structureOutput);
        const uint32_t now = __atomic_load_n(&gLimit, __ATOMIC_ACQUIRE);
        smc::ChargeLimit limit = { static_cast<uint8_t>(now), static_cast<uint8_t>(now >> 8) };
        const smc::Answer done = smc::answer(in, a->structureInputSize, out, a->structureOutputSize, limit, static_cast<AppleSMCClient *>(target)->mayLimit);
        if (done == smc::kNobodySendsThis) return kIOReturnBadArgument;
        if (smc::getWord(out + smc::kAtKey) == smc::kKeyHighPower && out[smc::kAtResult] == smc::kOk) {
            out[smc::kAtResult] = smc::kNoSuchKey;
            out[smc::kAtData] = out[smc::kAtAttr] = 0;
            smc::putWord(out + smc::kAtSize, 0);
            smc::putWord(out + smc::kAtType, 0);
        }
        if (done == smc::kLimitWritten) {
            __atomic_store_n(&gLimit, uint32_t(limit.percent) | uint32_t(limit.flags) << 8, __ATOMIC_RELEASE);
            pong_battery_wish(1, limit.percent);
            IOLog("pong-battery: macOS wants a limit of %u%%, flags 0x%x\n", limit.percent, limit.flags);
        }
        return kIOReturnSuccess;
    }

    bool mayLimit;   // zeroed by OSObject

public:
    bool initWithTask(task_t owner, void *token, UInt32 type) override {
        const auto has = [owner](const char *name) {
            OSObject *right = copyClientEntitlement(owner, name);
            const bool yes = right == kOSBooleanTrue;
            OSSafeReleaseNULL(right);
            return yes;
        };
        mayLimit = has(kMayLimit);
        if (!smc::mayOpen(type, mayLimit, has(kMayAsk)) || !IOUserClient::initWithTask(owner, token, type)) return false;
        setProperty("IOUserClientDefaultLocking", kOSBooleanTrue);
        return true;
    }
    bool start(IOService *provider) override { return OSDynamicCast(AppleSMC, provider) && IOUserClient::start(provider); }
    IOReturn clientClose() override {
        if (getProvider()) terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override {
        static const IOExternalMethodDispatch kMethods[3] = {
            { &AppleSMCClient::sNothing, 0, 0, 0, 0 },   // open
            { &AppleSMCClient::sNothing, 0, 0, 0, 0 },   // close
            { &AppleSMCClient::sCall, 0, kIOUCVariableStructureSize, 0, kIOUCVariableStructureSize },
        };
        if (selector >= 3) return kIOReturnUnsupported;
        return IOUserClient::externalMethod(selector, args, const_cast<IOExternalMethodDispatch *>(&kMethods[selector]), this, nullptr);
    }
};
OSDefineMetaClassAndStructors(AppleSMCClient, IOUserClient)

static bool nameTaken(const char *name) {
    const OSSymbol *s = OSSymbol::withCString(name);
    const bool taken = !s || OSMetaClass::getMetaClassWithName(s) != nullptr;
    OSSafeReleaseNULL(s);
    return taken;
}

// With the first word about the battery, from its thread.
void pong_smc_publish() {
    static bool tried;
    if (tried) return;
    tried = true;
    IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
    const bool usb = product && product->getProperty("usb-c-smc-pwr");
    OSSafeReleaseNULL(product);
    IOService *const parent = IOService::getResourceService();
    void *load = !usb && parent && !nameTaken("AppleSMC") && !nameTaken("AppleSMCClient") ? OSMetaClass::preModLoad(g_kernel_kmod_info.name) : nullptr;
    if (load) pong_smc_classes();
    bool attached = false, ok = false;
    if (load && OSMetaClass::postModLoad(load) == KERN_SUCCESS) {
        AppleSMC *svc = OSTypeAlloc(AppleSMC);
        if (svc && svc->init() && (attached = svc->attach(parent)) && svc->start(parent)) {
            svc->setProperty("IOUserClientClass", "AppleSMCClient");
            svc->registerService();
            ok = true;
        } else if (attached) {
            svc->detach(parent);
        }
        OSSafeReleaseNULL(svc);
    }
    IOLog("pong-battery: charge limit %soffered to macOS\n", ok ? "" : "not ");
}
