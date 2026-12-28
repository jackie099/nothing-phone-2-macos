// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong: publish the firmware GOP scanout (1080x2412, [0xb8000000, 0xbab00000), dts/pong.dts splash_region) as UniXNU
// GopFramebuffer's NativeLegacyDisplay, a subclass of the original IOMobileFramebufferLegacy (scripts/build-pong-display.py).
//
// Adapted from UniXNU-sheng c47c499c package/LegacyDisplayProbe.cpp and its generated LegacyDisplaySupport27.cpp (see
// scripts/LICENSE.sheng). Removed: every sheng board probe, the IOKit busy reporter, boot-progress coupling, the client
// vtable interposition (inactive under ptrauth) and the iPadOS 17 raw-offset retirement reads (wrong for the macOS
// layout). Pong's own: the framebuffer checks against the reservation, the console handoff that keeps the RAM log,
// and bounded "pong-display:" log lines (first 16 events of a kind, then powers
// of two; only two timed summaries, so the 75 s quiet check still sees a hang).
//
// Boot order: bsd_init (after vfsinit) -> offline-mobile-graphics-load=1 loads IOMobileGraphicsFamily ->
// offline-legacy-register=1 -> native_legacy_display_probe() registers the class and allocates/inits the display;
// bsd_autoconf -> IOKitBSDInit() -> native_legacy_display_late_probe() loads IOSurface, makes the GOP nub and starts it.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include "PongMode.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *, void *, OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *), native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *), native_legacy_surface_planes(OSObject *);
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" void vc_progress_set(boolean_t enable, uint32_t vc_delay);
// osfmk/console/serial_console.c and serial_general.c, osfmk/vm/pmap.h (kernel-internal, linked statically).
extern "C" int disableConsoleOutput;
extern "C" boolean_t console_is_serial(void);
extern "C" boolean_t pmap_valid_page(ppnum_t pn);
extern "C" unsigned int pmap_cache_attributes(ppnum_t pn);

namespace {
// The firmware scanout as dts/pong.dts reserves it (splash_region, no-map) and DarwinBoot hands it over.
constexpr uint64_t kFbBase = 0xb8000000ULL, kFbEnd = 0xbab00000ULL;
constexpr uint32_t kFbWidth = PongMode::PanelW, kFbHeight = PongMode::PanelH;
// Nothing Phone (2): 6.7 inch, 1080 x 2412 -> 394 dots per inch (the driver turns it into the panel's size in mm), 197 on the
// 540 x 1206 raster. WindowServer picks its default mode by that size (SkyLight 26C5035r, GenerateModeListForDisplay): a panel
// up to 6.5 inches wide counts as 72 pixels per inch, which makes the sharp raster a 1080 x 2412 point desktop at 1x. Above
// that it halves the density when the half is nearer to 110 per inch: 150 dpi = 18 cm = 7.09 inch -> 152 -> 76 per inch, the
// 540 x 1206 point mode at 2x. 17 and 18 cm do it, 16 and 19 cm do not.
uint32_t dotsPerInch() { return PongMode::zoom() == 1 ? 150 : 197; }

IOService *pendingDisplay, *activeDisplay;
IORegistryEntry *unitScaleChosen;
bool unitScaleAdded, unitRotationAdded;

uint32_t bump(volatile uint32_t *counter) {return __atomic_add_fetch(counter, 1u, __ATOMIC_RELAXED);}
// First 16 events of a kind, then the 32nd, 64th, ...: bounded output, no heartbeat.
bool loud(uint32_t n) {return n <= 16 || !(n & (n - 1));}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}

void finishUnitScalePolicy(bool keep) {
    if (unitScaleChosen && !keep) {
        if (unitScaleAdded) unitScaleChosen->removeProperty("display-scale");
        if (unitRotationAdded) unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen); unitScaleAdded = false; unitRotationAdded = false;
}
bool publishOrMatchWord(IORegistryEntry *entry, const char *key, uint32_t value, bool &added) {
    if (OSObject *previous = entry->getProperty(key)) {
        OSData *data = OSDynamicCast(OSData, previous); uint32_t word = 0;
        if (!data || data->getLength() != sizeof(word)) return false;
        memcpy(&word, data->getBytesNoCopy(), sizeof(word)); return word == value;
    }
    OSData *data = OSData::withBytes(&value, sizeof(value));
    bool result = data && entry->setProperty(key, data); OSSafeReleaseNULL(data); added = result; return result;
}
}  // namespace

