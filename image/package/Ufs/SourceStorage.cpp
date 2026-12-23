// board/package/Ufs/ for RO root. Reduced UniXNU-sheng 61b159b SourceStorage.cpp.
// No K60 shims, reset installation, UFS logs, benchmark, Wi-Fi or metadata scans.
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Start the source-built UFS adapter after the original storage family loads.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/OSKextLib.h>
#include <string.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void source_storage_base_init(void) __asm__("__GLOBAL__sub_I_IOBlockStorageDevice.cpp");
extern "C" void source_storage_ufs_init(void) __asm__("__GLOBAL__sub_I_NativeUfs.cpp");
#if PONG_PACKED_DATA
extern "C" void source_storage_ram_init(void) __asm__("__GLOBAL__sub_I_NativeRamBlock.cpp");
#endif
extern "C" IOService *native_ufs_source_create(void);
extern "C" bool native_source_root_policies_load(void);
// NativeUfs records how far root start got and the last soft-failure reason.
extern "C" volatile uint32_t native_ufs_root_step;
extern "C" const char *volatile native_ufs_root_failure;

extern "C" void boot_progress_poll(void) {}
static void startup_mark(const char *s) { IOLog("PONG storage %s\n",s); }
static const OSMetaClass *storageParent;
static IOService *storageDriver;
static bool attempted;

// Used only by the deferred source IOBlockStorageDevice metaclass constructor.
// The C++ class name stays unchanged for compiler-authored arm64e discriminators.
extern "C" const OSMetaClass *native_source_storage_parent(void)
{
    if (!storageParent) panic("SourceStorage: metaclass initialized before original family");
    return storageParent;
}

#if PONG_PACKED_DATA
// Resolve RamBlock's optional store imports strongly for the chained-fixup build.
// This variant has no backing store. Mode is always off, even with changed boot
// arguments. No callback can submit a command or report successful I/O.
struct NativeUfsStoreRun;
extern "C" {
extern volatile uint64_t native_ram_block_bytes;
extern unsigned long gPhysBase, gPhysSize;
unsigned native_ufs_store_mode(void) { return 0; }
int native_ufs_store_open(uint64_t, uint64_t *, const char **) { return 0; }
int native_ufs_store_read(uint64_t, uint32_t, void *) { return 0; }
int native_ufs_store_readv(const NativeUfsStoreRun *, uint32_t) { return 0; }
int native_ufs_store_write(uint64_t, uint32_t, const void *) { return 0; }
int native_ufs_store_write_cached(uint64_t, uint32_t, const void *) { return 0; }
int native_ufs_store_sync(void) { return 0; }
unsigned native_ufs_store_gpt_check(void) { return 0xff; }
}

// The loader supplies a sparse seed. Fail early on a wrong handoff or menu.
static void start_data_disk(IOService *provider)
{
    IORegistryEntry *map = IORegistryEntry::fromPath("/chosen/memory-map", gIODTPlane);
    const bool seed = map && map->getProperty("PackedRAMDisk") && !map->getProperty("RAMDisk");
    OSSafeReleaseNULL(map);
    if (!seed) panic("PONG expected only PackedRAMDisk");
    unsigned persist = 1, reset = 0;
    if (!PE_parse_boot_argn("data-persist", &persist, sizeof(persist)) || persist ||
        PE_parse_boot_argn("data-reset", &reset, sizeof(reset)))
        panic("PONG requires data-persist=0 and no data-reset");
    IOService *disk = OSDynamicCast(IOService, OSMetaClass::allocClassWithName("NativeRamBlock"));
    if (!disk) panic("SourceStorage: cannot allocate the Data disk");
    const char *step = !disk->init() ? "init" : !disk->attach(provider) ? "attach" : !disk->start(provider) ? "start" : nullptr;
    if (step) panic("SourceStorage: Data disk %s failed", step);
    printf("PONG memory base=%lx span=%lx actual=%llu Data bytes=%llu\n",
           gPhysBase, gPhysSize, (unsigned long long)max_mem_actual, (unsigned long long)native_ram_block_bytes);
    printf("SourceStorage: Data disk started\n");
}

#endif
extern "C" void native_source_storage_start(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("native-source-storage", &enabled, sizeof(enabled)) || enabled != 1 || attempted)
        return;
    attempted = true;
    startup_mark("storage-family");
    OSReturn status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOStorageFamily");
    if (status != kOSReturnSuccess)
        panic("SourceStorage: IOStorageFamily load failed %x", status);
    const OSSymbol *name = OSSymbol::withCString("IOBlockStorageDevice");
    storageParent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    if (name) name->release();
    if (!storageParent || storageParent->getClassSize() != sizeof(IOBlockStorageDevice))
        panic("SourceStorage: original base layout %u differs from source %lu",
              storageParent ? storageParent->getClassSize() : 0, sizeof(IOBlockStorageDevice));

    // Authenticate policies before registering hardware-facing classes. The
    // firmware hands off the envelope; the trusted anchor is compiled in.
    startup_mark("root-policies");
    if (!native_source_root_policies_load())
        panic("SourceStorage: root policy handoff or authentication failed");
    startup_mark("apfs-family");
    status = OSKextLoadKextWithIdentifier("com.apple.filesystems.apfs");
    if (status != kOSReturnSuccess)
        panic("SourceStorage: APFS load failed %x", status);
    startup_mark("storage-classes");
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) panic("SourceStorage: cannot begin class registration");
    source_storage_base_init();
    source_storage_ufs_init();
#if PONG_PACKED_DATA
    source_storage_ram_init();
#endif
    status = OSMetaClass::postModLoad(handle);
    if (status != kOSReturnSuccess)
        panic("SourceStorage: class registration failed %x", status);

    startup_mark("platform-provider");
    OSDictionary *matching = IOService::serviceMatching("IOPlatformExpertDevice");
    IOService *provider = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    if (!provider) panic("SourceStorage: platform root unavailable");
    startup_mark("ufs-start");
    storageDriver = native_ufs_source_create();
    if (!storageDriver) panic("SourceStorage: cannot allocate UFS service");
    const char *step = !storageDriver->init() ? "init" : !storageDriver->attach(provider) ? "attach" :
                       !storageDriver->start(provider) ? "start" : nullptr;
    if (step)
        panic("SourceStorage: UFS %s failed (root step %u: %s)", step, native_ufs_root_step,
              native_ufs_root_failure ? native_ufs_root_failure : "no reason recorded");
    printf("SourceStorage: UFS started through public IOStorageFamily interface\n");
#if PONG_PACKED_DATA
    startup_mark("data-start");
    start_data_disk(provider);
#endif
}
