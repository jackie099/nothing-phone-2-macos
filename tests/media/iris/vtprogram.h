// SPDX-License-Identifier: BSD-2-Clause-Patent
// A program with VideoToolbox in it, for vttest.cpp and door.cpp. What is different between the two is post(), Program::open and close.
#pragma once
extern "C" {
#include "model.h"
}
#include "PongVtHost.h"
#include "PongVtWire.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>
using namespace vtwire;

static std::atomic<unsigned> checks,failures;
#define CHECK(ok,...) do {checks++;if (!(ok)) {if (failures++<20) {printf("FAILED line %d: ",__LINE__);printf(__VA_ARGS__);printf("\n");}}} while (0)
// What VideoToolbox does with a frame (read from its code, 26A428): it counts each frame that it was given and waits until each has been handed
// over; not once more, that is memory that is gone. The hand-over is our Demt. It does it alone only when the message could not be sent (vt_message
// false). An error as the answer to dfrm does not count, and after it the frame is gone too. With the answer to dinv it forgets the session: a Demt
// that is still in its queue then comes too late. So `want` has every frame that the program handed in, whatever we thought of it.
struct Surface {vt_surface s; std::vector<uint8_t> memory; bool out=false;};
struct Kind {unsigned codec,w,h; bool ten;};
struct Stream {
    uint8_t uuid[16]; Kind k; bool started=false; int start_error=1;
    std::map<int64_t,uint32_t> want;                             // frame -> CRC of its picture
    std::map<int64_t,int> given;                                 // frame -> how often it was handed over
    std::map<uint64_t,int64_t> dfrm;                             // request -> frame
    unsigned untaken=0; bool forgotten=false;                    // frames whose message was not taken; -dec was sent
    unsigned right=0,wrong=0,dropped=0,replies=0,errors=0; int last_error=0; bool finished=false,invalid=false; int64_t last=-1; unsigned back=0;
    unsigned failed=0; int failure=0; bool said=false;           // handed over with an error, and which; the newest one came with a picture or an error
    unsigned w=0,h=0;                                            // of the surfaces that we were asked for
    std::set<uint64_t> asked;
};
static std::atomic<bool> tampering; static bool fuzzing;
struct Program;
static bool post(Program &p,const std::vector<uint8_t> &message,const uint32_t *surfaces,unsigned n);      // the way to the kernel: false if the call failed
struct Program {
    vt_client *c=nullptr;                                        // vttest.cpp's way to the kernel,
    struct Way *way=nullptr;                                     // and door.cpp's
    pthread_mutex_t m=PTHREAD_MUTEX_INITIALIZER;
    std::deque<std::vector<uint8_t>> in;                         // under m
    std::map<uint32_t,Surface> surfaces;                         // under m; the kernel reads and writes them while the program lives
    std::map<std::string,Stream> streams;
    std::atomic<bool> gone{false},dropped{false}; bool deaf=false,mute=false; size_t most_messages=1000000; int held_surfaces=0; uint64_t next_request=1; uint32_t next_surface=1; unsigned lists=0,empty_lists=0,encoders=0,capable=0,incapable=0;
    std::vector<std::vector<uint8_t>> *record=nullptr;
    void ask_capability(const uint8_t *uuid,uint32_t codec)
    {
        std::vector<uint8_t> b(256);
        Writer w(b.data(),256);
        w.header(cc("dcap"),Request,uuid,next_request++);
        w.s32(cc(",cod"),int32_t(codec));
        b.resize(w.size());
        send(b);
    }
    bool send(const std::vector<uint8_t> &b,const uint32_t *ids=nullptr,unsigned n=0)
    {
        Header h;
        if (header({b.data(),uint32_t(b.size())},h) && h.type==cc("-dec") && !(h.flags&GuestReply)) {const auto i=streams.find(std::string(reinterpret_cast<const char *>(h.uuid),16));if (i!=streams.end()) i->second.forgotten=true;}
        if (record) record->push_back(b);
        return post(*this,b,ids,n);
    }
    void came(Stream &s,int64_t frame)
    {
        const int n=++s.given[frame];
        CHECK(fuzzing || (n==1 && s.want.count(frame)),"frame %lld was handed over %d times",(long long)frame,n);
    }
    std::vector<uint8_t> message(uint32_t type,uint32_t flags,const uint8_t *uuid,uint64_t request) {std::vector<uint8_t> b(48);Writer w(b.data(),48);w.header(type,flags,uuid,request);return b;}
    static void para(std::vector<uint8_t> &b,uint32_t key,uint32_t type,const void *v,size_t n)
    {
        uint8_t h[16];
        put32(h,uint32_t(16+n));put32(h+4,cc("para"));put32(h+8,key);put32(h+12,type);
        b.insert(b.end(),h,h+16);
        b.insert(b.end(),static_cast<const uint8_t *>(v),static_cast<const uint8_t *>(v)+n);
    }
    static void s32(std::vector<uint8_t> &b,uint32_t key,int32_t v) {uint8_t x[4];put32(x,uint32_t(v));para(b,key,cc("=s32"),x,4);}
    static void s64(std::vector<uint8_t> &b,uint32_t key,int64_t v) {uint8_t x[8];put64(x,uint64_t(v));para(b,key,cc("=s64"),x,8);}
    void open(void);
    void close(void);
    void handle(void);
};
static std::vector<uint8_t> image_description(const Kind &k)
{
    std::vector<uint8_t> b(86),e;
    auto add=[&](std::initializer_list<int> l) {for (int v : l) e.push_back(uint8_t(v));};
    std::vector<int> bits;
    auto u=[&](unsigned v,unsigned n) {while (n--) bits.push_back(v>>n&1);};
    auto ue=[&](unsigned v) {unsigned n=0;while ((v+1)>>(n+1)) n++;u(0,n);u(v+1,n+1);};
    if (k.codec==0) {
        u(100,8);u(0,8);u(40,8);ue(0);ue(1);ue(0);ue(0);u(0,1);u(0,1);ue(0);ue(0);ue(0);ue(4);u(0,1);ue((k.w+15)/16-1);ue((k.h+15)/16-1);u(1,1);u(1,1);u(0,1);u(0,1);u(1,1);
        while (bits.size()%8) bits.push_back(0);
        std::vector<uint8_t> sps={0x67};
        for (size_t i=0;i<bits.size();i+=8) {unsigned v=0;for (int j=0;j<8;j++) v=v<<1|unsigned(bits[i+size_t(j)]);if (sps.size()>2 && !sps[sps.size()-1] && !sps[sps.size()-2] && v<4) sps.push_back(3);sps.push_back(uint8_t(v));}
        add({1,100,0,40,0xff,0xe1,0,int(sps.size())});
        e.insert(e.end(),sps.begin(),sps.end());
        add({1,0,5,0x68,'S','E','T','S'});
    } else if (k.codec==1) {
        add({1,k.ten ? 2 : 1,0,0,0,0,0,0,0,0,0,0,120,0xf0,0,0xfc,0xfd,k.ten ? 0xfa : 0xf8,k.ten ? 0xfa : 0xf8,0,0,0x0f,3});
        for (int t : {32,33,34}) add({t,0,1,0,6,t<<1,1,'S','E','T','S'});
    } else add({1,0,0,0,k.ten ? 2 : 0,40,k.ten ? 0xa2 : 0x82,1,1,1,0,0});
    uint8_t h[8];
    put32(h,uint32_t(8+e.size()));put32(h+4,k.codec==0 ? cc("avcC") : k.codec==1 ? cc("hvcC") : cc("vpcC"));
    b.insert(b.end(),h,h+8);
    b.insert(b.end(),e.begin(),e.end());
    put32(b.data(),uint32_t(b.size()));
    put32(b.data()+4,k.codec==0 ? cc("avc1") : k.codec==1 ? cc("hvc1") : cc("vp09"));
    b[32]=uint8_t(k.w>>8);b[33]=uint8_t(k.w);b[34]=uint8_t(k.h>>8);b[35]=uint8_t(k.h);
    return b;
}
static std::vector<uint8_t> sample(const Kind &k,unsigned frame)       // the bytes of an access unit as a file has them
{
    std::vector<uint8_t> unit(700+frame*13%900);
    model_unit(unit.data(),uint32_t(unit.size()),k.codec,k.w,k.h,k.ten,frame);
    std::vector<uint8_t> b;
    if (k.codec==2) {
        b.push_back(uint8_t((k.ten ? 0x92 : 0x82)|(frame ? 4 : 0)));
        b.insert(b.end(),unit.begin(),unit.end());
        if (frame%10==7) {                                       // a superframe: a hidden picture in front
            const uint32_t n=uint32_t(b.size());
            std::vector<uint8_t> two={uint8_t(b[0]&~2),0x55};
            two.insert(two.end(),b.begin(),b.end());
            const uint8_t mark=uint8_t(0xc0|1<<3|1);
            for (uint8_t v : {mark,uint8_t(2),uint8_t(0),uint8_t(n),uint8_t(n>>8),mark}) two.push_back(v);
            return two;
        }
        return b;
    }
    std::vector<uint8_t> nal={uint8_t(k.codec ? (frame ? 2 : 0x26) : frame ? 0x41 : 0x65)};
    if (k.codec) nal.push_back(1);
    nal.insert(nal.end(),unit.begin(),unit.end());
    uint8_t l[4];
    if (frame%4==1) {put32(l,3);b.insert(b.end(),l,l+4);for (int v : {k.codec ? 0x4e : 6,1,5}) b.push_back(uint8_t(v));}        // a message to the player in front
    put32(l,uint32_t(nal.size()));
    b.insert(b.end(),l,l+4);
    b.insert(b.end(),nal.begin(),nal.end());
    return b;
}
static void name(uint8_t uuid[16],unsigned n) {for (int i=0;i<16;i++) uuid[i]=uint8_t(n*31+unsigned(i)*7+1);}
static std::string key(const uint8_t *u) {return {reinterpret_cast<const char *>(u),16};}
static uint32_t crc_of(const Kind &k,unsigned frame)
{
    static std::map<std::vector<unsigned>,uint32_t> known; static pthread_mutex_t m=PTHREAD_MUTEX_INITIALIZER;
    const std::vector<unsigned> id={k.w,k.h,k.ten,frame};
    pthread_mutex_lock(&m);
    const auto i=known.find(id);
    const uint32_t v=i!=known.end() ? i->second : known[id]=model_crc(k.w,k.h,k.ten,frame);
    pthread_mutex_unlock(&m);
    return v;
}
static void ask_start(Program &p,unsigned n,const Kind &k)
{
    uint8_t uuid[16];
    name(uuid,n);
    Stream &s=p.streams[key(uuid)];
    memcpy(s.uuid,uuid,16);
    s.k=k;s.w=k.w;s.h=k.h;s.start_error=1;s.started=s.invalid=false;
    auto a=p.message(cc("+dec"),Request,uuid,p.next_request++);
    Program::s32(a,cc(",cod"),0);
    p.send(a);
    auto b=p.message(cc("dsta"),Request,uuid,p.next_request++);
    const auto d=image_description(k);
    Program::para(b,cc(",fds"),cc("=fds"),d.data(),d.size());
    p.send(b);
}
static Stream &stream(Program &p,unsigned n) {uint8_t uuid[16];name(uuid,n);return p.streams[key(uuid)];}
static void give_sample(Program &p,Stream &s,int64_t id,const std::vector<uint8_t> &data,uint32_t want,bool async,size_t piece=2u<<20)
{
    std::vector<uint8_t> sbuf(8),sdat(8);
    sdat.insert(sdat.end(),data.begin(),data.end());
    put32(sdat.data(),uint32_t(sdat.size()));put32(sdat.data()+4,cc("sdat"));
    sbuf.insert(sbuf.end(),sdat.begin(),sdat.end());
    put32(sbuf.data(),uint32_t(sbuf.size()));put32(sbuf.data()+4,cc("sbuf"));
    s.want[id]=want;
    for (size_t at=0;at<sbuf.size();at+=piece) {
        const bool last=sbuf.size()-at<=piece;
        const uint64_t request=p.next_request++;
        auto b=p.message(cc("dfrm"),last ? Request : More,s.uuid,request);
        if (!at) {
            Program::s64(b,cc(",frm"),id);
            if (async) Program::s32(b,cc(",dfl"),1);
        }
        Program::para(b,cc(",sbf"),cc("=sbf"),sbuf.data()+at,last ? sbuf.size()-at : piece);
        if (last) s.dfrm[request]=id;
        if (p.send(b)) continue;
        s.untaken++;                                             // it could not be sent: VideoToolbox does the rest itself
        s.replies++;
        p.came(s,id);
        return;
    }
}
static void give_frame(Program &p,unsigned n,int64_t id,unsigned frame,bool async)
{
    Stream &s=stream(p,n);
    give_sample(p,s,id,sample(s.k,frame),crc_of(s.k,frame),async);
}
static void plain(Program &p,unsigned n,uint32_t type) {p.send(p.message(type,Request,stream(p,n).uuid,p.next_request++));}
void Program::handle(void)
{
    for (;;) {
        pthread_mutex_lock(&m);
        if (in.empty() || mute) {pthread_mutex_unlock(&m);return;}
        const std::vector<uint8_t> b=in.front();
        in.pop_front();
        pthread_mutex_unlock(&m);
        Header h;
        const Bytes msg={b.data(),uint32_t(b.size())};
        CHECK(header(msg,h),"header");
        Bytes rest=msg;
        Atom a;
        while (next(rest,a)) {}
        CHECK(!rest.n,"atoms do not fill the message");
        if (h.type==cc("decs") || h.type==cc("encs")) {Param l;CHECK(param(msg,h.type==cc("decs") ? cc(",dec") : cc(",enc"),l) && l.value.n>40,"list");lists++;empty_lists+=l.value.n<60;continue;}
        if (h.type==cc("dcap")) {
            int32_t e=1;Param l;
            CHECK(paramS32(msg,cc(",err"),e),"no error number");
            const bool has=param(msg,cc(",dca"),l);
            CHECK(e ? !has : has && memmem(l.value.p,l.value.n,"VTPerProfileSupport",19) && memmem(l.value.p,l.value.n,"VTMaxDecodeLevel",16),"what we can: error %d",e);
            ++(e ? incapable : capable);
            continue;
        }
        if (h.type==cc("+enc") || h.type==cc("esta") || h.type==cc("efrm")) {int32_t e=0;paramS32(msg,cc(",err"),e);CHECK(e<0,"an encoder was not refused");encoders++;continue;}
        const auto i=streams.find(key(h.uuid));
        if (i==streams.end()) continue;
        Stream &s=i->second;
        int32_t error=0;
        paramS32(msg,cc(",err"),error);
        if (h.flags==Reply) {
            if (h.type==cc("dsta")) {s.start_error=error;s.started=!error;}
            else if (h.type==cc("dfrm")) {
                s.replies++;
                if (error) {s.errors++;s.last_error=error;}
                const auto q=s.dfrm.find(h.request);
                CHECK(fuzzing || (q!=s.dfrm.end() && (!error || s.given[q->second]==1 || deaf)),"an error for a frame that was not handed over");
            }
            else if (h.type==cc("dfin")) s.finished=true;
            else if (h.type==cc("dinv")) {
                s.invalid=true;s.started=false;
                for (const auto &w : s.want) CHECK(s.given[w.first]==1 || deaf || fuzzing,"HANG: the session ended without frame %lld",(long long)w.first);
            }
            continue;
        }
        if (h.type==cc("Dpba")) {
            Param l;
            CHECK(param(msg,cc(",pba"),l),"pba");
            // Format, width and height are the first three numbers of the list: our own writer's order.
            uint64_t v[3]={};unsigned n=0;
            for (uint32_t at=8;at+9<=l.value.n && n<3;at++) if (l.value.p[at]==0x13 && !l.value.p[at+1]) {v[n++]=be64(l.value.p+at+1);at+=8;}
            CHECK(n==3 && v[0]==(s.k.ten ? cc("x420") : cc("420v")) && v[1] && v[2] && v[1]<=8192 && v[2]<=8192,"surfaces of %llu x %llu",(unsigned long long)v[1],(unsigned long long)v[2]);
            pthread_mutex_lock(&m);
            s.w=unsigned(v[1]);s.h=unsigned(v[2]);
            pthread_mutex_unlock(&m);
            continue;
        }
        if (deaf) continue;
        int64_t frame=-1;
        paramS64(msg,cc(",frm"),frame);
        if (h.type==cc("Dbuf")) {
            auto r=message(cc("Dbuf"),GuestReply,h.uuid,h.request);
            uint32_t id=0;
            pthread_mutex_lock(&m);
            for (auto &x : surfaces) if (!x.second.out && x.second.s.plane[0].width==s.w && x.second.s.plane[0].height==s.h) {id=x.first;break;}
            if (!id) {
                id=next_surface++;
                Surface &f=surfaces[id];
                const uint64_t deep=s.k.ten ? 2 : 1,stride=(s.w*deep+63)/64*64+(id%3)*64;
                f.s={id,s.k.ten ? cc("x420") : cc("420v"),0,512+stride*s.h*3/2,{{s.w,s.h,512,stride},{s.w/2,s.h/2,512+stride*s.h,stride}}};
                f.memory.assign(f.s.size,0xee);
                f.s.base=uint64_t(uintptr_t(f.memory.data()));
                if (tampering) {uint64_t *w=reinterpret_cast<uint64_t *>(&f.s)+rand()%(sizeof f.s/8);*w=rand()&1 ? *w<<(rand()%50) : ~0ull>>(rand()%64);f.s.id=id;}
            }
            surfaces[id].out=true;
            pthread_mutex_unlock(&m);
            uint8_t u[16]={};
            put32(u,id);
            s32(r,cc(",err"),0);
            para(r,cc(",uui"),cc("=uui"),u,16);
            send(r,&id,1);
        } else if (h.type==cc("Demt")) {
            Param u;
            int32_t info=0;
            paramS32(msg,cc(",inf"),info);
            CHECK(!s.asked.count(h.request),"request number twice");
            s.asked.insert(h.request);
            came(s,frame);
            if (frame<s.last) s.back++;
            s.last=frame;
            s.said=error || !(info&2);
            if (error) {s.failed++;s.failure=error;}
            if (param(msg,cc(",uui"),u)) {
                const uint32_t id=be32(u.value.p);
                CHECK(!(info&2) && !error,"info %d, error %d",info,error);
                pthread_mutex_lock(&m);
                Surface &f=surfaces[id];
                if (!tampering) {
                    uint32_t crc=0;
                    const uint32_t deep=s.k.ten ? 2 : 1;
                    for (unsigned y=0;y<s.h*3/2;y++) crc=iris_hw_crc32(crc,f.memory.data()+(y<s.h ? f.s.plane[0].offset+y*f.s.plane[0].stride : f.s.plane[1].offset+(y-s.h)*f.s.plane[1].stride),s.w*deep);
                    (crc==s.want[frame] ? s.right : s.wrong)++;
                } else s.right++;
                f.out=false;
                pthread_mutex_unlock(&m);
            } else {CHECK(info&2,"no pixels and not dropped");s.dropped++;}
            auto r=message(cc("Demt"),GuestReply,h.uuid,h.request);
            s32(r,cc(",err"),0);
            send(r);
        } else if (h.type==cc("Dfub")) {
            Param u;
            CHECK(param(msg,cc(",uu+"),u) && u.value.n==16,"Dfub");
            pthread_mutex_lock(&m);
            surfaces[be32(u.value.p)].out=false;
            pthread_mutex_unlock(&m);
        }
    }
}
static bool all_back(const Stream &s) {for (const auto &w : s.want) if (!s.given.count(w.first)) return false;return true;}
[[maybe_unused]] static void once(const char *what,const Stream &s) {for (const auto &g : s.given) CHECK(g.second==1 && s.want.count(g.first),"%s: frame %lld came %d times",what,(long long)g.first,g.second);}