extern "C" {
unsigned pong_display_now_ms(void) { return (unsigned)nowMs(); }
unsigned pong_display_blit_us;
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status = -1;
volatile uint32_t native_legacy_init_result, native_legacy_start_result, native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match, native_legacy_object_size, native_legacy_released;
volatile uint64_t native_legacy_object, native_legacy_nub;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object, native_legacy_guard_caller;
volatile int native_legacy_surface_status = -1;
volatile uint32_t native_legacy_surface_found, native_legacy_dt_attached;
volatile uint64_t native_legacy_gop_virtual, native_legacy_gop_physical, native_legacy_gop_bytes;
volatile int native_legacy_unit_scale_status = -1;
volatile uint32_t native_legacy_console_reason;   // 0 valid, else the first failed check (pongConsole)
// Event counters: validated (accepted, rejected), transfers (ok, failed), copies, retirements, swap stages 0/1/2,
// client opens, PM events, frames, vsync events, GPU fallbacks, registrations.
volatile uint32_t pong_display_accepted, pong_display_rejected, pong_display_transfers, pong_display_transfer_failures;
volatile uint32_t pong_display_copies, pong_display_retired, pong_display_stage[3], pong_display_clients;
volatile uint32_t pong_display_pm, pong_display_frames, pong_display_vsync[6], pong_display_gpu_fallbacks;
volatile uint32_t pong_display_registrations, pong_display_surfaces_rejected;
volatile uint64_t pong_display_copy_ticks_max, pong_display_copy_ticks_sum, pong_display_copy_us_max;
// The first user client (pid, process name, time) and the first accepted swap (time).
volatile int pong_display_first_pid = -1;
char pong_display_first_name[20];
volatile uint64_t pong_display_first_client_ms, pong_display_first_accept_ms;
// Console handoff: calls, disableConsoleOutput before / after gc_pause / restored, console_is_serial().
volatile int pong_display_handoff[5];
static uint32_t modeWidth, modeHeight, modeDepth, modeStride, modeScale;
static char modeUUID[40] = "(none)";

// The text console stops drawing; console output keeps flowing to _cnputc. The driver calls this from its first
// accepted swap (handOffConsole, build-copy substitution in build-pong-display.py).
// gc_pause(TRUE) (video_console.c) clears gc_enabled and sets disableConsoleOutput = !console_is_serial() under
// VCPUTC_LOCK. Pong has no UART, so the flag goes to 1, and console_write(), _cnputs() and console_write_unbuffered()
// would then return before _cnputc -> pong_ramlog_putc: the RAM log, its line records and the quiet watchdog's view of
// console activity would end. Restoring the saved value keeps that path; gc_enabled stays FALSE (vcputc_options
// re-tests it under the lock), so nothing more is drawn. Expected on an acquired, non-serial console: 0 -> 1 -> 0. A saved
// 1 (vc-text=0, graphics mode) stays 1; then only pong-ramlog-graphics.patch (main board) keeps the RAM log.
// PE_initialize_console also kprintf()s and may switch the console index to serial (only if a serial console exists);
// characters printed by another CPU in the few instructions between the pause and the restore can be lost.
void pong_display_console_handoff(void) {
    const int calls = __atomic_add_fetch(&pong_display_handoff[0], 1, __ATOMIC_ACQ_REL);
    if (calls != 1) return;
    const int before = disableConsoleOutput;
    pong_display_handoff[4] = console_is_serial();
    vc_progress_set(FALSE, 0);
    PE_initialize_console(nullptr, kPEDisableScreen);
    const int paused = disableConsoleOutput;
    disableConsoleOutput = before;
    pong_display_handoff[1] = before; pong_display_handoff[2] = paused; pong_display_handoff[3] = disableConsoleOutput;
    IOLog("pong-display: console handed off at %llu ms (serial console %d; disableConsoleOutput %d, %d after the pause, "
          "restored %d)\n", nowMs(), pong_display_handoff[4], before, paused, disableConsoleOutput);
}

// PE_current_console against the reservation (dts/pong.dts splash_region, no-map). The display maps exactly
// rowBytes * height from the console base with kIOMapInhibitCache, the same Device type the console's own mapping has on
// this target (video_console.c: VM_WIMG_IO without HAS_UCNORMAL_MEM/APPLEVIRTUALPLATFORM), so no mixed-type alias.
static bool pongConsole(PE_Video &video, const char *where) {
    unsigned reason = 0;
    if (PE_current_console(&video)) reason = 1;
    const uint64_t base = video.v_baseAddr, row = video.v_rowBytes;
    const uint64_t maxRow = (kFbEnd - kFbBase) / kFbHeight;
    const bool rowOk = row >= uint64_t(kFbWidth) * 4 && row <= maxRow && !(row % 8);
    const uint64_t bytes = rowOk ? row * kFbHeight : 0, rounded = (bytes + PAGE_SIZE - 1) & ~uint64_t(PAGE_SIZE - 1);
    if (!reason && base != kFbBase) reason = 2;
    if (!reason && (video.v_width != kFbWidth || video.v_height != kFbHeight)) reason = 3;
    if (!reason && (video.v_depth != 32 || video.v_rotate)) reason = 4;
    if (!reason && !rowOk) reason = 5;
    if (!reason && (base + rounded > kFbEnd || (video.v_length && (video.v_length < bytes || base + video.v_length > kFbEnd)))) reason = 6;
    if (!reason && video.v_offset) reason = 7;
    if (!reason && video.v_display != 1) reason = 8;
    // A Device mapping of pages XNU manages would alias a cacheable kernel mapping of RAM it may hand out: every page of
    // the mapping must be outside the managed span (pmap_valid_page: pa_valid and not an excluded range).
    unsigned managed = 0, pages = 0, wimgFirst = 0, wimgLast = 0;
    if (!reason) {
        for (uint64_t pa = base; pa < base + rounded; pa += PAGE_SIZE, ++pages)
            if (pmap_valid_page(ppnum_t(atop_64(pa)))) ++managed;
        wimgFirst = pmap_cache_attributes(ppnum_t(atop_64(base)));
        wimgLast = pmap_cache_attributes(ppnum_t(atop_64(base + rounded - 1)));
        if (managed) reason = 9;
    }
    char format[33] = {};
    memcpy(format, video.v_pixelFormat, sizeof(format) - 1);
    for (char &c : format) if (c && (c < 32 || c > 126)) c = '?';
    native_legacy_console_reason = reason;
    IOLog("pong-display: console at %s: base 0x%llx %lux%lu depth %lu rowBytes %llu bytes %llu end 0x%llx (limit 0x%llx) "
          "offset %lu length %lu display %lu rotate %u scale %u format '%s' pages %u managed %u wimg 0x%x/0x%x: %s (%u)\n",
          where, base, video.v_width, video.v_height, video.v_depth, row, bytes, base + rounded, kFbEnd, video.v_offset,
          video.v_length, video.v_display, video.v_rotate, video.v_scale, format, pages, managed, wimgFirst, wimgLast,
          reason ? "REFUSED" : "valid", reason);
    return !reason;
}

__attribute__((noinline)) void native_legacy_display_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
    if (native_legacy_stage == 10) return;
    IOLog("pong-display: not published: stage %u meta %d init %u console %u surface %d/%u probe %u start %u dt %u scale %d\n",
          native_legacy_stage, native_legacy_meta_status, native_legacy_init_result, native_legacy_console_reason,
          native_legacy_surface_status, native_legacy_surface_found, native_legacy_probe_match, native_legacy_start_result,
          native_legacy_dt_attached, native_legacy_unit_scale_status);
}

