// SPDX-License-Identifier: BSD-2-Clause-Patent
// WCN6855 H4 transaction layer. See the in-tree pmOS btqca.c and hci_qca.c.
// The only retained discovery metrics are valid report and event counts.
namespace bt {
static unsigned le16(const uint8_t *b) { return b[0] | unsigned(b[1]) << 8; }
static unsigned length24(const uint8_t *b) { return le16(b+1) | unsigned(b[3]) << 16; }

struct Blobs {
    uint8_t *patch, *nvm;
    unsigned np, nn;
    static constexpr unsigned baudCode = 0x11;
    bool prepare() {
        if (np < 28 || patch[0] != 1 || length24(patch) != np-4 ||
            patch[14] > 3 || nn < 4 || length24(nvm) != nn-4) return false;
        unsigned off = nvm[0] == 4 ? 4 : 0;
        if (nn-off < 4 || nvm[off] != 2 || length24(nvm+off) > nn-off-4) return false;
        unsigned end = off + 4 + length24(nvm+off);
        off += 4;
        bool serial = false;
        while (off < end) {
            if (end-off < 12) return false;
            unsigned tag=le16(nvm+off), len=le16(nvm+off+2);
            off += 12;
            if (len > end-off) return false;
            if (tag == 2 && len != 6) return false;
            if (tag == 17) {
                if (len < 3 || serial) return false;
                nvm[off] |= 0x80; // IBS
                nvm[off+1] = baudCode;
                serial = true;
            }
            if (tag == 27) {
                if (!len) return false;
                nvm[off] |= 1;
            }
            off += len;
        }
        return serial;
    }
};

template<class Link>
struct Hci {
    Link &io;
    uint8_t data[255]{};
    unsigned size=0, event=0, segments=0, acks=0, reports=0, events=0;
    unsigned major=0, manufacturer=0, rom=0, gf=0, opcode=0, status=0;
    uint64_t deadline=0;
    bool scanning=false, skipped=false;
    // A timeout is benign only on an H4 packet boundary.
    int next(uint64_t until) {
        while (io.time() < until) {
            uint8_t b=0;
            int e=io.byte(b,until);
            if (e) return e;
            if (b==0xfd) {
                uint8_t ack=0xfc;
                if ((e=io.send(&ack,1))) return e;
                continue;
            }
            if (b==0xfe) continue;
            if (b==0xfc) { event=0; return 0; }
            if (b!=4) return EILSEQ;
            uint64_t finish=io.time()+150;
            if ((e=io.byte(b,finish))) return e==ETIMEDOUT?EILSEQ:e;
            event=b;
            if ((e=io.byte(b,finish))) return e==ETIMEDOUT?EILSEQ:e;
            size=b;
            for (unsigned i=0;i<size;i++)
                if ((e=io.byte(data[i],finish))) return e==ETIMEDOUT?EILSEQ:e;
            if (event==0x10) return EIO;
            if (scanning && event==0x3e && size && data[0]==2) {
                if (size<2 || !data[1]) return EILSEQ;
                unsigned pos=2;
                for (unsigned i=0;i<data[1];i++) {
                    if (size-pos<10 || data[pos+8]>31 || data[pos+8]>size-pos-10) return EILSEQ;
                    pos+=10+data[pos+8];
                }
                if (pos!=size) return EILSEQ;
                reports+=data[1]; ++events;
            }
            return 0;
        }
        return ETIMEDOUT;
    }
    int complete(unsigned op, unsigned ms=1200) {
        uint64_t end=io.time()+ms;
        for (;;) {
            int e=next(end);
            if (e) return e;
            if (event==0x0f && size>=4 && le16(data+2)==op && data[0]) {
                status=data[0]; return EIO;
            }
            if (event!=0x0e || size<3 || le16(data+1)!=op) continue;
            // FC48 may return just the opcode or a speed indication.
            if (op==0xfc48) return 0;
            if (size<4) return EILSEQ;
            if (skipped && op==0xfc00 && size==5 && data[4]==0x1e && data[3]) continue;
            status=data[3];
            return status?EIO:0;
        }
    }
    int command(unsigned op,const uint8_t *p=nullptr,unsigned n=0,bool wait=true) {
        if (n>255 || io.time()>=deadline) return ETIMEDOUT;
        opcode=op; status=0;
        uint8_t cmd[259]={1,uint8_t(op),uint8_t(op>>8),uint8_t(n)};
        if (n) memcpy(cmd+4,p,n);
        int e=io.send(cmd,n+4);
        return e||!wait?e:complete(op);
    }
    int version() {
        uint8_t sub=0x19;
        int e=command(0xfc00,&sub,1);
        if (e) return e;
        if (size!=18 || data[4]!=sub) return EILSEQ;
        rom=le16(data+12);
        gf=data[15];
        return ((rom&0xf0f)==0x201 && gf==0x12)?0:ENOTSUP;
    }
    int changeSpeed() {
        io.hold(true);
        uint8_t code=Blobs::baudCode;
        int e=command(0xfc48,&code,1,false);
        if (e) return e;
        io.delay(2);
        if ((e=io.fast())) return e;
        io.hold(false);
        e=complete(0xfc48,120);
        // Some ROMs omit the baud CC. Prove both directions before sending TLVs.
        if (e && e!=ETIMEDOUT) return e;
        io.delay(100);
        return version();
    }
    int download(const uint8_t *p,unsigned n,unsigned mode) {
        skipped=mode&1;
        uint8_t block[245]={0x1e};
        while (n) {
            unsigned k=n>243?243:n;
            block[1]=uint8_t(k);
            memcpy(block+2,p,k);
            bool ack=n==k || !(mode&1);
            int e=command(0xfc00,block,k+2,ack);
            if (e) return e;
            if (ack) {
                if (size!=5 || data[4]!=0x1e) return EILSEQ;
                ++acks;
            } else {
                // Some revisions report progress even in skip mode.
                for (unsigned i=0;i<8 && io.pending();i++) {
                    if ((e=next(io.time()+5))) return e;
                    if (event==0x0e && size==5 && le16(data+1)==0xfc00 &&
                        data[4]==0x1e && !data[3]) return EILSEQ;
                }
            }
            ++segments;
            p+=k; n-=k;
            if (!(segments%32)) io.delay(1);
        }
        return 0;
    }
    int wake() {
        uint8_t b=0xfd;
        for (unsigned i=0;i<10;i++) {
            int e=io.send(&b,1);
            if (e) return e;
            uint64_t end=io.time()+30;
            while (!(e=next(end))) if (!event) return 0;
            if (e!=ETIMEDOUT) return e;
        }
        return ETIMEDOUT;
    }
    int run(Blobs *fw,const uint8_t *identity=nullptr) {
        deadline=io.time()+25000;
        io.stage(3);
        int e=version();
        if (e || !fw) return e;
        io.stage(4);
        if ((e=changeSpeed())) return e;
        io.stage(5);
        if ((e=download(fw->patch,fw->np,fw->patch[14]))) return e;
        io.delay(10);
        io.stage(6);
        if ((e=download(fw->nvm,fw->nn,0))) return e;
        const uint8_t quiet[]={0x14,0};
        if ((e=command(0xfc17,quiet,2)) || (e=command(0x0c03))) return e;
        io.stage(7);
        if ((e=wake())) return e;
        // QCA FC14 takes network order. No version test, masks or scan
        // after boot on the native path. The daemon owns all subsequent HCI.
        if (identity) return command(0xfc14,identity,6);
        if ((e=command(0x1001))) return e;
        if (size!=12 || !data[4]) return EILSEQ;
        major=data[4]; manufacturer=le16(data+8);
        io.stage(8);
        // Command Complete, Command Status, Hardware Error, LE Meta Event.
        const uint8_t mask[]={0,0xe0,0,0,0,0,0,0x20}, le[]={2,0,0,0,0,0,0,0};
        const uint8_t params[]={0,0x60,0,0x30,0,0,0}; // passive, 60/30 ms
        const uint8_t on[]={1,1}, off[]={0,0};
        if ((e=command(0x0c01,mask,8)) || (e=command(0x2001,le,8)) ||
            (e=command(0x200b,params,7)) || (e=command(0x200c,on,2))) return e;
        scanning=true;
        uint64_t end=io.time()+5000;
        while (!(e=next(end))) {}
        if (e!=ETIMEDOUT) return e;
        e=command(0x200c,off,2);
        scanning=false;
        return e;
    }
};
}
