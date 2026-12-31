#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Board-local 26C5035r display archive: UniXNU GopFramebuffer's NativeLegacyDisplay bound to the original
IOMobileFramebufferLegacy of this kernel collection, plus pong's probe. Invoke through kernel.archives.

Adapted from UniXNU-sheng c47c499c, scripts/build-gop-legacy-display-27.py (the display part only); the adjacent
fixture legacy-display-26C5035r.json is from the same revision (see LICENSE.sheng). Output is the archive and report
build-xnu-4k-baseline.sh links with CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y: build/native-legacy-display/
libNativeLegacyDisplay.late.a and build-report.json (archive sha256 and every source's sha256, relative to the tree).

NativeGOPPresenter.cpp is not built: it serves only fb-gpu=1 (a GPU copy client) and offline-legacy-phase=3.
"""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess

from kernel_target import TRIPLE, check_object

HERE = Path(__file__).resolve().parent
TREE = HERE.parent
OUT = TREE / 'build/native-legacy-display'
DRIVER = TREE / 'drivers/GopFramebuffer'
KIT = TREE / 'kits/pong'
RECORD = TREE / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
KC = 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9'
FIXTURE_NAME = 'legacy-display-26C5035r.json'
FIXTURE = '8a11d93ae977953938294f66f2b5c0d9ad3036f4ed0a1b3bced00fc32b023880'
INIT = '__GLOBAL__sub_I_NativeLegacyDisplay.cpp'
VT = '__ZTV19NativeLegacyDisplay'
HEADERS = ['NativeGpuTrace.h', 'NativeLegacyRequest.h', 'NativeGOPWire.h', 'NativeHalfCodes.h', 'NativeLatchSchedule.h',
           'NativeScanReturn.h', 'NativeSnapshotPin.h', 'NativeTimedPresent.h', 'NativeDpuBackend.h']
PROBES = ['PongLegacyDisplayProbe.cpp']
# Strong "feature absent" definitions of the driver's 23 optional board hooks, compiled inside the driver's own translation
# unit (appended to the build copy) so each definition is checked against the driver's extern "C" declaration.
ABSENT = 'PongDisplayAbsent.cpp'
VSYNC = ['PongVsync.patch', 'PongVsync.h', 'PongVsync.inc', 'PongScale.patch', 'PongMode.h', 'PongScanout.h', 'PongSnap.patch', 'PongSnap.h',
         'PongDpu.h', 'PongDpuPlan.h', 'PongDispGate.h', 'PongColour.h', 'PongLtpo.h', 'PongSmmu.h']
# Two additional nonvirtual Legacy methods from the same digest-pinned KC.
VSYNC_BINDINGS = {'_pong_vsync_note_vbl': 0xfffffe000ac2e59c,
                  '_pong_vsync_mark_state': 0xfffffe000ac26990}
WEAK_IMPORT = ' __attribute__((weak_import))'
WEAK_IMPORTS = 21  # in NativeLegacyDisplay.cpp; NativeGpuTrace.h's two follow NATIVE_GPU_TRACE_OPTIONAL
# Exact text changes in the build copy of NativeLegacyDisplay.cpp; each must occur exactly once.
SUBSTITUTIONS = [
    # Preserve WS composition for every angle. These two CA flags
    # govern layer scanout, independently of the Displays pane capability.
    ('        IOService::registerService(options);native_legacy_registration_observed(this);\n',
     '        if(primary) {\n'
     '            setProperty("SupportsRotation",kOSBooleanFalse);\n'
     '            setProperty("IOMFBSupportsRotation",kOSBooleanFalse);\n'
     '            setProperty("IOMFBSupportsICC",kOSBooleanFalse);\n'  # as OPPO's dpout: CoreAnimation takes no answer for a yes
     '        }\n'
     '        IOService::registerService(options);native_legacy_registration_observed(this);\n'),
    ('#include "PongVsync.h"', '#include "PongVsync.h"\nextern "C" bool pong_panel_skip(void);'),
    ('    void kickOnce() {',
     '''    bool panelSkip(const OriginalLegacySwapRequest *request) {
        if(!pong_panel_skip())return false;
        PongDpu::device.copied(false);
        shadowValid=false;
        transferred=true;
        finishTransfer(request,false,mach_absolute_time());
        return true;
    }
    void kickOnce() {'''),
    ('            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.', '            if(panelSkip(request))return;\n            // Validated blank swap (all layers disabled over black): solid-fill the actual GOP.'),
    ('        if(&sheng_display_standby_wait_awake)sheng_display_standby_wait_awake();\n        directToBoot();', '        if(panelSkip(request))return;\n        if(&sheng_display_standby_wait_awake)sheng_display_standby_wait_awake();\n        directToBoot();'),
    # Wait for the GPU before every CPU copy (upstream waits only with direct scanout, which pong never starts).
    ('        if(!nativeFull && directOn && fenceTimer && !latchRequest) {\n',
     '        if(fenceTimer && !latchRequest) {\n'),
    ('        // Firmware owns MDSS. Never enter startDirect on pong, even with a stray boot argument.\n        return true;\n',
     '        // Firmware owns MDSS. Never enter startDirect on pong, even with a stray boot argument.\n'
     '        // The fence timer re-polls a copy that waits for the GPU (fenceTick); stop() removes it.\n'
     '        if(IOWorkLoop *loop=getWorkLoop()) {\n'
     '            fenceTimer=IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired);\n'
     '            if(fenceTimer && loop->addEventSource(fenceTimer)!=kIOReturnSuccess)OSSafeReleaseNULL(fenceTimer);\n'
     '        }\n'
     '        return true;\n'),
    # Read GPU-rendered (write-combined) surfaces through a cacheable staging copy.
    ('                reinterpret_cast<const void *>(source->getVirtualAddress()),source->getLength(),sourceStride,\n                srcRect,dstRect,half?1:0,half?halfTable():nullptr,0xff000000U,snap);\n',
     '                pongStage(memory,source),source->getLength(),sourceStride,\n                srcRect,dstRect,half?1:0,half?halfTable():nullptr,0xff000000U,snap);\n'),
    ('''extern "C" uint64_t mach_continuous_time(void);
''',
     '''extern "C" uint64_t mach_continuous_time(void);
// The compositor's GPU-rendered surfaces are write-combined, and the read-only map keeps that (PongVsync.patch): a CPU copy
// that reads every pixel uncached takes 73-119 ms a frame.
// Stage the surface instead: per 4 KiB of each physical segment of managed DRAM, clean and invalidate the kernel's cacheable
// physical-aperture lines (nothing writes through them, and the GPU is done: the copy waited for its fences), then copy through
// them into one reused buffer, and scale from there. Anything else (or pong-stage=0) reads the mapping itself. Only the
// display work loop calls this.
extern "C" uint64_t phystokv(uint64_t pa);
extern "C" boolean_t pmap_valid_address(uint64_t pa);
static uint8_t *pong_stage_buffer;
static size_t pong_stage_capacity;
extern "C" {volatile uint32_t pong_stage_counts[4];} // staged, mapped reads, last bytes, allocation failures
static const void *pongStage(IOMemoryDescriptor *memory,IOMemoryMap *source) {
    const void *mapped=reinterpret_cast<const void *>(source->getVirtualAddress());
    const size_t length=(size_t)source->getLength();
    static int mode=-1;
    if(mode<0){unsigned v=1;PE_parse_boot_argn("pong-stage",&v,sizeof(v));mode=v?1:0;}
    bool ok=mode && memory && length && length<=(64u<<20) && memory->getLength()>=length;
    if(ok && length>pong_stage_capacity) {
        if(pong_stage_buffer)IOFreeData(pong_stage_buffer,pong_stage_capacity);
        pong_stage_capacity=0;
        pong_stage_buffer=static_cast<uint8_t *>(IOMallocData(length));
        if(pong_stage_buffer)pong_stage_capacity=length;
        else {ok=false;pong_stage_counts[3]=pong_stage_counts[3]+1;}
    }
    uint64_t ctr=0;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
    const uint64_t line=4ull<<((ctr>>16)&15);
    for(size_t done=0;ok && done<length;) {
        IOByteCount segment=0;
        const addr64_t pa=memory->getPhysicalSegment(done,&segment,kIOMemoryMapperNone);
        if(!pa || !segment){ok=false;break;}
        if(segment>length-done)segment=length-done;
        for(IOByteCount off=0;ok && off<segment;) {
            const uint64_t at=pa+off;
            uint64_t chunk=4096-(at&4095);
            if(chunk>segment-off)chunk=segment-off;
            if(!pmap_valid_address(at&~4095ull)){ok=false;break;}
            const uint64_t va=phystokv(at);
            for(uint64_t l=va&~(line-1);l<va+chunk;l+=line)__asm__ volatile("dc civac, %0"::"r"(l):"memory");
            __asm__ volatile("dsb sy":::"memory");
            __builtin_memcpy(pong_stage_buffer+done+off,reinterpret_cast<const void *>(va),chunk);
            off+=chunk;
        }
        done+=segment;
    }
    if(!ok){pong_stage_counts[1]=pong_stage_counts[1]+1;return mapped;}
    pong_stage_counts[0]=pong_stage_counts[0]+1;pong_stage_counts[2]=(uint32_t)length;
    return pong_stage_buffer;
}
'''),
    # The panel's scanout memory write-combined (was Device, attribute 0x0c): the 2x copy stores 10.4 MB a frame there.
    ('        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);\n',
     '        unsigned pongGopWc=1;PE_parse_boot_argn("pong-gop-wc",&pongGopWc,sizeof(pongGopWc));\n'
     '        IOMemoryMap *mapping=provider->mapDeviceMemoryWithIndex(0,pongGopWc?kIOMapWriteCombineCache:kIOMapInhibitCache);\n'),
    # Pong links no weak symbol (PongBoardStubs.c: an undefined weak reference fails the link, a weak definition leaves a
    # chained-fixup bind XnuPrelink refuses). Without the optional define, NativeGpuTrace.h declares its hooks strong.
    ('#define NATIVE_GPU_TRACE_OPTIONAL\n#include "NativeGpuTrace.h"\n', '#include "NativeGpuTrace.h"\n'),
    # No weak definitions on pong: they leave chained-fixup weak binds that XnuPrelink refuses (PongBoardStubs.c).
    ('extern "C" __attribute__((weak)) unsigned native_legacy_refresh_hz(void) {',
     'extern "C" unsigned native_legacy_refresh_hz(void) {'),
    # The swap event ring: 64 Ki x 16 B = 1 MiB wired at start -> 4 Ki x 16 B. Indices are masked with cap-1.
    ('const uint32_t cap=65536;', 'const uint32_t cap=4096;'),
    # Pass each completed CPU copy's request to the observer, which then forgets its
    # tag. Preserve the measured interval and every transfer decision.
    ('extern "C" void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t bytes);',
     'extern "C" void native_legacy_copy_timing_observed(uint64_t,uint64_t,const void *);'),
    # PE_initialize_console(kPEDisableScreen) makes gc_pause() set disableConsoleOutput on a phone without a UART, which
    # stops _cnputc and with it the RAM log and the quiet watchdog's view of console activity (PongLegacyDisplayProbe.cpp).
    ('        vc_progress_set(FALSE,0);\n        PE_initialize_console(nullptr,kPEDisableScreen);\n',
     '        vc_progress_set(FALSE,0);\n        pong_display_console_handoff();\n'),
    ('    void handOffConsole() {\n', '    void handOffConsole() {\n        extern void pong_display_console_handoff(void) asm("_pong_display_console_handoff");\n'),
    # The GPU driver drew this frame into a compressed companion: its own memory holds an old picture, never show that.
    ('            const int blitted=PongMode::blit(',
     '''            const bool pongStale=PongDpu::stale(memory);
            const int blitted=pongStale?1:PongMode::blit('''),
    # The generic answer 7 makes QuartzCore ask for surfaces that the CPU cannot map, and WindowServer then aborts on
    # protected video. There is no content protection here.
    ('    bool isMainDisplay() override {return primary;}',
     '''    bool isMainDisplay() override {return primary;}
    uint64_t protectionBits() override {return 0;}'''),
    # The way to the display controller (PongDpu.h): stop before anything else writes the picture, and flip instead of
    # copying once the frame's fences are done.
    ('            PongVsync::counts.failed.add();',
     '''            if(primary && PongDpu::device.shown)PongDpu::device.stop(bootMapping,PongDpu::Changed);
            PongVsync::counts.failed.add();'''),
    ('''            transferred=false;
            kickSwapQueue();
        }
    }
    void flipStagedNow()''',
     '''            transferred=false;
            // Existing 200 us fence timer, on the same display gate.
            // Recheck head, validation and captured fence before a flip.
            if(!fromIrq && !pongStopping && !kicking && vsyncArmed && fenceFor &&
               PongDpu::device.live() && PongVsync::enabled() && fenceFor==pendingSwapRequest() &&
               !ml_at_interrupt_context() && ml_get_interrupts_enabled()) {
                kicking=true;
                kickOnce();
                kicking=false;
                return;
            }
            kickSwapQueue();
        }
    }
    void flipStagedNow()'''),
    ('class NativeLegacyDisplay;',
     '''#include "PongDpu.h"
class NativeLegacyDisplay;'''),
    ('            d->pongStopping=true;',
     '''            if(d->primary)PongDpu::device.stop(d->bootMapping);
            d->pongStopping=true;'''),
    # Before scanReturn.reset(): a flip that finds another front than its own is a fault, which ends compressed frames too.
    ('        PongVsync::counts.cleared.add();',
     '''        if(primary && !ml_at_interrupt_context() && ml_get_interrupts_enabled())
            PongDpu::device.stop(bootMapping);
        PongVsync::counts.cleared.add();'''),
    ('            noteScanTaken(request,&scanBlank);',
     '''            PongDpu::device.blanked(bootMapping);
            if(PongDpu::device.quarantine())return;
            noteScanTaken(request,&scanBlank);'''),
    ('''            traceGpuComplete=true;
            gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),1,''',
     '''            traceGpuComplete=true;
            if(PongDpu::device.level)PongDpu::fenceOK=known && globalDone && detail[2]==2;
            if(PongDpu::device.level && !PongDpu::fenceOK)PongDpu::stats.escaped.add();
            gpuTraceEvent(GpuTraceDisplayFence,0,traceId(request),1,'''),
    ('''        if(fenceTimer && !latchRequest) {
            if(!gpuWrote(request,nullptr,&pendingE1)) {transferred=true;return;}
        }''',
     '''        if(PongDpu::device.level)PongDpu::fenceOK=false;
        if(fenceTimer && !latchRequest) {
            if(!gpuWrote(request,nullptr,&pendingE1)) {
                if(PongDpu::device.level)PongDpu::stats.waits.add();
                transferred=true;return;
            }
        }'''),
    ('''        directToBoot();
        noteScanTaken(request,&scanBlank);''',
     '''        directToBoot();
        if(PongDpu::device.live()) {
            // A CPU stall escape is not a producer fence. Leave this head
            // queued and the old front on screen for a fresh timer query.
            if(!PongDpu::fenceOK) {
                PongDpu::refuse(PongDpu::Producer);
                return;
            }
            if(!PongDpu::device.owns(scanReturn.lastShown())) {
                PongDpu::device.stop(bootMapping,PongDpu::Changed);
                return;
            }
            const int pid=(!gpuBypass && vsyncArmed && PongDpu::shape(surfW,surfH) &&
                native_legacy_is_full_rect(srcRect,uint32_t(surfW),uint32_t(surfH)))?
                pongPresented.eligible(request,format,planes,srcRect,dstRect,uint32_t(surfW),uint32_t(surfH)):0;
            PongDpu::stats.width.set(unsigned(surfW));PongDpu::stats.height.set(unsigned(surfH));
            PongDpu::stats.bytes.set(unsigned(memory->getLength()));PongDpu::stats.planes.set(planes);
            PongDpu::stats.tagged.set(pid>0);
            if(PongDpu::device.present(bootMapping,surface,memory,sourceStride,allocation,format,pid,
                                        PongDpu::fenceOK,surfW,surfH)) {
                pongCompleteDpu(request,memory,length);
                return;
            }
        }
        if(PongDpu::device.shown)PongDpu::device.stop(bootMapping);
        if(PongDpu::device.quarantine())return;
        noteScanTaken(request,&scanBlank);'''),
    ('            pongPresented.finish(ws,video.v_rowBytes,snap,true);',
     '''            pongPresented.finish(ws,video.v_rowBytes,snap,true);
            if(pongStale)pongPresented.invalidate();
            if(PongDpu::device.level)PongDpu::stats.copies.add();
            // Good means that level 4 could have shown it as well.
            PongDpu::device.copied(ws>0 && !gpuBypass && vsyncArmed && PongDpu::shape(surfW,surfH) &&
                native_legacy_is_full_rect(srcRect,uint32_t(surfW),uint32_t(surfH)) &&
                PongDpu::allowedSurface(sourceStride,memory->getLength(),allocation,PongDpu::shape(surfW,surfH)));'''),
]


def require(ok, message):
    if not ok:
        raise SystemExit('pong display: ' + message)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


def fixture():
    raw = (HERE / FIXTURE_NAME).read_bytes()
    require(hashlib.sha256(raw).hexdigest() == FIXTURE, 'unrecognized sheng fixture')
    abi = json.loads(raw)
    require(abi['kernelcache_sha256'] == KC and int(abi['collection_slide'], 16) == 0x1f000000000
            and int(abi['instance_size'], 16) == 0x23a0 and len(abi['slots']) == 483 and abi['base_slots'] == 272
            and abi['abi'] == 'macos' and abi['build'] == '26C5035r' and not abi['leaves'], 'wrong collection or class layout')
    # With the last four names the table is Chengdong-pong's (4a7b85c). setMatrix() is IOMobileFramebuffer::set_matrix(). The file stays as verify-legacy-fixture.py checks it on the build host;
    # header() checks that each name has the diversity of its slot. 367 is protection_bits(), 465 abort_swap_gated().
    for slot, old, new, symbol, prototype in (
            (309, 'opaque309', 'setMatrix', ['opaque309_106289', 'EjPA3_A3_Ky'], 'IOReturn setMatrix(uint32_t,const uint64_t (*)[3][3])'),
            (367, 'opaque367', 'protectionBits', None, 'uint64_t protectionBits()'),
            (465, 'opaque465', 'cancelSwapRequest', ['opaque465_28772', 'EP25OriginalLegacySwapRequestPvj'],
             'void cancelSwapRequest(OriginalLegacySwapRequest *,void *,uint32_t)'),
            (470, 'cancelSwapsAfterTimeout', 'are_timings_enabled', ['opaque470_100250', 'Ev'], 'bool are_timings_enabled() const'),
            (471, 'opaque471', 'clear_up_swap_queue_gated', None, 'void clear_up_swap_queue_gated()')):
        was = abi['names'].pop(old)
        abi['methods'].pop(old, None)
        abi['prototypes'].pop(old, None)
        abi['methods'][new], abi['names'][new], abi['prototypes'][new] = slot, symbol or was, prototype
    return abi


def header(abi):
    """OriginalLegacyFramebufferABI.h exactly as sheng's 27 recipe writes it for the macOS fixture."""
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    D, R, N = abi['display'], abi['request'], abi['notify']
    prototypes = abi['prototypes']
    by_slot = {slot: name for name, slot in abi['methods'].items()}
    pure = {i for i, (t, _) in enumerate(slots) if t == int(abi['pure_target'], 16)}
    renames = []
    for base, (name, suffix) in abi['names'].items():
        prefix = '_ZNK' if prototypes.get(base, '').rstrip().endswith(' const') else '_ZN'
        mangled = f'{prefix}25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
        slot = abi['methods'].get(base) or int(base[len('opaque'):])
        require(discriminator(mangled) == slots[slot][1], f'name {name} lacks the diversity of slot {slot}')
        renames.append(f'#define {base} {name}\n')
    text = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original macOS 27.3 (26C5035r) class, generated by build-pong-display.py from {FIXTURE_NAME}. Each
// original slot is declared under a name whose pointer-authentication discriminator is the slot's diversity (the names
// below), so original callers authenticate the owned subclass's entries. Only qualified base prototypes may be called.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF)
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CLEAR_SWAP_QUEUE 1
#define NATIVE_LEGACY_MACOS 1
static constexpr unsigned kLegacyCurrentSwap={D['current']};
static constexpr unsigned kRequestDropReasons={R['drop_reasons']},kRequestSwapInfoA={R['swap_info_a']},kRequestSwapInfoB={R['swap_info_b']};
static constexpr unsigned kLegacySwapInfoTime={D['swap_info_time']},kLegacySwapInfoHeld={D['swap_info_held']};
static constexpr unsigned kNotifyAsyncReference={N['async_reference']},kNotifyMask={N['mask']},kNotifyLastTime={N['last_time']};
static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
    for i in range(abi['base_slots'], len(slots)):
        if i in by_slot:
            text += f' virtual {prototypes[by_slot[i]]};\n'
        elif i == 391:
            require(slots[i] == (0xfffffe000ac338e4, 0x9a5d), 'unexpected on_swap_queued slot')
            text += ' virtual void on_swap_queued();\n'
        elif i in pure:
            text += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
        else:
            text += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
    text += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
    return text


def record_command(src, dst, extra):
    """The IOPlatformExpert.cpo compile record replayed for another source (-Werror); paths follow this tree."""
    record = json.loads(RECORD.read_text().strip().rstrip(','))
    old = record['file'].split('/.cache/xnu-work/')[0]
    fix = (lambda s: s.replace(old, str(TREE))) if old != str(TREE) else (lambda s: s)
    args, command, i = [fix(a) for a in record['arguments']], [], 0
    file = fix(record['file'])
    while i < len(args):
        arg = args[i]
        if arg == file:
            command.append(str(src))
        elif arg == '-o':
            command.extend(['-o', str(dst)])
            i += 1
        elif arg in ('-MF', '-MT', '-MQ', '-MJ', '--serialize-diagnostics'):
            i += 1
        elif arg == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif arg not in ('-MMD', '-MD', '-MP') and not arg.startswith('-W'):
            command.append(arg)
        i += 1
    require(str(src) in command and str(dst) in command and '-mkernel' in command, 'unexpected IOPlatformExpert compile record')
    command += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-unnecessary-virtual-specifier', '-Wno-deprecated-enum-enum-conversion',
                '-I', str(TREE / '.cache/xnu-work/osfmk'), *extra]
    return command, fix(record['directory'])