// ---- Observers the driver calls (NativeLegacyDisplay.cpp externs) ----
__attribute__((noreturn, noinline)) void native_legacy_backend_guard(unsigned slot, void *object, void *caller) {
    native_legacy_guard_slot = slot; native_legacy_guard_object = (uintptr_t)object; native_legacy_guard_caller = (uintptr_t)caller;
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u accepted=%u rejected=%u transfers=%u/%u retired=%u",
          slot, (uint64_t)(uintptr_t)caller, native_legacy_stage, pong_display_accepted, pong_display_rejected,
          pong_display_transfers, pong_display_transfer_failures, pong_display_retired);
}
bool native_legacy_gop_mapping_observed(IOService *object, IOMemoryMap *mapping, uint32_t width, uint32_t height) {
    if ((uintptr_t)object != native_legacy_object) panic("NativeLegacyDisplay: wrong mapping owner");
    native_legacy_gop_virtual = mapping->getVirtualAddress(); native_legacy_gop_physical = mapping->getPhysicalAddress();
    native_legacy_gop_bytes = mapping->getLength();
    const bool inside = native_legacy_gop_physical == kFbBase && native_legacy_gop_bytes &&
                        native_legacy_gop_physical + native_legacy_gop_bytes <= kFbEnd && PongMode::logical(width, height);
    IOLog("pong-display: mode %ux%u mapped phys 0x%llx bytes %llu virt 0x%llx (inhibit cache): %s\n", width, height,
          native_legacy_gop_physical, native_legacy_gop_bytes, native_legacy_gop_virtual, inside ? "inside the reservation" : "REFUSED");
    if (!inside) return false;
    unsigned scale = 0; PE_parse_boot_argn("offline-legacy-unit-scale", &scale, sizeof(scale));
    if (scale != 1) return false;
    native_legacy_unit_scale_status = 1;
    unsigned phase = 0; PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    PE_Video video = {};
    // 540 x 1206 points on either raster. The boot console and the mapped range stay full size.
    if (phase != 4 || unitScaleChosen || PE_current_console(&video) || video.v_width != kFbWidth ||
        video.v_height != kFbHeight || video.v_rotate || mapping->getPhysicalAddress() != video.v_baseAddr ||
        mapping->getLength() != video.v_rowBytes * kFbHeight) return false;
    IOLog("pong-display2: render %ux%u -> GOP %ux%u row %lu zoom %u dpi %u\n",
          width, height, kFbWidth, kFbHeight, video.v_rowBytes, PongMode::zoom(), dotsPerInch());
    scale = PongMode::scale(); // the boot argument only turns the policy on
    modeWidth = width; modeHeight = height; modeScale = scale;
    modeDepth = (uint32_t)video.v_depth; modeStride = (uint32_t)video.v_rowBytes;
    unitScaleChosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!unitScaleChosen || !publishOrMatchWord(unitScaleChosen, "display-scale", scale, unitScaleAdded) ||
        !publishOrMatchWord(unitScaleChosen, "display-rotation", video.v_rotate, unitRotationAdded)) {
        finishUnitScalePolicy(false); return false;
    }
    native_legacy_unit_scale_status = 0;
    IOLog("pong-display: /chosen display-scale %u display-rotation %u\n", scale, (unsigned)video.v_rotate);
    return true;
}
void native_legacy_registration_observed(IOService *display) {
    const uint32_t n = bump(&pong_display_registrations);
    const OSString *uuid = OSDynamicCast(OSString, display->getProperty("IOMFBUUID"));
    if (uuid && n == 1) strlcpy(modeUUID, uuid->getCStringNoCopy(), sizeof(modeUUID));
    IOLog("pong-display: registered %s (%u) IOMFBUUID %s\n", display->getMetaClass()->getClassName(), n,
          uuid ? uuid->getCStringNoCopy() : "(none)");
}
void native_legacy_swap_stage(unsigned stage) {if (stage < 3) bump(&pong_display_stage[stage]);}
// newUserClient runs in the opening task's thread: enter and observe pair up (the family serializes opens).
static int clientPid; static uint32_t clientType;
// Retain WindowServer's results even when a helper opened first and the early log wrapped.
static volatile uint32_t wsAttempts, wsOpens, wsLastStatus;
static volatile int wsFirstOpenPid;
static volatile uint64_t wsFirstOpenMs;
void native_legacy_client_enter(task_t task, uint32_t type) {
    clientType = type; clientPid = task ? proc_pid((proc_t)get_bsdtask_info(task)) : 0;
}
void native_legacy_client_observed(IOReturn status, IOUserClient *client) {
    const uint32_t n = bump(&pong_display_clients);
    char name[20] = {};
    if (clientPid > 0) proc_name(clientPid, name, sizeof(name));
    if (!strcmp(name, "WindowServer")) {
        bump(&wsAttempts);
        wsLastStatus = status;
        if (status == kIOReturnSuccess && client && bump(&wsOpens) == 1) {
            wsFirstOpenPid = clientPid;
            wsFirstOpenMs = nowMs();
        }
    }
    if (n == 1) {
        pong_display_first_pid = clientPid; memcpy(pong_display_first_name, name, sizeof(name)); pong_display_first_client_ms = nowMs();
    }
    if (loud(n))
        IOLog("pong-display: user client %u: pid %d '%s' type %u status 0x%x %s at %llu ms\n", n, clientPid, name, clientType, status,
              client ? client->getMetaClass()->getClassName() : "-", nowMs());
}
void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long ordinal) {
    if (loud(bump(&pong_display_pm))) IOLog("pong-display: power stage %u status 0x%x state %lu\n", stage, status, ordinal);
}
void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny, uint64_t maxx, uint64_t maxy) {
    const uint32_t n = bump(&pong_display_frames);
    if (loud(n)) IOLog("pong-display: frame %u kind %u: %llu lit pixels in (%llu,%llu)-(%llu,%llu)\n", n, kind, count, minx, miny, maxx, maxy);
}
void native_legacy_frame_colors_observed(const uint32_t *colors, const uint64_t *counts, uint64_t other) {
    if (pong_display_frames <= 4 && colors && counts)
        IOLog("pong-display: frame colors %08x:%llu %08x:%llu %08x:%llu %08x:%llu other %llu\n", colors[0], counts[0], colors[1],
              counts[1], colors[2], counts[2], colors[3], counts[3], other);
}
// Attribute at validation, never by the later copy worker's task. Keep only
// request identities, never dereference them. The driver queues up to eight.
extern int pong_metal_pid;
static struct { const void *request; int pid; bool blank; } wsTags[16];
static unsigned wsCursor;
// The timing observer consumes surface tags. A fill has no timing callback.
int pong_fbsnap_tag(const void *request, bool blank) {
    for (auto &tag : wsTags) {
        if (!request || tag.request != request || tag.blank != blank) continue;
        int pid = tag.pid;
        if (blank) tag = {};
        return pid;
    }
    return 0;
}
static volatile uint32_t wsAccepted, wsRejected, wsBlank, wsCopies, wsChanges, wsFormat, refusedFormat;
static volatile int wsLastSwapPid, wsLastCopyPid, lastValidator;
static volatile uint64_t wsFirstCopy, wsLastCopy;
extern uint32_t pong_metal_page(uint64_t, uint32_t);
static uint64_t firstCpuAt, firstCpuBytes, firstCpuStride;
static uint32_t firstCpuSrc, firstCpuGop, firstCpuFormat;
static uint32_t priorSample;
static bool haveSample;
void native_legacy_swap_validation_observed(bool accepted, unsigned reason, const void *request, const void *surface) {
    const int pid = proc_selfpid();
    lastValidator = pid;
    for (auto &tag : wsTags) if (tag.request == request) tag = {};
    if (pid > 0 && pid == __atomic_load_n(&pong_metal_pid, __ATOMIC_ACQUIRE)) {
        wsLastSwapPid = pid;
        bump(accepted ? &wsAccepted : &wsRejected);
        if (accepted && reason == 5) bump(&wsBlank);
        if (accepted && (surface || reason == 5)) wsTags[wsCursor++ % 16] = {request, pid, reason == 5};
    }
    if (accepted) {
        native_legacy_swap_stage(0);
    }
    const uint32_t n = bump(accepted ? &pong_display_accepted : &pong_display_rejected);
    if (accepted && n == 1) pong_display_first_accept_ms = nowMs();
    if (loud(n))
        IOLog("pong-display: swap %s %u reason %u request %p surface %p at %llu ms\n", accepted ? "accepted" : "REJECTED", n,
              reason, request, surface, nowMs());
}
void native_legacy_surface_rejected(uint64_t width, uint64_t height, uint32_t format, uint32_t planes, uint64_t stride,
                                    uint64_t allocation, uint64_t bytes) {
    if (!pong_display_surfaces_rejected) refusedFormat = format;
    if (loud(bump(&pong_display_surfaces_rejected)))
        IOLog("pong-display: surface refused: %llux%llu format %08x planes %u stride %llu allocation %llu descriptor %llu\n",
              width, height, format, planes, stride, allocation, bytes);
}
// No competing scanout writer after console handoff.
bool native_legacy_prepare_scanout(void) {return true;}
void native_legacy_transfer_observed(IOReturn status, const void *request, uint64_t bytes) {
    if (status == kIOReturnSuccess) native_legacy_swap_stage(2);
    const uint32_t n = bump(status == kIOReturnSuccess ? &pong_display_transfers : &pong_display_transfer_failures);
    if (loud(n) || status != kIOReturnSuccess)
        IOLog("pong-display: transfer %s %u status 0x%x request %p bytes %llu (accepted %u retired %u)\n",
              status == kIOReturnSuccess ? "done" : "FAILED", n, status, request, bytes, pong_display_accepted, pong_display_retired);
}
// Sparse 16x16 sample within the validated source rectangle, after dsb and
// before release. Only record the number of changes, never pixels or hashes.
static void observePixels(const void *base, uint64_t size, uint64_t stride, const uint32_t *rect, uint32_t bpp) {
    if (!base || !rect[2] || !rect[3] || (bpp != 4 && bpp != 8) || !stride ||
        uint64_t(rect[0]) + rect[2] > stride / bpp || uint64_t(rect[1]) + rect[3] > size / stride) return;
    uint32_t sample = 2166136261u;
    for (unsigned y = 1; y < 32; y += 2) {
        uint64_t row = (rect[1] + uint64_t(rect[3]) * y / 32) * stride;
        for (unsigned x = 1; x < 32; x += 2) {
            uint64_t col = (rect[0] + uint64_t(rect[2]) * x / 32) * bpp;
            const auto p = static_cast<const uint8_t *>(base) + row + col;
            for (unsigned i = 0; i < bpp; ++i) sample = (sample ^ p[i]) * 16777619u;
        }
    }
    if (haveSample && sample != priorSample) bump(&wsChanges);
    priorSample = sample;
    haveSample = true;
}
void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes, const void *request, const void *base,
                                        uint64_t size, uint64_t stride, const uint32_t *rect, uint32_t bpp, uint32_t format) {
    for (auto &tag : wsTags) if (request && tag.request == request) {
        wsLastCopyPid = tag.pid;
        tag = {};
        wsLastCopy = nowMs();
        if (bump(&wsCopies) == 1) wsFirstCopy = wsLastCopy;
        wsFormat = format;
        observePixels(base, size, stride, rect, bpp);
        break;
    }
    const uint32_t n = bump(&pong_display_copies);
    if (n == 1) {
        firstCpuBytes = bytes;
        firstCpuStride = stride;
        firstCpuFormat = format;
        firstCpuSrc = pong_metal_page((uint64_t)(uintptr_t)base, 1);
        firstCpuGop = pong_metal_page(native_legacy_gop_virtual, 1);
        __atomic_store_n(&firstCpuAt, nowMs(), __ATOMIC_RELEASE);
    }
    pong_display_copy_ticks_sum = pong_display_copy_ticks_sum + ticks;
    if (ticks > pong_display_copy_ticks_max) pong_display_copy_ticks_max = ticks;
    // The driver times the copy with cntpct_el0; its frequency register converts.
    uint64_t frequency; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (frequency) __atomic_fetch_add(&pong_display_blit_us, (unsigned)(ticks * 1000000 / frequency), __ATOMIC_RELAXED);
    pong_display_copy_us_max = frequency ? pong_display_copy_ticks_max * 1000000 / frequency : 0;
    if (loud(n))
        IOLog("pong-display: copy %u: %llu bytes in %llu us (max %llu us)\n", n, bytes, frequency ? ticks * 1000000 / frequency : 0,
              pong_display_copy_us_max);
}
// Called by the RAM-log timer too, including on an early probe reset.
void pong_metal_display_summary(void (*note)(const char *)) {
    char line[240];
    const uint64_t at = __atomic_load_n(&firstCpuAt, __ATOMIC_ACQUIRE);
    if (at) {
        snprintf(line, sizeof(line), "pong-metal: first CPU t=%llu bytes=%llu stride=%llu fmt=%08x src=%03x gop=%03x\n",
                 at, firstCpuBytes, firstCpuStride, firstCpuFormat, firstCpuSrc, firstCpuGop);
        note(line);
    }
    snprintf(line, sizeof(line), "pong-metal: WS swaps pid=%d ok=%u reject=%u blank=%u CPU pid=%d copies=%u "
             "first=%llu last=%llu changes=%u fmt=%08x\n", wsLastSwapPid, wsAccepted, wsRejected, wsBlank,
             wsLastCopyPid, wsCopies, wsFirstCopy, wsLastCopy, wsChanges, wsFormat);
    note(line);
    snprintf(line, sizeof(line), "pong-metal: all validator=%d ok=%u reject=%u refused=%u firstfmt=%08x "
             "copies=%u transfers=%u failed=%u retired=%u\n", lastValidator,
             pong_display_accepted, pong_display_rejected, pong_display_surfaces_rejected, refusedFormat,
             pong_display_copies, pong_display_transfers, pong_display_transfer_failures, pong_display_retired);
    note(line);
}
void native_legacy_retirement_observed(IOService *) {
    const uint32_t n = bump(&pong_display_retired);
    if (loud(n)) IOLog("pong-display: retired %u (accepted %u transfers %u failed %u)\n", n, pong_display_accepted,
                       pong_display_transfers, pong_display_transfer_failures);
}
// No GPU copy client on pong: a frame is flipped (PongDpu.h) or copied by the CPU.
bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t) {return false;}
void native_legacy_gpu_fallback_observed(int) {bump(&pong_display_gpu_fallbacks);}
void native_legacy_vsync_observed(unsigned event, unsigned) {if (event < 6) bump(&pong_display_vsync[event]);}

