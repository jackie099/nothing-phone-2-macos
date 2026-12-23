// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single owner on the radio thread. H4 framing never relies on tty write
// boundaries. Only a complete frame can cross into a different queue.
namespace bt {
enum Stat { Overlay,Commands,Events,AclTx,AclRx,ScanOn,Advertising,Inquiry,
    Results,Complete,Errors,LastOp,FailedOp,Status,Wake,Paced,Result,
    EarlyAddress,Faults,StatCount };
static unsigned counts[StatCount];
static void record(Stat i,unsigned n) { __atomic_store_n(&counts[i],n,__ATOMIC_RELEASE); }
static void bump(Stat i) { __atomic_fetch_add(&counts[i],1u,__ATOMIC_RELAXED); }

// The last advertising, connection and encryption steps plus every failed
// command, for kern.pong_bt_trace. Codes only: no address, key, name or data.
// Written by the radio thread. One row is one 64-bit store.
enum Row { Command=1,Answer,Notice };
static constexpr unsigned noHandle=0xfff;
static uint64_t rows[BT_TRACE_ROWS];
static unsigned rowCount;
static void trace(uint64_t ms,Row row,unsigned code,unsigned handle,unsigned value) {
    uint64_t v=uint64_t(row)<<60|(ms/10&0xffffff)<<36|uint64_t(code&0xffff)<<20|
        (handle&0xfff)<<8|(value&255);
    unsigned n=__atomic_load_n(&rowCount,__ATOMIC_RELAXED);
    __atomic_store_n(&rows[n%BT_TRACE_ROWS],v,__ATOMIC_RELAXED);
    __atomic_store_n(&rowCount,n+1,__ATOMIC_RELEASE);
}
// Which commands are traced, and where their parameters keep the handle.
enum Slot { Untraced,Plain,Set,Enable,Link };
static Slot slot(unsigned op) {
    switch (op) {
    case 0x2035: case 0x2036: case 0x207f: case 0x2037: case 0x2038: case 0x203c: return Set;
    case 0x2039: return Enable;
    case 0x0c03: case 0x0405: case 0x2005: case 0x2006: case 0x200a: case 0x200d: case 0x200e:
    case 0x203d: case 0x2043: case 0x2085: return Plain;
    case 0x0406: case 0x0411: case 0x0413: case 0x2013: case 0x2019: case 0x201a: case 0x201b:
    case 0x2022: case 0x2032: return Link;
    }
    return Untraced;
}

// Advertising sets the controller has. macOS refreshes the random address of
// all its sets as soon as it has one, before it created any of them, and the
// controller must refuse that with 0x42. macOS sends the address again after
// the parameters of each set it starts, so nothing is lost and nothing needs
// a translation. These refusals are counted apart from real errors.
struct Sets {
    uint64_t made;
    struct { uint16_t op,handle; } sent[8];
    unsigned n;
    void command(unsigned op,unsigned handle) {
        if (n==8) { memmove(sent,sent+1,7*sizeof(*sent)); --n; }
        sent[n].op=uint16_t(op); sent[n++].handle=uint16_t(handle);
    }
    // The set that an answer belongs to. Answers to one opcode come in order.
    unsigned answer(unsigned op) {
        for (unsigned i=0;i<n;i++) if (sent[i].op==op) {
            unsigned handle=sent[i].handle;
            memmove(sent+i,sent+i+1,(n-i-1)*sizeof(*sent)); --n;
            return handle;
        }
        return noHandle;
    }
    bool known(unsigned handle) const { return handle>63 || (made>>handle&1); }
    void done(unsigned op,unsigned handle) {
        uint64_t bit=handle<64?1ull<<handle:0;
        if (op==0x2036 || op==0x207f) made|=bit;
        else if (op==0x203c) made&=~bit;
        else if (op==0x203d) made=0;
        else if (op==0x0c03) { made=0; n=0; }
    }
};

struct Frame {
    uint8_t p[16384+5];
    unsigned used,need,client;
    void reset(unsigned id) { used=0; need=1; client=id; }
    bool done() const { return used==need; }
    int advance(unsigned n,bool tx) {
        used+=n;
        if (!done()) return 0;
        if (used==1) {
            if (p[0]<1 || p[0]>5 || p[0]==(tx?4:1)) return EILSEQ;
            need=p[0]==4?3:(p[0]==1||p[0]==3)?4:5;
        } else {
            unsigned header=p[0]==4?3:(p[0]==1||p[0]==3)?4:5;
            if (used==header) {
                unsigned len=header==5?(le16(p+3)&(p[0]==5?16383:65535)):p[header-1];
                if (len>sizeof(p)-header) return EMSGSIZE;
                need+=len;
            }
        }
        return 0;
    }
    void event(Sets &sets,uint64_t ms) {
        if (p[0]==2) bump(AclRx);
        if (p[0]!=4) return;
        bump(Events);
        if (p[1]==0x3e && used>=5 && (p[3]==2 || p[3]==13)) bump(Advertising);
        if (p[1]==2 || p[1]==0x22 || p[1]==0x2f) bump(Results);
        if (used>=7 && (p[1]==14 || p[1]==15)) {
            unsigned op=le16(p+(p[1]==14?4:5)), st=p[p[1]==14?6:3];
            Slot kind=slot(op);
            unsigned handle=kind==Set || kind==Enable?sets.answer(op):noHandle;
            if (st || kind) trace(ms,Answer,op,handle,st);
            if (st==0x42 && op==0x2035 && !sets.known(handle)) bump(EarlyAddress);
            else if (st) { bump(Errors);record(FailedOp,op);record(Status,st); }
            else { bump(Complete);sets.done(op,handle); }
        } else notice(ms);
    }
    // Link events. Only the status, the handle and one number are kept.
    void notice(uint64_t ms) const {
        unsigned code=p[1];
        auto row=[&](unsigned size,unsigned handle,unsigned value) {
            if (used>=size) trace(ms,Notice,code,handle?le16(p+handle)&0xfff:noHandle,p[value]);
        };
        switch (code) {
        case 0x03: row(6,4,3); break;               // connected: status
        case 0x05: row(7,4,p[3]?3:6); break;        // disconnected: reason
        case 0x06: case 0x30: row(6,4,3); break;    // authenticated, key refreshed
        case 0x08: case 0x59: row(7,4,p[3]?3:6); break; // encryption: 0 off
        case 0x10: case 0x36: row(4,0,3); break;    // hardware error, pairing done
        case 0x3e:
            if (used<4) break;
            code=0x3e00|p[3];
            switch (p[3]) {
            case 0x01: case 0x0a: case 0x29: row(7,5,4); break; // connected
            case 0x03: case 0x0c: row(7,5,4); break;            // interval, PHY
            case 0x05: row(6,4,3); break;                       // key wanted
            case 0x07: row(8,4,6); break;                       // data length
            case 0x12: row(8,6,4); break;                       // set ended
            }
        }
    }
    // QcaBluetooth's coex policy. While en1 has carrier, cap an LE scan
    // window at 10ms and its duty at 10% passive / 20% active per PHY.
    static void put(uint8_t *b,unsigned v) { b[0]=uint8_t(v); b[1]=uint8_t(v>>8); }
    void pace(unsigned off) {
        unsigned window=le16(p+off+3),interval=le16(p+off+1);
        if (window<4 || window>interval || p[off]>1) return;
        unsigned bounded=window>16?16:window;
        unsigned minimum=bounded*(p[off]?5:10);
        if (bounded==window && interval>=minimum) return;
        put(p+off+3,bounded); if (interval<minimum) put(p+off+1,minimum);
        bump(Paced);
    }
    void outbound(bool coexist,Sets &sets,uint64_t ms) {
        if (p[0]==2) bump(AclTx);
        if (p[0]!=1) return;
        unsigned op=le16(p+1);
        record(LastOp,op);bump(Commands);
        Slot kind=slot(op);
        unsigned handle=noHandle,value=0;
        if (kind==Set && used>4) handle=p[4];
        if (kind==Enable && used>4) { value=p[4]; if (used>6 && p[5]) handle=p[6]; }
        if (kind==Link && used>5) { handle=le16(p+4)&0xfff; if (op==0x0406 && used>6) value=p[6]; }
        if (op==0x200a && used>4) value=p[4];
        if (kind) trace(ms,Command,op,handle,value);
        if (kind==Set || kind==Enable) sets.command(op,handle);
        if (op==0x0401) bump(Inquiry);
        if ((op==0x200c || op==0x2042) && used>4 && p[4]) bump(ScanOn);
        if (!coexist) return;
        if (op==0x200b && used==11) pace(4);
        if (op==0x2041 && used>=12 && (p[6]==1 || p[6]==4 || p[6]==5) &&
            used==(p[6]==5?17u:12u)) {
            pace(7);
            if (used==17) pace(12);
        }
    }
};

struct Stream {
    Frame rx,tx;
    Sets sets;
    bool awake,held;
    unsigned tries,lastClient;
    uint64_t retry,idle,rxDeadline;
    void start(uint64_t t) {
        rx.reset(0); tx.reset(0);
        awake=true; // bring-up completed an IBS wake
        idle=t+2000;
    }
    // How long the thread may sleep if neither side brings anything. 0: it has to look by itself all the time, for room in the queue.
    unsigned rest(uint64_t t,unsigned most) const {
        if (held) return 0;
        uint64_t until=t+most;
        auto by=[&](uint64_t when) { if (when<until) until=when; };
        if (rx.used) by(rxDeadline);
        if (awake) by(idle);
        else if (tx.done()) by(retry);
        return until>t?unsigned(until-t):1;
    }
    template<class Link>
    int pump(Link &io,unsigned client,bool coexist,bool &work) {
        unsigned budget=512;
        work=false;
        if (client!=lastClient) {
            tx.reset(client); lastClient=client;
            // Finish draining any old RX packet, preserving its session id.
        }
        // A client that reads nothing for a while keeps RFR deasserted, like any
        // serial port. It is not a fault: bt_give drops the frame if it closes.
        if (held && bt_give(rx.client,rx.p,rx.used)) {
            held=false; io.hold(false); rx.reset(client);
        }
        // Keep sending meanwhile. An IBS wake needs an answer, so not then.
        if (held && !awake) return 0;
        while (!held && budget-- && io.pending()) {
            uint8_t b=0;
            int rc=io.byte(b,io.time()+100);
            if (rc) return rc;
            work=true;
            if (!rx.used) {
                if (b==0xfd) {
                    uint8_t ack=0xfc;
                    if ((rc=io.send(&ack,1))) return rc;
                    continue;
                }
                if (b==0xfe) continue;
                if (b==0xfc) {
                    if (tries) { awake=true; tries=0; idle=io.time()+2000; }
                    continue;
                }
                rx.client=client;
            }
            rx.p[rx.used]=b;
            if ((rc=rx.advance(1,false))) return rc;
            if (rx.done()) {
                rx.event(sets,io.time());
                // Drop only the reserved QCA diagnostic ACL handle.
                if (!(rx.p[0]==2 && le16(rx.p+1)==0x2edc) &&
                    !bt_give(rx.client,rx.p,rx.used)) {
                    held=true;
                    io.hold(true); return 0;
                }
                rx.reset(client);
            }
        }
        // A second without one more byte of a started frame. Time that this
        // thread itself lost on a busy machine does not count.
        if (work) rxDeadline=io.time()+1000;
        else if (!held && rx.used && io.time()>=rxDeadline) return ETIMEDOUT;
        if (client) {
            while (!tx.done()) {
                unsigned n=bt_take(client,tx.p+tx.used,tx.need-tx.used);
                if (!n) break;
                int rc=tx.advance(n,true);
                if (rc) return rc;
            }
        }
        if (tx.done() && client) {
            if (!awake) {
                if (tries && io.time()<retry) return 0;
                if (tries>=10) return ETIMEDOUT;
                uint8_t wake=0xfd;
                ++tries; bump(Wake); retry=io.time()+100;
                return io.send(&wake,1);
            }
            tx.outbound(coexist,sets,io.time());
            int rc=io.send(tx.p,tx.used);
            if (rc) return rc;
            tx.reset(client); idle=io.time()+2000; work=true;
        } else if (awake && !held && io.time()>=idle) {
            uint8_t sleep=0xfe;
            awake=false; tries=0;
            return io.send(&sleep,1);
        }
        return 0;
    }
};
}
extern "C" unsigned pong_bt_trace_head(void) {
    return __atomic_load_n(&bt::rowCount,__ATOMIC_ACQUIRE);
}
// Row i of the ring, oldest first when i starts at the head. 0 if unused.
extern "C" unsigned pong_bt_trace_line(unsigned i,char *out,unsigned size) {
    uint64_t v=__atomic_load_n(&bt::rows[i%BT_TRACE_ROWS],__ATOMIC_RELAXED);
    if (!v || size<BT_TRACE_LINE) return 0;
    unsigned t=unsigned(v>>36)&0xffffff,handle=unsigned(v>>8)&0xfff,row=unsigned(v>>60);
    const char *name=row==bt::Command?"cmd":row==bt::Answer?"ans":"evt";
    int n=handle==bt::noHandle
        ?snprintf(out,size,"%u.%02u %s %04x - %02x\n",t/100,t%100,name,unsigned(v>>20)&0xffff,unsigned(v)&255)
        :snprintf(out,size,"%u.%02u %s %04x h=%x %02x\n",t/100,t%100,name,unsigned(v>>20)&0xffff,handle,unsigned(v)&255);
    return n>0 && unsigned(n)<size?unsigned(n):0;
}
extern "C" unsigned pong_bt_metric(unsigned i) {
    return i<bt::StatCount?__atomic_load_n(&bt::counts[i],__ATOMIC_ACQUIRE):0;
}
