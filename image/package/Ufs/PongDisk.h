#pragma once
#include "PmosData.h"
#include "PongTurn.h"
extern "C" bool pong_data_probe(uint8_t *);
extern "C" bool pong_data_sector(bool,uint64_t,uint8_t *);
extern "C" bool pong_data_arm();
extern "C" unsigned pong_ufs_depth(void);
extern "C" void pong_ufs_copy_time(uint64_t);
extern "C" uint64_t pong_data_read(IOMemoryDescriptor *,uint64_t,uint64_t,unsigned);
extern "C" unsigned pong_ufs_write(void);
extern "C" unsigned pong_data_extent(IOMemoryDescriptor *,uint64_t,uint64_t,unsigned,unsigned,unsigned);
extern "C" bool pong_memvote_disk(void); // package/Gpu/PongMemVote.h
extern "C" void pong_memvote_ufs_done(void);
class IOService;
extern "C" void pong_storage_priorities(IOService *); // NativeUfs.cpp
// This link drops frames when DRAM is slow (Linux patch 0154). Fast DRAM from before the first command of a request until 500 ms after its
// last answer. Waits for it (about 0.1 ms after a pause) when the memory may be at its slowest, kern.pong_memvote_floor=1.
struct PongFastMemory {
    PongFastMemory() { pong_memvote_disk(); }
    ~PongFastMemory() { pong_memvote_ufs_done(); }
    PongFastMemory(const PongFastMemory &)=delete;
    PongFastMemory &operator=(const PongFastMemory &)=delete;
};

// A single 4 KiB scratch block, serialized with NativeRamBlock::gate. Batched reads need neither.
// Activation never switches the backing medium after APFS has seen it.
struct PongDisk {
    uint8_t *scratch=nullptr;
    bool armed=false;
    bool failed=false;
    unsigned slots=0; // kern.pong_ufs_write, read once per write
    unsigned urgency=0; // of the write that has the gate
    PongTurn turn;    // who writes next, taken before the gate
    void probe() {
        if (pmos::optedIn(PE_boot_args())) {
            uint8_t *page=static_cast<uint8_t *>(IOMallocZero(pmos::sector));
            if (page && turn.make() && pong_data_probe(page)) {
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
    template<class Buffer> bool extent(Buffer *b,uint64_t at,uint64_t n,unsigned blocks) {
        for (unsigned done=0; done<blocks;) { // in as many pieces as there are commands free
            const unsigned k=armed ? pong_data_extent(b->b,at+uint64_t(done)*pmos::sector,n+done,blocks-done,slots,urgency) : 0;
            if (!k) return false;
            done+=k;
        }
        return true;
    }
    bool select() {
        if (!scratch) return true;
        if (stopped() || !pong_data_arm()) return false;
        if (!armed) {
            armed=true;
            IOLog("PONG Data: verified root, FUA only [24983552,60864512)\n");
        }
        return true;
    }
    // One request, from any thread. Batched reads go side by side, also beside a write. Everything else goes one after the other. *gated: when the wait for the gate was over.
    uint64_t request(IOLock *gate,IOMemoryDescriptor *buf,uint64_t pos,uint64_t bytes,unsigned priority,uint64_t *gated) {
        const bool alone=buf->getDirection()==kIODirectionOut || !pong_ufs_depth();
        if (alone) { turn.take(PongTurn::of(priority)); IOLockLock(gate); urgency=PongTurn::of(priority); }
        *gated=mach_absolute_time();
        const uint64_t done=alone ? io(buf,pos,bytes) : read(buf,pos,bytes,PongTurn::of(priority));
        if (alone) { IOLockUnlock(gate); turn.give(); }
        return done;
    }
    uint64_t read(IOMemoryDescriptor *buf,uint64_t pos,uint64_t bytes,unsigned how) {
        if (stopped()) return 0;
        const PongFastMemory fast;
        const uint64_t done=pong_data_read(buf,pos,bytes,how);
        return done==bytes ? done : halt(done);
    }
    bool stopped() { return __atomic_load_n(&failed,__ATOMIC_ACQUIRE); }
    uint64_t halt(uint64_t done) {
        __atomic_store_n(&failed,true,__ATOMIC_RELEASE); // no write starts any more, and pongDataFailed stops the one that may be running
        IOLog("PONG Data: I/O failure, halted\n");
        return done;
    }
    uint64_t io(IOMemoryDescriptor *buf,uint64_t pos,uint64_t bytes) {
        const bool out=buf->getDirection()==kIODirectionOut;
        if (stopped() || (out && !armed)) return 0;
        const PongFastMemory fast;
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
        slots=out ? pong_ufs_write() : 0;
        uint64_t done=slots ? pmos::transferRuns(&timed,*this,scratch,pos,bytes) :
                       pmos::transfer(&timed,*this,scratch,out,pos,bytes);
        if (done!=bytes) { armed=false; halt(done); }
        return done;
    }
};