// ---- The default surface (sheng's generated LegacyDisplaySupport27.cpp, macOS IOSurface getters bound by the fixture) ----
uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory = native_legacy_surface_descriptor(surface); return memory ? memory->getLength() : 0;
}
OSObject *native_legacy_default_surface_create(OSObject *root, uint32_t width, uint32_t height) {
    if (!root || !width || !height || width > 16384 || height > 16384) return nullptr;
    const uint64_t stride = (uint64_t(width) * 4 + 127) & ~uint64_t(127);
    const uint64_t bytes = (stride * height + 16383) & ~uint64_t(16383);
    OSDictionary *properties = OSDictionary::withCapacity(6);
    if (!properties) return nullptr;
    const char *keys[] = {"IOSurfaceWidth", "IOSurfaceHeight", "IOSurfaceBytesPerRow", "IOSurfaceBytesPerElement",
                          "IOSurfacePixelFormat", "IOSurfaceAllocSize"};
    const uint64_t values[] = {width, height, stride, 4, 0x42475241, bytes};
    bool valid = true;
    for (unsigned i = 0; i < 6 && valid; ++i) {
        OSNumber *number = OSNumber::withNumber(values[i], 64);
        valid = number && properties->setObject(keys[i], number);
        OSSafeReleaseNULL(number);
    }
    OSObject *surface = valid ? native_legacy_surface_create(root, nullptr, properties) : nullptr;
    properties->release();
    if (!surface) {IOLog("pong-display: default surface factory failed\n"); return nullptr;}
    const IOReturn status = native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory = native_legacy_surface_descriptor(surface);
    valid = status == kIOReturnSuccess && memory && memory->getLength() >= bytes && native_legacy_surface_width(surface) == width &&
            native_legacy_surface_height(surface) == height && native_legacy_surface_stride(surface) == stride &&
            native_legacy_surface_format(surface) == 0x42475241 && native_legacy_surface_planes(surface) == 0;
    IOLog("pong-display: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\n", surface, status, valid,
          width, height, stride, bytes);
    if (!valid) {surface->release(); return nullptr;}
    return surface;
}

