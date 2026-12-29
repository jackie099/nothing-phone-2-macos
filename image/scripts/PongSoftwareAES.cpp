// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from UniXNU-sheng c47c499c, package/SoftwareAesProbe.cpp.
// See LICENSE.sheng. Run once after IOKitBSDInit, on a separate thread.
#include "OriginalAESABI.h"
#include <IOKit/IOLib.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/OSKextLib.h>
#include <libkern/libkern.h>
#include <kern/thread.h>
#include <mach/clock_types.h>

#if !XNU_TARGET_OS_OSX || !__has_feature(ptrauth_calls)
#error Pong SoftwareAES requires the macOS arm64e kernel ABI
#endif

extern kmod_info_t g_kernel_kmod_info;
extern "C" void pong_aes_static_init(void) __asm__("__GLOBAL__sub_I_NativeAES.cpp");
extern "C" void pong_software_aes_probe(void);
extern "C" void pong_ethernet_probe(void);
extern "C" void pong_keystore_probe(void);
extern "C" void pong_usb_probe(void);
extern "C" void pong_gpu_auto_probe(void);
extern "C" void pong_adsp_auto_probe(void);
extern "C" void pong_vt_auto_probe(void);
extern "C" void pong_wifi_auto_probe(void);
// AppleImage4's image4_kernel_v2_complete: a native BTI/B stub from build-pong-aes.py to its address in the pinned KC.
extern "C" void image4_kernel_v2_complete(void);

namespace {
const OSMetaClass *acquireFamily()
{
    const OSReturn status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOCryptoAcceleratorFamily");
    if (status != kOSReturnSuccess && status != kOSKextReturnStartStopError) {
        IOLog("pong AES family load failed 0x%x\n", static_cast<unsigned>(status));
        return nullptr;
    }
    // Even an already loaded family must have the actual metaclass we bound.
    const OSSymbol *name = OSSymbol::withCStringNoCopy("IOAESAccelerator");
    if (!name) return nullptr;
    const OSMetaClass *aes = OSMetaClass::copyMetaClassWithName(name);
    name->release();
    if (!aes) return nullptr;
    const OSMetaClass *crypto = aes->getSuperClass();
    const char *className = crypto ? crypto->getClassName() : nullptr;
    if (aes == &IOAESAccelerator::gMetaClass && aes->getClassSize() == sizeof(IOAESAccelerator) &&
        className && !strcmp(className, "IOCryptoAccelerator") &&
        crypto->getClassSize() == sizeof(IOCryptoAccelerator) &&
        crypto->getSuperClass() == IOService::metaClass) return aes;
    aes->releaseMetaClass();
    return nullptr;
}

int publish()
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return 2;
    pong_aes_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return 3;

    OSObject *object = OSMetaClass::allocClassWithName("NativeAES");
    IOService *aes = OSDynamicCast(IOService, object);
    IOService *parent = IOService::getResourceService();
    if (!aes || !parent || !aes->init()) {
        OSSafeReleaseNULL(object);
        return 4;
    }
    if (!aes->attach(parent)) {
        aes->release();
        return 5;
    }
    // NativeAES checks the provider and its known answers before registerService().
    const bool started = aes->start(parent);
    if (!started) aes->detach(parent);
    aes->release();
    return started ? 0 : 6;
}

void worker(void *, wait_result_t)
{
    const OSMetaClass *family = acquireFamily();
    const int error = family ? publish() : 1;
    if (family) family->releaseMetaClass();
    if (error) IOLog("pong AES failed at step %d\n", error);
    else IOLog("pong AES registered IOAESAccelerator\n");
    if (!error) {
        // AppleImage4::start waited for this accelerator; once it has started, set the userspace cork flag the
        // ignition_blob sysctl waits for, as com.apple.security.Image4's start does on a Mac.
        OSDictionary *matching = IOService::serviceMatching("AppleImage4");
        IOService *image4 = matching ? IOService::waitForMatchingService(matching, 60ULL * NSEC_PER_SEC) : nullptr;
        OSSafeReleaseNULL(matching);
        if (image4) {
            image4_kernel_v2_complete();
            IOLog("pong: image4 kernel v2 complete (userspace cork set)\n");
            image4->release();
        } else {
            IOLog("pong: AppleImage4 did not start in 60 s, image4 kernel v2 complete skipped\n");
        }
    }
    thread_terminate(current_thread());
}
}

extern "C" void pong_software_aes_probe(void)
{
    static unsigned launched;
    if (__atomic_exchange_n(&launched, 1u, __ATOMIC_ACQ_REL)) return;
    // The board's other after-IOKitBSDInit probe, on its own thread (PongEthernet.cpp, build-pong-ethernet.py): en0 for
    // the TimeSync clock, with pong-eth=1|2 only.
    // The key store must be there before launchd: libaks and keybagd look for it once, early.
    pong_keystore_probe();
    pong_ethernet_probe();
    pong_usb_probe();
    // gpu-ws: A730 bring-up and AGXAccelerator before WindowServer (pong-gpu-auto=0 disables).
    pong_gpu_auto_probe();
    pong_adsp_auto_probe();
    pong_vt_auto_probe();
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else IOLog("pong AES worker creation failed\n");
    // Queue Wi-Fi last. Nothing on the boot path waits for it.
    pong_wifi_auto_probe();
}
