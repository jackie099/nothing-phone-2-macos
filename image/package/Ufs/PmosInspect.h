// board/package/Ufs/ md0 only. Include after PmosGate.h. Supply readOne(absoluteLba, dst)
// and a console logger. Scratch is a private 4096-byte buffer, never the DMA payload.
#pragma once
namespace pmos {
inline uint32_t little(const uint8_t *a) {
    return uint32_t(a[0]) | uint32_t(a[1])<<8 | uint32_t(a[2])<<16 | uint32_t(a[3])<<24;
}
inline uint64_t wide(const uint8_t *a) {
    return little(a) | uint64_t(little(a+4))<<32;
}
inline uint32_t crcStep(uint32_t c, const uint8_t *p, unsigned n) {
    while (n--) {
        c ^= *p++;
        for (unsigned b=0;b<8;b++) c=(c>>1) ^ ((c&1) ? 0xedb88320U : 0U);
    }
    return c;
}
template<class Read, class Log>
bool inspect(uint8_t *p, Read readOne, Log log) {
    constexpr uint64_t limit = end-first;
    auto fetch = [&](uint64_t rel) {
        if (rel >= limit || !readOne(first+rel, p)) return false;
        log("pmos rel=%llu abs=%llu crc32=%08x\n", (unsigned long long)rel,
            (unsigned long long)(first+rel), ~crcStep(~0U,p,sector));
        return true;
    };
    if (!fetch(0)) return false;
    if (wide(p)==0x544f4f52474e4853ULL) {
        log("inner SHNGROOT v=%u entries=%u bytes=%llu (unverified)\n",
            little(p+8),little(p+12),(unsigned long long)wide(p+16));
        return false;
    }
    if (p[510]!=0x55 || p[511]!=0xaa) return false;
    const uint8_t *m=p+446;
    uint64_t base=0, length=0;
    if (m[4]==0xee) { // inner GPT, 4 KiB LBAs only, validate both CRCs before use
        if (!fetch(1) || wide(p)!=0x5452415020494645ULL || little(p+8)!=0x10000 ||
            wide(p+24)!=1 || little(p+12)!=92 || little(p+20)) return false;
        uint32_t check=little(p+16);
        for(unsigned i=16;i<20;++i) p[i]=0;
        if (~crcStep(~0U,p,92)!=check) return false;
        uint64_t back=wide(p+32), lo=wide(p+40), hi=wide(p+48), table=wide(p+72);
        uint32_t n=little(p+80), expected=little(p+88);
        if (!n || n>128 || little(p+84)!=128 || hi<lo || hi>=back || back>=limit ||
            !inside(table,(n+31)/32,2,lo)) return false;
        uint32_t crc=~0U;
        for (unsigned i=0;i<n;i+=32) {
            if (!fetch(table+i/32)) return false;
            crc=crcStep(crc,p,128*(n-i<32 ? n-i : 32));
            if (!i) {
                base=wide(p+32);
                uint64_t last=wide(p+40);
                if (zeros(p,16) || base<lo || last<base || last>hi) return false;
                length=last-base+1;
            }
        }
        if (~crc!=expected) return false;
    } else if (m[4]==0x83) { // conventional first Linux MBR entry
        base=little(m+8); length=little(m+12);
    } else return false;
    if (!inside(base,length,1,limit) || !fetch(base)) return false;
    const uint8_t *sb=p+1024;
    unsigned magic=unsigned(sb[56]) | unsigned(sb[57])<<8;
    log("inner #1 rel=%llu count=%llu ext magic=%04x blocks_lo=%u log_block=%u\n",
        (unsigned long long)base,(unsigned long long)length,magic,little(sb+4),little(sb+24));
    return magic==0xef53; // ext-family signature only, compare with the offline image
}
}