// ---- Registration (bsd_init, after vfsinit) ----
void native_legacy_display_probe(void) {
    // Reached from the registration path and, with offline-mobile-graphics-client=1, again from the client instrument:
    // the class constructors run once.
    if (native_legacy_stage) return;
    native_legacy_stage = 1;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {native_legacy_display_checkpoint(); return;}
    native_legacy_display_static_init();
    native_legacy_meta_status = OSMetaClass::postModLoad(handle);
    if (native_legacy_meta_status) {native_legacy_display_checkpoint(); return;}
    native_legacy_stage = 2;
    PE_Video video = {};
    if (!pongConsole(video, "register")) {native_legacy_display_checkpoint(); return;}
    IOService *display = native_legacy_display_allocate(); native_legacy_object = (uintptr_t)display;
    if (!display) {native_legacy_display_checkpoint(); return;}
    native_legacy_object_size = display->getMetaClass()->getClassSize();
    native_legacy_parent_match = display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") &&
                                 display->metaCast("IOService");
    native_legacy_stage = 3; native_legacy_init_result = display->init();
    IOLog("pong-display: class registered, object size %u, parents %u, init %u\n", native_legacy_object_size,
          native_legacy_parent_match, native_legacy_init_result);
    unsigned phase = 1; PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    if (native_legacy_init_result && phase == 4) {
        // IOSurface matches the IOBSD resource that bsd_autoconf publishes: keep the object until then.
        pendingDisplay = display; return;
    }
    native_legacy_stage = 7; display->release(); native_legacy_released = 1; native_legacy_stage = 8;
    native_legacy_display_checkpoint();
}

}  // extern "C"

