// board/package/Ufs/ for pong only. No firmware, disk or boot-arg range inputs.
#pragma once
#include <stdint.h>
#ifndef PONG_LAYOUT_IS_MINE
#error "Block numbers of ONE phone. The kernel writes there without looking at partition names: put in those of your phone first, docs/your-own-phone.md"
#endif
namespace pmos {
constexpr uint64_t first = 18692096, end = 60884987, capacity = 60884992;
constexpr uint32_t sector = 4096, maxBlocks = 256;
constexpr uint64_t imageBytes = 17603493888ULL; // this 26C5035r six-entry layout only
static_assert(first < end && end < capacity && end <= UINT32_MAX, "LUN0 geometry");
inline bool inside(uint64_t lba, uint64_t count, uint64_t lo, uint64_t hi) {
    return count && lba >= lo && lba < hi && count <= hi - lba;
}
inline bool readRange(uint64_t lun, uint64_t lba, uint64_t count) {
    return !lun && count <= maxBlocks && inside(lba, count, first, end);
}
// 24 GiB root slot (last block is the read-only assignment marker).
// Fill through the last complete 128 MiB chunk. Never use the tail or GPT.
constexpr uint64_t dataFirst=24983552, dataEnd=60864512;
static_assert(sector==4096 && (end-first)*sector==0x283cffb000ULL &&
              imageBytes%sector==0 && first+imageBytes/sector==22989824 &&
              dataFirst==first+24ULL*262144 && dataFirst-1>first+imageBytes/sector &&
              dataEnd==dataFirst+1095ULL*32768 && end-dataEnd==20475, "Data bounds");
inline bool writeRange(uint64_t lun,uint64_t lba,uint64_t count) {
    return count==1 && readRange(lun,lba,count) && inside(lba,count,dataFirst,dataEnd);
}
inline uint32_t be(const uint8_t *p) {
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
inline bool zeros(const uint8_t *p, unsigned n) {
    for (unsigned i=0; i<n; ++i) if (p[i]) return false;
    return true;
}
// Batched writes (PongWriteIO.inc). First the whole run, before anything is built, then every final 32-byte request against
// the part of the run that belongs to its slot: LUN 0, WRITE(10) with FUA and no other option, and nothing in the unused bytes.
inline bool writeExtent(uint64_t lun,uint64_t lba,uint64_t count) {
    return readRange(lun,lba,count) && inside(lba,count,dataFirst,dataEnd);
}
inline __attribute__((noinline)) bool batchWriteOK(const uint8_t *u,unsigned tag,uint64_t lba,uint64_t count) {
    return u && tag<32 && writeExtent(0,lba,count) && u[0]==1 && u[1]==0x20 && !u[2] && u[3]==tag && zeros(u+4,8) &&
           be(u+12)==count*sector && u[16]==0x2a && u[17]==8 && be(u+18)==lba && !u[22] &&
           ((unsigned(u[23])<<8)|u[24])==count && zeros(u+25,7);
}
// Preflight before copying CDB. "online" is set only after a matching capacity reply.
// The one non-LUN0 command: START STOP UNIT, POWER CONDITION = ACTIVE, to the UFS Device W-LUN (UPIU LUN 0xD0), no
// data, before the capacity check. ABL leaves the device in UFS-PowerDown (bCurrentPowerMode 0x33, r20); Linux and
// the original pong transport send exactly this CDB. It changes the power state only, never medium contents.
constexpr uint8_t deviceWlun = 0xd0;
inline bool wakeCdb(const uint8_t *c) {
    return c && c[0] == 0x1b && !c[1] && !c[2] && !c[3] && c[4] == 0x10 && !c[5];
}
inline bool cdbOK(uint64_t lun, const uint8_t *c, unsigned len,
                  unsigned dir, uint32_t bytes, bool online, uint64_t writeLba=0) {
    if (lun == deviceWlun) return !online && len == 6 && !dir && !bytes && wakeCdb(c);
    if (lun || !c || (len != 6 && len != 10)) return false;
    if (!online) {
        if (len == 6) return !dir && !bytes && zeros(c, 6); // TUR
        return dir == 2 && bytes == 8 && c[0] == 0x25 && zeros(c+1, 9); // RC10, PMI=0
    }
    if (dir==1) {
        return len==10 && c[0]==0x2a && c[1]==8 && !c[6] && !c[9] &&
               writeRange(lun,writeLba,(unsigned(c[7])<<8)|c[8]) &&
               be(c+2)==writeLba && bytes==sector;
    }
    if (len != 10 || dir != 2 || c[0] != 0x28 || c[1] || c[6] || c[9]) return false;
    const unsigned count = (unsigned(c[7])<<8) | c[8];
    return readRange(lun, be(c+2), count) && bytes == count * sector;
}
// Validate the entire serialized 32-byte request, including the tag and unused bytes.
// NOP and exactly READ ATTRIBUTE power-mode have no SCSI target and no data phase.
inline bool packetOK(const uint8_t *u, unsigned dir, uint32_t bytes, bool online, uint64_t writeLba=0) {
    if (u && u[2] == deviceWlun) // COMMAND UPIU, no flags, tag 0, no data, the 6-byte wake CDB, all else zero
        return !online && u[0] == 1 && !u[1] && !dir && !bytes && zeros(u+3, 13) &&
               wakeCdb(u+16) && zeros(u+22, 10);
    if (!u || u[2]) return false;
    if (u[0] == 1)
        return u[1] == (dir == 2 ? 0x40 : dir == 1 ? 0x20 : 0) && zeros(u+3, 9) &&
               be(u+12) == bytes && zeros(u+26, 6) &&
               cdbOK(u[2], u+16, u[16] ? 10 : 6, dir, bytes, online, writeLba) &&
               (u[16] || zeros(u+22, 4));
    if (online || dir || bytes || u[1] || u[3] != 1) return false;
    if (!u[0]) return zeros(u+4, 28);
    return u[0] == 0x16 && !u[4] && u[5] == 1 && zeros(u+6, 6) &&
           u[12] == 3 && u[13] == 2 && zeros(u+14, 18);
}
}
