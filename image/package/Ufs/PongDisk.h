#pragma once
#include "PmosData.h"
extern "C" bool pong_data_probe(uint8_t *);
extern "C" bool pong_data_sector(bool,uint64_t,uint8_t *);
extern "C" bool pong_data_arm();
extern "C" unsigned pong_ufs_depth(void);
extern "C" void pong_ufs_copy_time(uint64_t);
extern "C" uint64_t pong_data_read(IOMemoryDescriptor *,uint64_t,uint64_t);

// A single 4 KiB scratch block, serialized with NativeRamBlock::gate.
// Activation never switches the backing medium after APFS has seen it.
struct PongDisk {
    uint8_t *scratch=nullptr;
    bool armed=false;
    bool failed=false;
    void probe() {
        if (pmos::optedIn(PE_boot_args())) {
            uint8_t *page=static_cast<uint8_t *>(IOMallocZero(pmos::sector));
            if (page && pong_data_probe(page)) {
                scratch=page;
                IOLog("PONG Data: marker + APFS valid, 136.875 GiB, awaiting verified root and Data selection\n");
                return;
            }
            if (page) IOFree(page,pmos::sector);
        }
        IOLog("PONG Data: RAM fallback, UFS writes disabled\n");
    }
    void release() {
        if (scratch) IOFree(scratch,pmos::sector);
        scratch=nullptr;
    }
    bool read(uint64_t n,uint8_t *p) { return pong_data_sector(false,n,p); }
    bool write(uint64_t n,uint8_t *p) { return armed && pong_data_sector(true,n,p); }
    bool select() {
        if (!scratch) return true;
        if (failed || !pong_data_arm()) return false;
        if (!armed) {
            armed=true;
            IOLog("PONG Data: verified root, FUA only [24983552,60864512)\n");
        }
        return true;
    }
    uint64_t io(IOMemoryDescriptor *buf,uint64_t pos,uint64_t bytes) {
        const bool out=buf->getDirection()==kIODirectionOut;
        if (failed || (out && !armed)) return 0;
        struct TimedBuffer {
            IOMemoryDescriptor *b;
            uint64_t readBytes(uint64_t at,void *p,uint64_t n) { return b->readBytes(at,p,n); }
            uint64_t writeBytes(uint64_t at,const void *p,uint64_t n) {
                const uint64_t t=mach_absolute_time();
                uint64_t copied=b->writeBytes(at,p,n);
                pong_ufs_copy_time(mach_absolute_time()-t);
                return copied;
            }
        } timed={buf};
        uint64_t done=(!out && pong_ufs_depth()) ? pong_data_read(buf,pos,bytes) :
                       pmos::transfer(&timed,*this,scratch,out,pos,bytes);
        if (done!=bytes) {
            failed=true;
            armed=false;
            IOLog("PONG Data: I/O failure, halted\n");
        }
        return done;
    }
};