namespace {
// Two one-shot summaries next to pong-bootcount's (300 s and 590 s): the display's early lines can wrap out of the RAM
// log, these survive in its tail. Not periodic: at 297 s and 587 s of uptime.
thread_call_t summaryCall;
void summary(thread_call_param_t, thread_call_param_t) {
    const uint64_t t = nowMs();
    IOLog("pong-display: summary at %llu ms: stage %u console %u handoff %d/%d/%d/%d\n",
          t, native_legacy_stage, native_legacy_console_reason, pong_display_handoff[0], pong_display_handoff[1],
          pong_display_handoff[2], pong_display_handoff[3]);
    IOLog("pong-display: summary mode %ux%ux%u GOP stride %u scale %u IOMFBUUID %s at %llu ms\n",
          modeWidth, modeHeight, modeDepth, modeStride, modeScale, modeUUID, t);
    IOLog("pong-display: summary clients %u first pid %d '%s' at %llu ms swaps accepted %u rejected %u refused %u first %llu ms\n",
          pong_display_clients, pong_display_first_pid, pong_display_first_name, pong_display_first_client_ms,
          pong_display_accepted, pong_display_rejected, pong_display_surfaces_rejected, pong_display_first_accept_ms);
    IOLog("pong-display: summary WS attempts %u opens %u first pid %d at %llu ms last status 0x%x\n",
          wsAttempts, wsOpens, wsFirstOpenPid, wsFirstOpenMs, wsLastStatus);
    IOLog("pong-display: summary transfers %u failed %u copies %u max %llu us retired %u pm %u frames %u\n",
          pong_display_transfers, pong_display_transfer_failures, pong_display_copies, pong_display_copy_us_max,
          pong_display_retired, pong_display_pm, pong_display_frames);
    uint64_t next = 0;
    nanoseconds_to_absolutetime(587ULL * NSEC_PER_SEC, &next);
    if (mach_absolute_time() < next) thread_call_enter_delayed(summaryCall, next);
}
void scheduleSummaries() {
    uint64_t first = 0;
    nanoseconds_to_absolutetime(297ULL * NSEC_PER_SEC, &first);
    summaryCall = thread_call_allocate(summary, nullptr);
    if (summaryCall && mach_absolute_time() < first) thread_call_enter_delayed(summaryCall, first);
}
}  // namespace

