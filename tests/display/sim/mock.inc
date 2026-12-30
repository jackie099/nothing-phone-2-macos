namespace PongUsb {
uint64_t nowMs(){return timeMs;}
struct Frame { vector<unsigned> words; unsigned len; bool lp; uint64_t time; };
struct Map {
    unsigned reg[4096]={};
    vector<pair<unsigned,unsigned>> writes;
    vector<unsigned> fifo;
    vector<Frame> frames;
    int failure=0;
    unsigned failures=~0u; // how many starts fail
    std::function<bool(unsigned)> hit;
    bool open(uint64_t pa,unsigned bytes) {
        assert(bytes==0x4000);
        if (pa==0xaf08000) {
            reg[0x1000/4]=1u<<31;
            for (unsigned off:{0xa4,0x28,0x2c,0x38,0x04}) reg[off/4]=1;
        } else {
            assert(pa==0xae94000);
            reg[0]=0x20060000; reg[1]=0x1f5; reg[0x3c/4]=0x14000000;
            reg[0x84/4]=0x80000040; reg[0x4c/4]=8; reg[0x110/4]=0xa223aa03;
        }
        return true;
    }
    unsigned r(unsigned off) { assert(!(off&3) && off<sizeof reg && !gate.cold);
        // Kind 4: the FIFO setup reads back wrong, nothing is launched.
        if (off==0x15c && reg[off/4]==0x30006 && failure==4 && failures && (!hit || hit(fifo[0]))) { --failures; return 0; }
        return reg[off/4]; }
    void w(unsigned o,unsigned v) {
        assert(!gate.cold);
        writes.push_back({o,v});
        if (o==0x110) { assert(v==0xa222aa03); reg[o/4]&=~1; return; }
        if (o==0x17c) { fifo.push_back(v); return; }
        if (o==0x1ec && v) {assert(!(r(8)&2)); fifo.clear();}
        if (o==0x90) {
            assert(v==1 && r(0x15c)==0x30006 && !(r(0x110)&1) && (r(4)&4));
            assert(r(0x84)==0x80001044 && (r(0x3c)&0xf0000000)==0x10000000);
            assert(fifo.size()==2*((r(0x4c)+7)/8));
            frames.push_back({fifo,r(0x4c),bool(r(0x3c)&0x4000000),timeMs});
            // The gate may own the link only between two of our commands.
            if (dcs) assert(fifo.size()>=2 && (fifo[0]>>16)==0xc039);
            else assert(!pong_dpu_busy() && (get_state()==4));
            const int failure=!this->failure || (hit && !hit(fifo[0])) || !failures ? 0 : (--failures,this->failure);
            if (failure==1) reg[2]|=2;
            else if (failure!=2) reg[0x110/4]|=1;
            if (failure==3) reg[0x110/4]|=1<<24;
        }
        assert(o==4||o==0x1ec||o==0x90||o==0x15c||o==0x84||o==0x3c||o==0x4c);
        reg[o/4]=v;
    }
};
namespace PongSpmi {
constexpr unsigned kObsrvr=0xc440000,kCore=0xc400000,kCnfg=0xc42d000;
struct Window { int apid=0; unsigned off=0;
    // For Pmic.h, which nobody asks here.
    unsigned r(unsigned) {assert(false);return 0;}
    void w(unsigned,unsigned) {assert(false);}
    bool open(uint64_t a){ apid=int(a-kObsrvr)/0x20; assert(apid==41||apid==43); return true;} };
unsigned done(Window&) {assert(false);return 0;}
bool lookup(Window&,Window&,unsigned p,int&a,unsigned&o) {assert(p==0x13||p==0x18d);a=p==0x13?41:43;o=3;return true;}
bool read(Window&w,unsigned r,uint8_t&v) {
    if (w.apid==43) { v=r==4?0x10:r==5?0x10:r==0x10?(volUp?0:1):0xff; assert(v!=0xff); return true; }
    if (r==5) {v=9;return true;}
    assert(r==0x10);
    v=(held?0x80:0)|(volDown?0x40:0);
    return !observerFault;
}
}
}
