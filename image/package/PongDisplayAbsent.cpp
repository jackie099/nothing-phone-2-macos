// SPDX-License-Identifier: BSD-2-Clause-Patent
// pong: "feature absent" definitions of the 23 optional board hooks NativeLegacyDisplay.cpp declares weak (sheng DPU vblank,
// Adreno fences and display watch, DPU UBWC companions, UFS DPU window, display standby, GPU trace). Pong links no weak symbol
// (an undefined weak reference fails the link; a weak definition leaves a chained-fixup bind XnuPrelink refuses:
// package/PongBoardStubs.c). scripts/build-pong-display.py therefore removes every weak_import from its build copy of the
// driver and appends this file to that copy, so each definition is checked against the driver's own extern "C" declaration
// and the former "if(&hook)" tests call these. With these values sheng's own direct scanout (needs dpu-scanout>=2 and bit 31
// of native_ufs_dpu_state), hardware vblank (needs a successful register) and GPU copy offer stay off: PongDpu.h and
// PongVsync.h do that work here. Only the fences of the GPU are real. Not compiled on its own.
#include <IOKit/IOMemoryDescriptor.h>
#include <stdint.h>

struct NativeAdrenoSurfaceFenceInfo;

extern "C" {
void sheng_gpu_note_display_wait(void) {}
int sheng_dpu_vblank_register(void (*)(void *), void *) {return -1;}
void sheng_dpu_vblank_arm(bool) {}
uint64_t sheng_dpu_vblank_last_abs(void) {return 0;}
bool native_adreno_both_rings_fences(uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
bool native_adreno_fences(uint32_t *, uint32_t *) {return false;}
bool pong_gpu1_offscreen_native_adreno_fences_detail(uint32_t *, uint32_t *, uint32_t *);
// The GPU fences for the display's CPU copy (gpuWrote). Lock contention is "not yet" (polled again in 200 us). Never a wait
// without end: unknown state (GPU not published, or poisoned) reports the newest fence handed out as retired, and so does
// a wait that has seen no progress for 100 ms (a hung GPU leaves an incomplete frame, as before, but the display goes on).
static uint32_t pong_fence_newest, pong_fence_progress;
static uint64_t pong_fence_since;
bool native_adreno_fences_detail(uint32_t *submitted, uint32_t *retired, uint32_t *detail)
{
    uint32_t d[3] = {0, 0, 0};
    bool known = pong_gpu1_offscreen_native_adreno_fences_detail(submitted, retired, d);
    if (detail) {detail[0] = d[0]; detail[1] = d[1]; detail[2] = d[2];}
    if (known && (int32_t)(*submitted - pong_fence_newest) > 0) pong_fence_newest = *submitted;
    if (known && *retired == *submitted) {pong_fence_since = 0; return true;}
    const uint64_t now = mach_absolute_time();
    if (!pong_fence_since || (known && *retired != pong_fence_progress)) {
        pong_fence_since = now;
        if (known) pong_fence_progress = *retired;
    }
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(now - pong_fence_since, &ns);
    if ((!known && d[2] != 1) || ns >= 100000000ull) {
        *submitted = *retired = pong_fence_newest;
        pong_fence_since = 0;
        if (detail) detail[2] = 5;
        return true;
    }
    return known;
}
bool native_adreno_surface_fence(uint64_t, uint64_t, uint64_t, NativeAdrenoSurfaceFenceInfo *) {return false;}
void native_adreno_register_display_wake(void (*)(void *), void *) {}
void native_adreno_arm_display_watch(uint32_t, uint32_t, uint32_t, bool) {}
void native_adreno_disarm_display_watch(void) {}
bool native_adreno_ring_done_lockfree(uint32_t *, uint32_t *) {return false;}
bool native_dpu_ubwc_ready(void) {return false;}
void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **, uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *, bool) {return false;}
void sheng_display_standby_notify(bool) {}
void sheng_display_standby_wait_awake(void) {}
uint32_t native_ufs_dpu_map(unsigned, const uint64_t *, unsigned) {return 0;}
volatile uint32_t native_ufs_dpu_state = 0;
void native_adreno_scanout_released(void) {}
int native_gpu_trace_enabled(void) {return 0;}
void native_gpu_trace_record(uint32_t event, uint32_t, const uint64_t *v, uint32_t count) {
    if (event == GpuTraceDisplayFence && count >= 5) pongPoint(22, v[0], v[1], v[2], v[4]);
}
}

// Legacy updates native_legacy_panel_off at validated blank/nonblank
// transitions and on PM callbacks. The display timer samples API power.
extern "C" bool pong_panel_dark(void) {
    return __atomic_load_n(&native_legacy_panel_off,__ATOMIC_ACQUIRE) ||
           (PongVsync::counts.running.get() &&
            (!PongVsync::counts.request.get() || !PongVsync::counts.powered.get()));
}
