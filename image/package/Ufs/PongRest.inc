// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after PongQuery.inc. Lets the link to the flash sleep when nobody asked for anything for a few milliseconds (UFSHCI Auto-Hibern8).
// The controller does both by itself: it lets the link fall asleep, and wakes it for the next doorbell. Without it the link runs at full speed
// all the time, which is what the boot firmware leaves. The switch and the encoding are UniXNU-sheng's (package/ShengPowerBus.h, kern.unixnu_ufs_ah8).
namespace {
constexpr uint32_t kAutoHibern8=1U<<23;  // CAP: the controller can do it
constexpr int kRestMost=1000;            // ms
static int restMs=-1;                    // -1 before the first switch: as the boot firmware left it
static bool wakeTuned, wakeTried;
static uint32_t restWord(int ms) { return ms ? 3U<<10|uint32_t(ms) : 0; } // AHIT, scale 3: milliseconds

// Samsung's chips need 100 us more in hibernation before they are woken: ufshcd_quirk_override_pa_h8time in Linux, stock does it too. This
// phone has one. Only before the link has ever slept, and with a value that reads back. A completion that did not come is not asked for again.
static bool tuneWakeLocked() {
  constexpr unsigned hibern8Time=0x15a7;
  if (wakeTuned) return true;
  if (wakeTried || read32(gHost.hc,0x18)) return false;
  wakeTried=true;
  uint32_t was=0, now=0;
  if (localDme(1,hibern8Time,was) || !was || was>=100) return false;
  uint32_t next=was+1;
  if (localDme(2,hibern8Time,next) || localDme(1,hibern8Time,now) || now!=was+1) return false;
  IOLog("PONG_UFS wake time %u -> %u00 us\n",was,now);
  return wakeTuned=true;
}
}

// Milliseconds until the link sleeps, 0 never. Whoever switches has everything, so no command is on its way.
extern "C" int pong_ufs_rest_set(int ms) {
  if (ms<0 || ms>kRestMost) return EINVAL;
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return EBUSY;
  if (!(gRootDiagnostic.cap&kAutoHibern8)) return ENOTSUP;
  pong_memvote_disk(); // the frames of a waking link need fast DRAM too, see PongFastMemory in PongDisk.h
  gHost.slots.takeAll();
  int rc=EIO;
  if (pongDataHealthy() && hostIdle(~0U) && (!ms || tuneWakeLocked())) {
    hostWrite(0x18,restWord(ms));
    if (read32(gHost.hc,0x18)==restWord(ms) && hostIdle(~0U)) {
      __atomic_store_n(&restMs,ms,__ATOMIC_RELEASE);
      rc=0;
    }
  }
  gHost.slots.giveAll();
  pong_memvote_ufs_done();
  IOLog("PONG_UFS link sleeps after %d ms: rc=%d\n",ms,rc);
  return rc;
}
extern "C" int pong_ufs_rest(void) { return __atomic_load_n(&restMs,__ATOMIC_ACQUIRE); }

// How often the link slept and woke, counted by the controller (ufs-qcom.h, REG_UFS_HW_H8_ENTER_CNT and _EXIT_CNT).
extern "C" int pong_ufs_rest_format(char *out,size_t len) {
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return snprintf(out,len,"ready=0");
  IOLockLock(gHost.slots.lock);
  const uint32_t word=read32(gHost.hc,0x18), slept=read32(gHost.hc,0x2700), woke=read32(gHost.hc,0x270c), is=read32(gHost.hc,0x20);
  IOLockUnlock(gHost.slots.lock);
  return snprintf(out,len,"after_ms=%d word=%x slept=%u woke=%u tuned=%u is=%x fault=%x",
                  pong_ufs_rest(),word,slept,woke,unsigned(wakeTuned),is,is&kUfsFatalStatus);
}