extern "C" {
// ---- Publication (bsd_autoconf, after IOKitBSDInit) ----
void native_legacy_display_late_probe(void) {
    scheduleSummaries();
    IOService *display = pendingDisplay;
    if (!display) {native_legacy_display_checkpoint(); return;}
    pendingDisplay = nullptr;
    native_legacy_surface_status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    // macOS leaves the IOSurface root unnamed, so its name is its class (IOSurfaceRoot); iOS names it IOCoreSurfaceRoot.
    OSDictionary *matching = OSDictionary::withCapacity(1);
    {
        const OSObject *names[] = {OSString::withCString("IOCoreSurfaceRoot"), OSString::withCString("IOSurfaceRoot")};
        OSArray *list = names[0] && names[1] ? OSArray::withObjects(names, 2) : nullptr;
        if (!matching || !list || !matching->setObject(gIONameMatchKey, list)) OSSafeReleaseNULL(matching);
        OSSafeReleaseNULL(list);
        for (const OSObject *name : names) if (name) name->release();
    }
    const uint64_t began = nowMs();
    IOService *surface = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    native_legacy_surface_found = surface != nullptr; OSSafeReleaseNULL(surface); OSSafeReleaseNULL(matching);
    IOLog("pong-display: IOSurface load %d, root %s after %llu ms\n", native_legacy_surface_status,
          native_legacy_surface_found ? "found" : "MISSING", nowMs() - began);
    PE_Video video = {};
    if (!native_legacy_surface_status && native_legacy_surface_found && pongConsole(video, "publish")) {
        // A plain service carrying the firmware framebuffer as its device memory; no compatible, timing or vendor registers.
        native_legacy_stage = 4; IOService *nub = new IOService;
        native_legacy_nub = (uintptr_t)nub;
        bool nubAttached = false, nubStarted = false, attached = false, started = false, dtAttached = false;
        IORegistryEntry *displayTreeParent = nullptr;
        IOService *parent = IOService::getResourceService();
        IODeviceMemory *memory = IODeviceMemory::withRange(video.v_baseAddr, video.v_rowBytes * video.v_height);
        OSArray *ranges = OSArray::withCapacity(1);
        if (nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory); nub->setDeviceMemory(ranges); nub->setName("NativeGOPFramebuffer");
            const uint32_t dpi = dotsPerInch();
            if (OSData *pitch = OSData::withBytes(&dpi, sizeof(dpi))) {nub->setProperty("dot-pitch", pitch); pitch->release();}
            nubAttached = nub->attach(parent); if (nubAttached) nubStarted = nub->start(parent);
            if (nubStarted) {
                // Phase 4: the display subsystem node the original family enumerates, under /arm-io.
                displayTreeParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
                const char type[] = "display-subsystem"; OSData *data = OSData::withBytes(type, sizeof(type));
                if (displayTreeParent && data && nub->setProperty("device_type", data)) {
                    nub->setName("gop-display", gIODTPlane); dtAttached = nub->attachToParent(displayTreeParent, gIODTPlane);
                }
                OSSafeReleaseNULL(data); native_legacy_dt_attached = dtAttached;
                SInt32 score = 0;
                native_legacy_probe_match = dtAttached && display->probe(nub, &score) == display;
                if (native_legacy_probe_match) attached = display->attach(nub);
                if (attached) {native_legacy_stage = 5; started = display->start(nub); native_legacy_start_result = started;}
                if (started) {
                    activeDisplay = display; native_legacy_stage = 10;
                    finishUnitScalePolicy(true);
                    OSSafeReleaseNULL(displayTreeParent);
                    IOLog("pong-display: published %s on %s at %llu ms\n", display->getName(), nub->getName(), nowMs());
                    return;
                }
            }
        }
        native_legacy_stage = 6; finishUnitScalePolicy(false);
        if (started) display->stop(nub);
        if (attached) display->detach(nub);
        if (dtAttached) nub->detachFromParent(displayTreeParent, gIODTPlane);
        if (nubStarted) nub->stop(parent);
        if (nubAttached) nub->detach(parent);
        OSSafeReleaseNULL(ranges); OSSafeReleaseNULL(memory); OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    native_legacy_stage = 7; display->release(); native_legacy_released = 1; native_legacy_stage = 8;
    native_legacy_display_checkpoint();
}
}  // extern "C"