def compile_cpp(src, dst, extra=()):
    command, directory = record_command(src, dst, extra)
    result = subprocess.run(command, cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if result.returncode:
        raise SystemExit(result.stdout[-6000:])
    check_object(dst.read_bytes(), src.name)


def macho(raw):
    """nlist_64 entries (name, type, sect, desc, value) and sections (name, addr, size, offset, reloff, nreloc)."""
    sections, symbols, at = [], [], 32
    for _ in range(struct.unpack_from('<I', raw, 16)[0]):
        cmd, size = struct.unpack_from('<II', raw, at)
        if cmd == 0x19:
            for i in range(struct.unpack_from('<I', raw, at + 64)[0]):
                sec = at + 72 + i * 80
                name = raw[sec:sec + 16].rstrip(b'\0').decode()
                addr, length, offset, _, reloff, nreloc = struct.unpack_from('<QQIIII', raw, sec + 32)
                sections.append((name, addr, length, offset, reloff, nreloc))
        elif cmd == 2:
            symoff, count, stroff, _ = struct.unpack_from('<4I', raw, at + 8)
            for i in range(count):
                strx, kind, sect, desc, value = struct.unpack_from('<IBBHQ', raw, symoff + 16 * i)
                symbols.append((raw[stroff + strx:raw.index(b'\0', stroff + strx)].decode(), kind, sect, desc, value))
        at += size
    return symbols, sections


def vtable_entries(raw, count):
    symbols, sections = macho(raw)
    table, = [v + 16 for name, kind, _, _, v in symbols if name == VT and (kind & 0x0e) == 0x0e]
    name, va, size, data, reloff, nreloc = next(s for s in sections if s[1] <= table < s[1] + s[2])
    require(table + count * 8 <= va + size, 'short NativeLegacyDisplay vtable')
    entries = {}
    for i in range(nreloc):
        offset, bits = struct.unpack_from('<II', raw, reloff + 8 * i)
        delta = va + offset - table
        if not 0 <= delta <= count * 8:
            continue
        # ARM64_RELOC_AUTHENTICATED_POINTER (11), external, 8 bytes, not PC-relative
        require(bits >> 24 == 0xbe and delta % 8 == 0 and delta // 8 not in entries and delta // 8 < count,
                f'invalid relocation at NativeLegacyDisplay vtable + {delta:#x}')
        entries[delta // 8] = (symbols[bits & 0xffffff][0], struct.unpack_from('<Q', raw, data + offset)[0])
    require(set(entries) == set(range(count)), f'expected exactly {count} authenticated slots')
    return [entries[i] for i in range(count)], symbols


def bindings(raw, abi):
    """Check every compiled slot against the fixture; return the original addresses the archive binds."""
    slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
    slide = int(abi['collection_slide'], 16)
    compiled, symbols = vtable_entries(raw, len(slots))
    pure = {i for i, (t, _) in enumerate(slots) if t == int(abi['pure_target'], 16)}
    family = range(*(int(x, 16) for x in abi['family_text']))
    bound = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
    bound.update({n: va + slide for n, va in VSYNC_BINDINGS.items()})
    owned, native = [], []
    for i, (name, word) in enumerate(compiled):
        # IA key, address diversity, the fixture's diversity, zero addend.
        require(word == (1 << 63 | 1 << 48 | slots[i][1] << 32), f'PAC mismatch at slot {i} ({name})')
        if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
            owned.append(i)
        elif '25IOMobileFramebufferLegacy' in name:
            require(i not in pure, f'unresolved original abstract target at slot {i}')
            require(bound.get(name, slots[i][0] + slide) == slots[i][0] + slide, f'two addresses for {name}')
            bound[name] = slots[i][0] + slide
        else:
            require(i < abi['base_slots'] and slots[i][0] not in family, f'slot {i} ({name}) is not an unchanged kernel method')
            native.append(i)
    require(pure <= set(owned), 'every original abstract slot is implemented by NativeLegacyDisplay')
    undefined = {n for n, kind, _, _, _ in symbols if kind & 0x0e == 0 and kind & 1 and 'IOMobileFramebufferLegacy' in n}
    require(undefined <= set(bound), 'unbound original imports: ' + ', '.join(sorted(undefined - set(bound))))
    return bound, owned, native


def assembly(bound):
    # Absolute symbols get no fixup, so every original function is reached through an owned BTI/B stub in kernel text
    # (XnuPrelink retargets <name>.original after placing native text); data symbols are reached through GOT entries.
    data = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
    text, addresses = ['.text', '.p2align 2'], []
    for name, va in sorted(bound.items()):
        if name in data or name.endswith('10gMetaClassE'):
            addresses += ['.globl ' + name, f'.set {name}, {va:#x}']
        else:
            addresses += [f'.globl {name}.original', f'.set {name}.original, {va:#x}']
            text += ['.globl ' + name, name + ':', '  bti c', f'  b {name}.original']
    return {'original-bindings': '\n'.join(text) + '\n', 'original-addresses': '\n'.join(addresses) + '\n'}


def weak_audit(objects):
    """No weak reference and no weak C definition in any member; C++ inline/template copies (weak, mangled) are listed.
    Only the late driver object may carry the (deferred) initializer symbol; no member keeps an init section."""
    coalesced = set()
    for path in objects:
        symbols, sections = macho(path.read_bytes())
        require(not any(sec[0] in ('__mod_init_func', '__init_offsets') for sec in sections), f'init section in {path.name}')
        for name, kind, _, desc, _ in symbols:
            if kind & 0xe0:
                continue
            if kind & 0x0e == 0x0e and kind & 1 and desc & 0x80:
                require(name.startswith('__Z'), f'weak C definition {name} in {path.name}')
                coalesced.add(name)
            require(not (kind & 0x0e == 0 and kind & 1 and desc & 0x40), f'weak reference {name} in {path.name}')
    return sorted(coalesced)


def main():
    env = os.environ
    require(TRIPLE == 'arm64e-apple-ios27.0' and env['UNIXNU_XNU_TARGET'] == 'macosx'
            and env['UNIXNU_IPSW_BUILD'] == '26C5035r', 'wrong kernel profile')
    require(env.get('XNU_NATIVE_LEGACY_DISPLAY') == '1' and env['XNU_KERNEL_CHAINED_FIXUPS'] == '1',
            'check pong defconfig (CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y)')
    abi = fixture()
    objcopy = env.get('LLVM_OBJCOPY') or shutil.which('llvm-objcopy')
    require(objcopy, 'set LLVM_OBJCOPY to llvm-objcopy with Mach-O support')
    OUT.mkdir(parents=True, exist_ok=True)
    abi_header = OUT / 'OriginalLegacyFramebufferABI.h'
    abi_header.write_text(header(abi))

    source = DRIVER / 'NativeLegacyDisplay.cpp'
    # Apply to the generated build copy only, never the shared driver.
    require(sha(source) == '3bc5c543efbb9df4a6fdaf21b1ca9e559d1f80465f8ca0bebcc4e2bd732ed120',
            'recheck the vsync patch against the new GopFramebuffer driver')
    copy = OUT / source.name
    copy.write_bytes(source.read_bytes())
    subprocess.run(['git', 'apply', '--no-index', '--whitespace=error-all', str(KIT / VSYNC[0])],
                   cwd=OUT, check=True)
    require(sha(copy) == '6bfe641b40ccc42eec31b072d43897e52f3c35bd325e86fa8adee5fe1b39941a',
            'recheck logical mode patch against the vsync driver')
    subprocess.run(['git', 'apply', '--no-index', '--whitespace=error-all', str(KIT / 'PongScale.patch')],
                   cwd=OUT, check=True)
    require(sha(copy) == 'b814a4f3ef1aafd1c9d346b8d49eb600e3755fa27bfb599dd61436d2ab62d293',
            'recheck snapshot patch against the logical mode driver')
    subprocess.run(['git', 'apply', '--no-index', '--whitespace=error-all', str(KIT / 'PongSnap.patch')],
                   cwd=OUT, check=True)
    text = copy.read_text()
    for old, new in SUBSTITUTIONS:
        require(text.count(old) == 1, f'substitution does not match exactly once: {old[:60]!r}')
        text = text.replace(old, new)
    for size, expected in [('length', 2), ('stored', 1)]:
        old = f'native_legacy_copy_timing_observed(copyEnd-copyStart,{size});'
        require(text.count(old) == expected, 'CPU copy observer sites changed')
        text = text.replace(old, old[:-2] + ',request);')
    require(text.count(WEAK_IMPORT) == WEAK_IMPORTS, f'expected {WEAK_IMPORTS} weak imports in NativeLegacyDisplay.cpp')
    text = text.replace(WEAK_IMPORT, '') + f'\n// pong: the optional hooks, absent on this board.\n#include "{KIT / ABSENT}"\n'
    copy.write_text(text)
    obj, late = OUT / 'NativeLegacyDisplay.o', OUT / 'NativeLegacyDisplay.late.o'
    # Each former "if(&hook)" test is now constant true and calls the absent definition.
    compile_cpp(copy, obj, ('-I', str(OUT), '-I', str(DRIVER), '-I', str(KIT), '-Wno-pointer-bool-conversion', '-Wno-tautological-pointer-compare'))
    raw = obj.read_bytes()
    bound, owned, native = bindings(raw, abi)
    require([s[2] for s in macho(raw)[1] if s[0] == '__mod_init_func'] == [8], 'expected one NativeLegacyDisplay initializer')
    subprocess.run([objcopy, '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=' + INIT, obj, late], check=True)
    symbols, sections = macho(late.read_bytes())
    require(not any(s[0] in ('__mod_init_func', '__init_offsets') for s in sections)
            and any(n == INIT and k & 1 for n, k, _, _, _ in symbols), 'initializer was not deferred')
    require(bindings(late.read_bytes(), abi)[0] == bound, 'objcopy changed NativeLegacyDisplay imports')

    objects = [late]
    # Defer both UI classes until IOService reports their real superclasses.
    light, deferred = OUT/'PongLight.o', OUT/'PongLight.late.o'
    compile_cpp(KIT/'Panel/PongLight.cpp',light,('-Wno-missing-designated-field-initializers',))
    raw = light.read_bytes()
    init = '__GLOBAL__sub_I_PongLight.cpp'
    allowed = {
        '__ZN9IODisplay10gMetaClassE':0xfffffe000cc227f8,
        '__ZN9IODisplayC2EPK11OSMetaClass':0xfffffe000aaba8a8,
        '__ZN9IODisplayD2Ev':0xfffffe000aaba918,
        '__ZN17AppleARMBacklight10gMetaClassE':0xfffffe000cb11440,
        '__ZN17AppleARMBacklightC2EPK11OSMetaClass':0xfffffe0008ce9e74,
        '__ZN17AppleARMBacklightD2Ev':0xfffffe0008ce9f04,
    }
    imports = {n for n,k,_,_,_ in macho(raw)[0] if k==1 and ('9IODisplay' in n or '17AppleARMBacklight' in n)}
    require(imports==set(allowed),f'unexpected UI lifetime imports {imports}')
    for n,v in allowed.items(): bound[n]=v+int(abi['collection_slide'],16)
    require([s[2] for s in macho(raw)[1] if s[0]=='__mod_init_func']==[8], 'light initializer')
    subprocess.run([objcopy,'--remove-section=__DATA,__mod_init_func','--globalize-symbol='+init,light,deferred],check=True)
    objects.append(deferred)
    sensor, seen = runpy.run_path(str(HERE / 'build-pong-light.py'))['build'](OUT)
    require(not seen.keys() & bound.keys(), 'the light sensor binds a display symbol')
    objects += sensor
    for stem, asm in assembly(bound).items():
        path = OUT / (stem + '.S')
        path.write_text(asm)
        dest = path.with_suffix('.o')
        subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot', '-c', path, '-o', dest], check=True)
        check_object(dest.read_bytes(), stem)
        objects.append(dest)
    for name in PROBES:
        dest = OUT / (Path(name).stem + '.o')
        compile_cpp(KIT / name, dest)
        objects.append(dest)
    coalesced = weak_audit(objects)

    archive = OUT / 'libNativeLegacyDisplay.late.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
    sources = [source, *(DRIVER / h for h in HEADERS), *(KIT / p for p in [*PROBES, ABSENT, *VSYNC, 'Panel/PongLight.cpp', 'Light/ShengAlsHidService.cpp', 'Light/ShengAlsHidCore.h']), HERE / FIXTURE_NAME,
               Path(__file__).resolve(), copy, abi_header]
    report = dict(
        source_sha256={os.path.relpath(p, TREE): sha(p) for p in sources},
        generated_abi_sha256=sha(abi_header), build_copy_sha256=sha(copy),
        kernelcache_sha256=abi['kernelcache_sha256'], fixture_sha256=FIXTURE,
        compiled_object_sha256=sha(obj), archive_sha256=sha(archive),
        object_bytes={p.name: p.stat().st_size for p in objects},
        text_bytes={p.name: sum(s[2] for s in macho(p.read_bytes())[1] if s[0] == '__text') for p in objects},
        bindings={n: hex(v) for n, v in sorted(bound.items())}, virtual_entries=len(abi['slots']),
        owned_entries=owned, inherited_native_entries=native, weak_cxx_definitions=coalesced,
        weak_imports_removed=WEAK_IMPORTS + 2,
        substitutions=[old for old, _ in SUBSTITUTIONS] + [WEAK_IMPORT.strip() + ' (all)', '#include ' + ABSENT],
        original_instructions_modified=False)
    (OUT / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'pong display: {len(abi["slots"])} slots checked ({len(owned)} owned, {len(native)} kernel, '
          f'{len(bound)} original bindings), no weak symbol, text {sum(report["text_bytes"].values())} B, '
          f'archive {archive}')


if __name__ == '__main__':
    main()
