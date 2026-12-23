// SPDX-License-Identifier: BSD-2-Clause-Patent
// The board's half of the software key store (NativeKeyStoreEvents.cpp): the switch, the identity, one log line per call that
// is new or changes its answer, and the start. After UniXNU-sheng's KeyStoreProbe.cpp and the Xiaomi Pad 8 Pro port.
//   pong-aks=0   no key store, as before 2026-12-22.
// The wrapping key comes from /chosen unique-chip-id. That number is private and is never printed, but it is not a secret in
// the cryptographic sense: this is NOT hardware data protection. It must stay the same, or saved items cannot be opened.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <sys/proc.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_keystore_static_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" IOService *native_keyevents_allocate(void);
extern "C" void pong_keystore_probe(void);
extern "C" bool native_aks_state_enabled(void);
extern "C" uint32_t native_aks_lock_state(void);
extern "C" void native_keyevents_open_refused(void);
extern "C" size_t native_aks_device_id(uint8_t *out, size_t capacity);
extern "C" void native_aks_opened(void);
extern "C" void native_aks_call(uint32_t selector, int32_t result);
extern "C" int native_aks_per_user_not_found(void);
extern "C" void native_aks_call_detail(uint32_t selector, uint32_t count, uint64_t first, int32_t result);

static uint8_t seen[256];   // 0 never, 1 answered, 2 refused

bool native_aks_state_enabled(void)
{
    unsigned value = 1;
    PE_parse_boot_argn("pong-aks", &value, sizeof(value));
    return value == 1;
}

uint32_t native_aks_lock_state(void) { return 0; }   // unlocked; the lock screen is loginwindow's own

// A user's own bag does not exist here: LocalAuthentication then checks the login password through OpenDirectory.
int native_aks_per_user_not_found(void) { return 1; }
void native_aks_call_detail(uint32_t, uint32_t, uint64_t, int32_t) {}

void native_keyevents_open_refused(void) { IOLog("pong-aks: open refused\n"); }

size_t native_aks_device_id(uint8_t *out, size_t capacity)
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) return 0;
    OSObject *held = chosen->copyProperty("unique-chip-id");
    OSData *id = OSDynamicCast(OSData, held);
    size_t n = 0;
    if (id && id->getLength() >= 8 && id->getLength() <= capacity) {
        const uint8_t *bytes = static_cast<const uint8_t *>(id->getBytesNoCopy());
        uint8_t any = 0;
        for (unsigned i = 0; i < id->getLength(); ++i) any |= out[i] = bytes[i];
        if (any) n = id->getLength();
    }
    OSSafeReleaseNULL(held);
    chosen->release();
    return n;
}

void native_aks_opened(void)
{
    static unsigned opened;
    if (!__atomic_exchange_n(&opened, 1u, __ATOMIC_RELAXED)) IOLog("pong-aks: first program connected\n");
}

void native_aks_call(uint32_t selector, int32_t result)
{
    const uint8_t now = result ? 2 : 1;
    if (selector < sizeof(seen) && __atomic_exchange_n(&seen[selector], now, __ATOMIC_RELAXED) == now) return;
    char name[32] = {};
    proc_selfname(name, sizeof(name));
    IOLog("pong-aks: call %u %s 0x%x by %s[%d]\n", selector, result ? "refused" : "answered", static_cast<unsigned>(result),
          name, proc_selfpid());
}

void pong_keystore_probe(void)
{
    static unsigned launched;
    if (__atomic_exchange_n(&launched, 1u, __ATOMIC_ACQ_REL)) return;
    if (!native_aks_state_enabled()) {
        IOLog("pong-aks: off\n");
        return;
    }
    uint8_t id[32];
    if (!native_aks_device_id(id, sizeof(id))) {
        IOLog("pong-aks: no identity, no key store\n");
        return;
    }
    bzero(id, sizeof(id));
    const OSSymbol *name = OSSymbol::withCStringNoCopy("AppleKeyStore");
    const bool taken = !name || OSMetaClass::getMetaClassWithName(name);
    OSSafeReleaseNULL(name);
    if (taken) {
        IOLog("pong-aks: the class exists already\n");
        return;
    }
    IOService *provider = IOService::getResourceService();
    void *handle = provider ? OSMetaClass::preModLoad(g_kernel_kmod_info.name) : nullptr;
    if (!handle) {
        IOLog("pong-aks: cannot register\n");
        return;
    }
    pong_keystore_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) {
        IOLog("pong-aks: cannot register the classes\n");
        return;
    }
    IOService *service = native_keyevents_allocate();
    const bool ready = service && service->init();
    const bool attached = ready && service->attach(provider);
    const bool started = attached && service->start(provider);
    if (attached && !started) service->detach(provider);
    OSSafeReleaseNULL(service);
    IOLog("pong-aks: %s\n", started ? "key store ready (software, unlocked)" : "start failed");
}
