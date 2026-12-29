// Included by NativeUfs.cpp after PongTransport.inc. Only the selected Data
// object calls this interface. This file is the original path, one command at a time: it takes everything (gHost.slots.takeAll).
#include "PmosData.h"
extern "C" volatile int native_owner_root_accepted;

namespace {
static bool pongDataChecked;
static PongFlag pongDataSelected, pongDataArmed, pongDataFailed;
static bool bootDepthTried;
static void applyBootDepthLocked();
static bool pongDataHealthy() {
    return gHost.ready && !gHost.poisoned && gHost.blocks==pmos::capacity && !pongDataFailed;
}
static void countError() {
    IOLockLock(gHost.slots.lock);
    ++ioTime.errors;
    IOLockUnlock(gHost.slots.lock);
}
static void dataFailed() {
    pongDataFailed=true;
    countError();
}
}
extern "C" bool pong_data_probe(uint8_t *scratch) {
    if (!gHost.slots.lock || !scratch) return false;
    gHost.slots.takeAll();
    const bool ok=!pongDataChecked && pongDataHealthy() &&
        pmos::provisioned(PE_boot_args(),scratch,[](uint64_t lba,uint8_t *page) {
            if (hostRead4kLocked(0,lba,1)!=kIOReturnSuccess) return false;
            memcpy(page,gHost.virt+kDataOffset,pmos::sector);
            return true;
        });
    pongDataChecked=true;
    pongDataArmed=false;
    pongDataSelected=ok;
    gHost.writeLba=0;
    gHost.slots.giveAll();
    return ok;
}
// Called only after IOMedia selection and the signed root acceptance checkpoint.
extern "C" bool pong_data_arm() {
    if (!gHost.slots.lock) return false;
    gHost.slots.takeAll();
    const bool ok=pongDataSelected && pongDataHealthy() && native_owner_root_accepted==1 &&
                  pmos::optedIn(PE_boot_args());
    pongDataArmed=ok;
    // A repeated selection must never override a later sysctl downshift.
    if (ok && !bootDepthTried) {
        bootDepthTried=true;
        applyBootDepthLocked();
    }
    gHost.slots.giveAll();
    return ok;
}
extern "C" bool pong_data_sector(bool write,uint64_t rel,uint8_t *page) {
    if (!page || !gHost.slots.lock || rel>=pmos::dataBlocks) return false;
    const uint64_t lba=pmos::dataFirst+rel;
    gHost.slots.takeAll(); // urgent for everybody: 4 KiB, with the disk gate held
    bool ok=false;
    if (pongDataSelected && pongDataHealthy()) {
        if (!write) {
            ok=hostRead4kLocked(0,lba,1)==kIOReturnSuccess;
            if (ok) memcpy(page,gHost.virt+kDataOffset,pmos::sector);
        } else if (pongDataArmed && native_owner_root_accepted==1 && pmos::optedIn(PE_boot_args()) &&
                   pmos::writeRange(0,lba,1) && hostIdle(~0U)) {
            // Caller holds the disk gate across any partial-sector update.
            // One sector, FUA, no write-back and no unbounded flush or retry.
            const uint8_t cdb[10]={0x2a,8,uint8_t(lba>>24),uint8_t(lba>>16),
                                  uint8_t(lba>>8),uint8_t(lba),0,0,1,0};
            uint32_t scsi=0xffff;
            memcpy(gHost.virt+kDataOffset,page,pmos::sector);
            gRootDiagnostic.lba=lba;
            gHost.writeLba=lba;
            ok=hostScsiDir(0,cdb,sizeof(cdb),1,pmos::sector,1000000,&scsi)==kIOReturnSuccess && !scsi;
            gHost.writeLba=0;
        }
    }
    if (!ok) dataFailed();
    gHost.slots.giveAll();
    return ok;
}
