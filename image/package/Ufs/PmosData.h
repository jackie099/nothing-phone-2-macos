// PONG only. Validate offline provisioning before publishing the optional Data device.
#pragma once
#include "PmosGate.h"
namespace pmos {
constexpr uint64_t marker = dataFirst - 1;
constexpr uint64_t dataBlocks = dataEnd - dataFirst;
constexpr uint64_t dataBytes = dataBlocks * sector;
constexpr uint8_t identity[] = {
    'P','N','G','D','A','T','A','2',
    // Assignment UUID, APFS container UUID, owner Data volume UUID (canonical byte order).
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00   // yours: docs/your-own-phone.md
};
inline uint16_t le16(const uint8_t *p) { return p[0] | uint16_t(p[1])<<8; }
inline uint32_t le32(const uint8_t *p) { return le16(p) | uint32_t(le16(p+2))<<16; }
inline uint64_t le64(const uint8_t *p) { return le32(p) | uint64_t(le32(p+4))<<32; }
inline bool same(const uint8_t *p,const uint8_t *q,unsigned n) {
    for (unsigned i=0;i<n;++i) if (p[i]!=q[i]) return false;
    return true;
}
// No implicit integer, suffix, repeated option, runtime knob or alternate spelling.
inline bool optedIn(const char *args) {
    if (!args) return false;
    const char opt[] = "pong-data-ufs=1";
    unsigned matches=0;
    for (unsigned i=0;i<1024;) {
        if (!args[i]) return matches==1;
        if (args[i]==' ' || args[i]=='\t') { ++i; continue; }
        const unsigned from=i;
        while (i<1024 && args[i] && args[i]!=' ' && args[i]!='\t') ++i;
        unsigned n=0;
        while (from+n<i && opt[n] && args[from+n]==opt[n]) ++n;
        if (n>=sizeof(opt)-3) {
            if (n!=sizeof(opt)-1 || i-from!=n || ++matches!=1) return false;
        }
    }
    return false;
}
inline bool marked(const uint8_t *p) {
    return p && same(p,identity,sizeof(identity)) && le64(p+56)==dataFirst &&
           le64(p+64)==dataBlocks && le64(p+72)==imageBytes && le64(p+80)==sector &&
           zeros(p+88,sector-88);
}
inline bool checksummed(const uint8_t *p) {
    uint64_t a=0,b=0;
    for (unsigned i=8;i<sector;i+=4) { a+=le32(p+i); b+=a; }
    const uint64_t m=0xffffffffULL, x=m-(a+b)%m;
    return le32(p)==x && le32(p+4)==m-(a+x)%m;
}
inline bool container(const uint8_t *p) {
    // diskutil relocates and expands both checkpoint areas and increases
    // max_file_systems. Refuse tree-encoded rings and the old 8-slot seed.
    const uint32_t desc=le32(p+104), data=le32(p+108), maxFs=le32(p+180);
    const uint64_t d=le64(p+112), a=le64(p+120);
    return checksummed(p) && le64(p+8)==1 && le64(p+16)>=5 && le64(p+24)==0x80000001 &&
        le32(p+32)==0x4253584e && le32(p+36)==sector && le64(p+40)==dataBlocks &&
        same(p+72,identity+24,16) && desc>8 && desc<=8192 &&
        inside(d,desc,1,dataBlocks) && inside(a,data,1,dataBlocks) &&
        (d+desc<=a || a+data<=d) && maxFs>1 && maxFs<=100 &&
        le64(p+184)==1026 && zeros(p+192,99*8);
}
// Only a native diskutil-grown single-volume assignment. No metadata
// address can escape the Data region, even on a damaged checkpoint.
template<class Read> bool provisioned(const char *args,uint8_t *buf,Read read) {
    if (!optedIn(args) || !buf || !read(marker,buf) || !marked(buf)) return false;
    constexpr uint8_t old[]={'P','N','G','D','A','T','A','1'};
    constexpr uint64_t oldMarker=23410687;
    static_assert(oldMarker>=first+imageBytes/sector && oldMarker<marker,"old marker");
    if (!read(oldMarker,buf) || same(buf,old,sizeof(old))) return false;
    auto fetch=[&](uint64_t block) { return block<dataBlocks && read(dataFirst+block,buf); };
    if (!fetch(0) || !container(buf)) return false;
    const uint64_t initial=le64(buf+16), descBase=le64(buf+112), dataBase=le64(buf+120);
    const uint32_t slots=le32(buf+104), dataSize=le32(buf+108), maxFs=le32(buf+180);
    uint64_t xid=0,omap=0;
    for (unsigned i=0;i<slots;++i) {
        const uint64_t at=descBase+i;
        if (!fetch(at)) return false;
        if (zeros(buf,sector)) continue;
        if (!checksummed(buf)) return false;
        if (le64(buf+24)==0x4000000c && le64(buf+8)==at) continue; // checkpoint map
        if (le32(buf+32)!=0x4253584e) return false;
        const uint64_t tx=le64(buf+16);
        if (!tx || tx==xid) return false;
        if (tx>=initial) {
            if (!container(buf) || le64(buf+112)!=descBase || le64(buf+120)!=dataBase ||
                le32(buf+104)!=slots || le32(buf+108)!=dataSize || le32(buf+180)!=maxFs) return false;
            if (tx>xid) {
                xid=tx;
                omap=le64(buf+160);
            }
        }
    }
    if (!xid || !fetch(omap) || !checksummed(buf) || le64(buf+8)!=omap ||
        !le64(buf+16) || le64(buf+16)>xid || le64(buf+24)!=0x4000000b) return false;
    const uint64_t tree=le64(buf+48);
    if (!fetch(tree) || !checksummed(buf) || le64(buf+8)!=tree || !le64(buf+16) || le64(buf+16)>xid ||
        le32(buf+24)!=0x40000002 || le32(buf+28)!=11 || le32(buf+32)!=7 ||
        le32(buf+36)!=1 || le16(buf+40)!=0) return false;
    const unsigned table=le16(buf+42), key=56+table+le16(buf+56), back=le16(buf+58);
    if (table<4 || key+16>sector-40 || back<16 || back>sector-40 || key+16>sector-40-back)
        return false;
    const uint8_t *val=buf+sector-40-back;
    const uint64_t volume=le64(val+8), vxid=le64(buf+key+8);
    if (le64(buf+key)!=1026 || !vxid || vxid>xid || le32(val)!=0 || le32(val+4)!=sector)
        return false;
    return fetch(volume) && checksummed(buf) && le64(buf+8)==1026 && le64(buf+16)==vxid &&
           le32(buf+24)==13 && le32(buf+32)==0x42535041 && same(buf+240,identity+40,16);
}

// Run with the disk gate held. No trim, cache, or concurrent read-modify-write.
// Any request failure latches the persistent device offline for writes.
// `from` is where the transfer starts in the buffer, for a piece of a request.
template<class Buffer,class Device>
uint64_t transfer(Buffer *b,Device &d,uint8_t *page,bool write,uint64_t pos,uint64_t bytes,uint64_t from=0) {
    if (!b || !page || !inside(pos,bytes,0,dataBytes)) return 0;
    uint64_t done=0;
    while (done<bytes) {
        uint64_t index=(pos+done)/sector;
        unsigned skip=(pos+done)%sector, take=sector-skip;
        if (take>bytes-done) take=unsigned(bytes-done);
        if ((!write || take!=sector) && !d.read(index,page)) break;
        if (write) {
            if (b->readBytes(from+done,page+skip,take)!=take || !d.write(index,page)) break;
        } else if (b->writeBytes(from+done,page+skip,take)!=take) break;
        done+=take;
    }
    return done;
}

// A write in runs of whole sectors (d.extent). A partial first or last sector keeps the read-modify-write above. Runs go out one
// after the other in ascending order, each starts only when the one before is on the medium, and the first failure ends the request.
template<class Buffer,class Device>
uint64_t transferRuns(Buffer *b,Device &d,uint8_t *page,uint64_t pos,uint64_t bytes) {
    if (!b || !page || !inside(pos,bytes,0,dataBytes)) return 0;
    uint64_t done=0;
    while (done<bytes) {
        const uint64_t at=pos+done, skip=at%sector;
        uint64_t take=bytes-done;
        bool ok;
        if (skip || take<sector) {
            if (take>sector-skip) take=sector-skip;
            ok=transfer(b,d,page,true,at,take,done)==take;
        } else {
            if (take>uint64_t(maxBlocks)*sector) take=uint64_t(maxBlocks)*sector;
            take-=take%sector;
            ok=d.extent(b,done,at/sector,unsigned(take/sector));
        }
        if (!ok) break;
        done+=take;
    }
    return done;
}
}
