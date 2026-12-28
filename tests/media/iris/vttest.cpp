// SPDX-License-Identifier: BSD-2-Clause-Patent
// The VideoToolbox side (PongVtHost.cpp) over the driver's real code and model.c's phone, with programs that behave like
// VideoToolbox, and with some that do not. usage: vttest FIRMWARE [play|memory|trouble|fuzz SEED COUNT|threads]
#include "vtprogram.h"
#include "PongVtStream.h"
#include <assert.h>
#include <errno.h>
#include <unistd.h>

static bool threaded;
static struct iris_state state;

// ---- The kernel ----
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER,decoder=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bell=PTHREAD_COND_INITIALIZER;
static thread_local bool held;                                 // by this thread
static bool rung,operation; static std::atomic<bool> decoder_held,owned;
static std::atomic<long> live;
static std::atomic<long> alloc_at;                              // the number of the allocation that fails
extern "C" {
void vt_os_lock(void) {pthread_mutex_lock(&lock);assert(!held);held=true;}
void vt_os_unlock(void) {assert(held);held=false;pthread_mutex_unlock(&lock);}
void vt_os_wake(void) {assert(held);rung=true;pthread_cond_broadcast(&bell);}
void vt_os_wait(void)
{
    if (!threaded) {vt_os_unlock();if (vt_round()) iris_hw_ms(1);vt_os_lock();return;}
    struct timespec t={0,2000000};
    held=false;
    pthread_cond_timedwait_relative_np(&bell,&lock,&t);
    held=true;
}
void *vt_os_alloc(size_t n) {if (alloc_at && !--alloc_at) return nullptr;live++;return calloc(1,n);}
void *vt_os_bytes(size_t n) {if (alloc_at && !--alloc_at) return nullptr;live++;void *p=malloc(n);memset(p,0xcd,n);return p;}
void vt_os_bytes_free(void *p,size_t n) {vt_os_free(p,n);}
void vt_os_free(void *p,size_t n) {if (!p) return;live--;memset(p,0xdd,n);free(p);}
struct iris_state *vt_os_decoder(bool take)
{
    assert(!held && !decoder_held && owned==!take);
    if (take && operation) return nullptr;
    pthread_mutex_lock(&decoder);
    decoder_held=owned=true;
    return &state;
}
void vt_os_decoder_done(bool off) {assert(!held && decoder_held);decoder_held=false;if (off) owned=false;pthread_mutex_unlock(&decoder);}
}

static bool post(Program &p,const std::vector<uint8_t> &b,const uint32_t *ids,unsigned n)
{
    uint8_t *copy=static_cast<uint8_t *>(malloc(b.size() ? b.size() : 1));      // exactly as long as it says, for the sanitizer
    memcpy(copy,b.data(),b.size());
    const bool taken=vt_message(p.c,copy,uint32_t(b.size()),ids,n);
    free(copy);
    return taken;
}
void Program::open(void) {c=vt_client_open(this);}
void Program::close(void)
{
    vt_client_close(c);
    pthread_mutex_lock(&m);
    gone=true;
    surfaces.clear();                                            // from here on nobody may look at them
    pthread_mutex_unlock(&m);
}
static std::vector<Program *> programs;                          // for the checks at the end
extern "C" {
bool vt_os_send(void *port,const uint8_t *bytes,uint32_t n)
{
    auto p=static_cast<Program *>(port);
    assert(held);
    CHECK(!p->gone && !p->dropped,"message to a program that is gone");
    pthread_mutex_lock(&p->m);
    Header h;
    if (header({bytes,n},h) && h.flags==Reply && h.type==cc("dinv") && !fuzzing) for (const auto &x : p->in) {
        Header q;
        CHECK(!header({x.data(),uint32_t(x.size())},q) || q.type!=cc("Demt") || memcmp(q.uuid,h.uuid,16) || p->deaf,"the end of a session overtakes one of its frames");
    }
    const bool room=p->in.size()<p->most_messages;
    if (room) p->in.emplace_back(bytes,bytes+n);
    pthread_mutex_unlock(&p->m);
    return room;
}
void vt_os_drop(void *port) {assert(!held);auto p=static_cast<Program *>(port);CHECK(!p->dropped && p->gone && !p->held_surfaces,"dropped %d, gone %d, %d surfaces",p->dropped.load(),p->gone.load(),p->held_surfaces);p->dropped=true;}
struct Holder {Program *p; std::set<uint32_t> ids;};
void *vt_os_surfaces(void *port) {assert(!held);live++;return new Holder{static_cast<Program *>(port),{}};}
bool vt_os_surface(void *surfaces,uint32_t id,struct vt_surface *s)
{
    auto h=static_cast<Holder *>(surfaces);
    assert(!held);
    pthread_mutex_lock(&h->p->m);
    const auto i=h->p->surfaces.find(id);
    const bool good=i!=h->p->surfaces.end() && !h->ids.count(id);
    if (good) {*s=i->second.s;h->ids.insert(id);h->p->held_surfaces++;}
    pthread_mutex_unlock(&h->p->m);
    return good;
}
void vt_os_surface_done(void *surfaces,uint32_t id) {auto h=static_cast<Holder *>(surfaces);CHECK(h->ids.erase(id),"surface let go twice");pthread_mutex_lock(&h->p->m);h->p->held_surfaces--;pthread_mutex_unlock(&h->p->m);}
void vt_os_surfaces_close(void *surfaces) {auto h=static_cast<Holder *>(surfaces);assert(!held);pthread_mutex_lock(&h->p->m);h->p->held_surfaces-=int(h->ids.size());pthread_mutex_unlock(&h->p->m);live--;delete h;}
bool vt_os_copy(void *port,const struct vt_surface *s,const struct iris_picture *q)
{
    auto p=static_cast<Program *>(port);
    assert(!held);
    CHECK(!p->gone,"copy into a program that is gone");
    pthread_mutex_lock(&p->m);
    const auto i=p->surfaces.find(s->id);
    bool good=i!=p->surfaces.end();
    if (good) good=vt_copy(i->second.memory.data(),s,q);
    pthread_mutex_unlock(&p->m);
    return good;
}
}
static void turn(unsigned rounds=1)                              // the thread and the programs, one after the other
{
    for (unsigned i=0;i<rounds;i++) {
        rung=false;
        const uint32_t wait=vt_round();
        for (Program *p : programs) if (p->c && !p->gone) p->handle();
        if (wait && !rung) iris_hw_ms(wait==VtForever ? 20 : wait);
    }
}
template <class T> static bool until(T done,unsigned rounds=20000) {for (unsigned i=0;i<rounds;i++) {if (done()) return true;turn();}return done();}
static void report(const char *what) {char t[1024];vt_status(t,sizeof t);printf("%s: %s",what,t);}

static void begin(void)
{
    for (Program *p : programs) delete p;
    programs.clear();
    plan_now=(struct plan){};
    memset(&state,0,sizeof state);
    model_reset();
    CHECK(!vt_switch(true),"on");
}
static void end(const char *what)
{
    const char *left;
    char text[4096];
    plan_now=(struct plan){};
    const int e=vt_switch(false);
    CHECK(!e,"%s: off gives %d",what,e);
    for (Program *p : programs) if (p->c && !p->gone) p->close();
    turn(3);
    iris_detail(&state,text,sizeof text);
    CHECK(model_is_off(&left),"%s: %s; %s",what,left ? left : "",text);
    CHECK(!seen.violations && (state.spent || !seen.live),"%s: %u violations, %d blocks; %s",what,seen.violations,seen.live,text);
    CHECK(!live,"%s: %ld pieces of memory left",what,live.load());
    CHECK(!owned && !decoder_held && !held,"%s: locks",what);
    for (Program *p : programs) CHECK(!p->c || p->dropped,"%s: a program is still known",what);
}
static Program &program(void) {programs.push_back(new Program);programs.back()->open();return *programs.back();}
static bool started(Program &p,unsigned n) {return until([&] {return stream(p,n).start_error<=0;},4000);}

static void play(void)
{
    static const Kind kinds[]={{0,1280,720,false},{0,640,360,false},{1,1280,720,false},{1,1280,720,true},{2,1280,720,false},{2,640,360,true},{0,1920,1080,false},{1,850,478,true},{1,3840,2160,true}};
    for (const Kind &k : kinds) for (int async=0;async<2;async++) {
        begin();
        Program &p=program();
        p.send(p.message(cc("decs"),Request,stream(p,1).uuid,1));p.send(p.message(cc("encs"),Request,stream(p,1).uuid,2));
        ask_start(p,1,k);
        CHECK(started(p,1) && stream(p,1).started,"start: %d",stream(p,1).start_error);
        CHECK(p.lists==2 && p.empty_lists==1,"lists");
        const uint32_t sessions=seen.sessions;
        for (const uint32_t t : {cc("+enc"),cc("esta"),cc("efrm")}) p.send(p.message(t,Request,stream(p,1).uuid,3));
        turn(3);
        CHECK(p.encoders==3 && seen.sessions==sessions,"%u encoder messages refused",p.encoders);
        p.ask_capability(stream(p,1).uuid,cc("hvc1"));p.ask_capability(stream(p,1).uuid,cc("avc1"));
        turn(3);
        CHECK(p.capable==1 && p.incapable==1,"what we can: %u answers, %u refusals",p.capable,p.incapable);
        Stream &s=stream(p,1);
        const unsigned n=k.w>1920 ? 10 : 30;
        for (unsigned i=0;i<n;i++) {
            const unsigned before=s.replies;
            give_frame(p,1,i,model_order(i,n),async);
            CHECK(until([&] {return s.replies>before;}),"no answer to frame %u",i);
            if (!async) CHECK(s.given[i]==1,"a synchronous frame %u was answered before it came",i);
        }
        plain(p,1,cc("dfin"));
        CHECK(until([&] {return s.finished;}) && all_back(s),"finish");
        CHECK(s.right==n && !s.wrong && !s.dropped && !s.errors && !s.back,"%u %ux%u %d async %d: %u right %u wrong %u dropped %u errors %u backwards",k.codec,k.w,k.h,k.ten,async,s.right,s.wrong,s.dropped,s.errors,s.back);
        once("play",s);
        // Back to the start in the same session, as a program does that jumps.
        for (unsigned i=0;i<9;i++) give_frame(p,1,100+i,model_order(i,9),async);
        CHECK(until([&] {return all_back(s);}) && s.right==n+9 && !s.dropped,"again: %u right, %u dropped",s.right,s.dropped);
        if (async) {plain(p,1,cc("dinv"));CHECK(until([&] {return s.invalid;}),"dinv");}
        p.send(p.message(cc("-dec"),0,s.uuid,0));
        turn(5);
        CHECK(owned,"power stays on for a while");
        const uint32_t boots=seen.sessions;
        ask_start(p,2,k);
        CHECK(started(p,2) && seen.sessions==boots+1 && seen.scm<=7,"second session: %d secure calls",seen.scm);
        p.send(p.message(cc("-dec"),0,stream(p,2).uuid,0));
        until([] {return !owned;});
        CHECK(!owned,"power goes off by itself");
        if (&k==kinds && !async) report("one");
        end("play");
    }
    // Other formats must be refused, so that VideoToolbox does them itself.
    begin();
    Program &p=program();
    static const Kind bad[]={{0,64,64,false},{0,8192,4320,false},{1,1281,720,false},{0,4096,4096,false}};
    unsigned n=10;
    for (const Kind &k : bad) {ask_start(p,++n,k);CHECK(started(p,n) && stream(p,n).start_error<0,"%ux%u was taken",k.w,k.h);}
    // One program gets three, all of them four.
    const Kind small={0,640,360,false};
    for (unsigned i=0;i<4;i++) {ask_start(p,20+i,small);CHECK(started(p,20+i) && stream(p,20+i).started==(i<3),"stream %u",i);}
    Program &q=program();
    for (unsigned i=0;i<2;i++) {ask_start(q,20+i,small);CHECK(started(q,20+i) && stream(q,20+i).started==(i<1),"stream %u of another",i);}
    CHECK(!seen.violations,"violations");
    // All at once.
    for (unsigned f=0;f<20;f++) {for (unsigned i=0;i<3;i++) give_frame(p,20+i,f,f,true);give_frame(q,20,f,f,false);turn();}
    until([&] {return all_back(stream(p,20)) && all_back(stream(p,21)) && all_back(stream(p,22)) && all_back(stream(q,20));});
    for (unsigned i=0;i<4;i++) {Stream &s=stream(i<3 ? p : q,20+i%3);CHECK(s.right==20 && !s.wrong,"stream %u of four: %u right %u wrong",i,s.right,s.wrong);once("four",s);}
    report("four");
    end("many");
}
static uint64_t needs(const Kind &k) {const iris_kind i={k.codec,k.w,k.h,k.ten};return iris_kind_memory(&i);}
static void stop(Program &p,unsigned n) {plain(p,n,cc("dinv"));CHECK(until([&] {return stream(p,n).invalid;}),"dinv");}
// The next frames of a clip that begins with frame 0, each after the answer to the one before.
static void go_on(Program &p,unsigned n,int64_t &id,unsigned from,unsigned to,const Kind *k=nullptr)
{
    Stream &s=stream(p,n);
    if (!k) k=&s.k;
    for (unsigned i=from;i<to;i++,id++) {
        const unsigned before=s.replies;
        give_sample(p,s,id,sample(*k,i),crc_of(*k,i),i&1);
        CHECK(until([&] {return s.replies>before;}),"no answer to frame %lld",(long long)id);
    }
    CHECK(until([&] {return all_back(s);}),"frames are missing");
}
// Several large streams, and what happens to one that is too many: at its beginning, and in the middle.
static void memory(void)
{
    const Kind large={1,3840,2160,true},small={1,640,360,true};
    const uint64_t tables=IRIS_TABLE_MEMORY;
    // Two of 4K at once, from one program or two. The memory comes back with each one that ends.
    static const Kind pairs[][2]={{{1,3840,2160,true},{1,3840,2160,true}},{{1,3840,2160,false},{2,3840,2160,false}},{{0,3840,2160,false},{2,3840,2160,true}},{{1,4096,2304,true},{1,4096,2304,true}}};
    for (const auto &x : pairs) {
        begin();
        Program &p=program(),&q=program();
        ask_start(p,1,small);
        started(p,1);
        stop(p,1);
        const uint64_t base=seen.bytes;                          // powered, and no stream
        ask_start(p,1,x[0]);ask_start(q,1,x[1]);
        CHECK(started(p,1) && started(q,1) && stream(p,1).started && stream(q,1).started,"two of 4K: %d %d",stream(p,1).start_error,stream(q,1).start_error);
        for (unsigned i=0;i<12;i++) {if (stream(p,1).started) give_frame(p,1,i,i,true);if (stream(q,1).started) give_frame(q,1,i,i,true);turn();}
        until([&] {return all_back(stream(p,1)) && all_back(stream(q,1));});
        CHECK(stream(p,1).right==12 && stream(q,1).right==12,"two of 4K, codecs %u and %u: %u and %u of 12 right, %u and %u dropped",x[0].codec,x[1].codec,stream(p,1).right,stream(q,1).right,stream(p,1).dropped,stream(q,1).dropped);
        CHECK(seen.most_bytes<=IRIS_MOST_MEMORY+tables && seen.most_mapped<=512u<<20,"%llu MiB, %llu of them with an address",(unsigned long long)seen.most_bytes>>20,(unsigned long long)seen.most_mapped>>20);
        printf("codecs %u and %u, %ux%u: at most %llu MiB, %llu of them with an address in the kernel; reckoned %llu and %llu\n",x[0].codec,x[1].codec,x[0].w,x[0].h,(unsigned long long)seen.most_bytes>>20,
            (unsigned long long)seen.most_mapped>>20,(unsigned long long)needs(x[0])>>20,(unsigned long long)needs(x[1])>>20);
        if (&x==pairs) report("two of 4K");
        stop(p,1);
        CHECK(seen.bytes<base+needs(x[1]),"after the first: %llu MiB",(unsigned long long)seen.bytes>>20);
        stop(q,1);
        CHECK(seen.bytes==base,"after both: %llu bytes more than before",(unsigned long long)(seen.bytes-base));
        until([] {return !owned;});
        CHECK(!seen.bytes,"after power-off: %llu bytes",(unsigned long long)seen.bytes);
        end("two of 4K");
    }
    // One too many is refused before anything is touched, with the error that says so; the others go on. It fits when one of them is gone.
    const unsigned many=unsigned(IRIS_STREAM_MEMORY/needs(large));
    {
        begin();
        Program &p=program(),&q=program();
        int64_t id[8]={};
        for (unsigned n=1;n<=many;n++) {ask_start(p,n,large);CHECK(started(p,n) && stream(p,n).started,"large %u",n);go_on(p,n,id[n],0,3);}
        const uint32_t sessions=seen.sessions;
        ask_start(q,1,large);
        CHECK(started(q,1) && stream(q,1).start_error==vtstream::Busy && seen.sessions==sessions,"one too many: %d",stream(q,1).start_error);
        for (unsigned n=1;n<=many;n++) {go_on(p,n,id[n],3,8);CHECK(stream(p,n).right==8,"large %u beside it: %u of 8",n,stream(p,n).right);}
        stop(p,1);
        ask_start(q,1,large);
        CHECK(started(q,1) && stream(q,1).started,"after one ended: %d",stream(q,1).start_error);
        go_on(q,1,id[0],0,5);
        CHECK(stream(q,1).right==5,"after one ended: %u of 5",stream(q,1).right);
        end("one too many");
    }
    // A session whose stream broke keeps its memory, and its place, until it can go on.
    for (int place=0;place<2;place++) {
        begin();
        Program &p=program(),&q=program();
        const Kind k=place ? small : large;
        const unsigned n=place ? 3 : many;
        int64_t id=0,other=0;
        plan_now.error_at=4;plan_now.victim=1;
        for (unsigned i=1;i<=n;i++) {ask_start(p,i,k);started(p,i);}
        if (place) {ask_start(q,1,k);started(q,1);}
        go_on(p,1,id,0,8);
        CHECK(stream(p,1).right==3 && !stream(p,1).failed,"broken at the fourth: %u right, %u errors",stream(p,1).right,stream(p,1).failed);
        ask_start(q,2,k);
        CHECK(started(q,2) && stream(q,2).start_error==vtstream::Busy,"what a broken one needs was given away: %d",stream(q,2).start_error);
        go_on(p,1,id,0,6);
        CHECK(stream(p,1).right==9,"it goes on: %u right, %u errors",stream(p,1).right,stream(p,1).failed);
        if (stream(q,2).started) go_on(q,2,other,0,6);
        end("kept");
    }
    // Neither does an open one grow into it.
    {
        begin();
        Program &p=program(),&q=program();
        int64_t id[8]={},small_id=0;
        plan_now.error_at=4;plan_now.victim=1;
        for (unsigned n=1;n<=many;n++) {ask_start(p,n,large);started(p,n);}
        ask_start(q,1,small);started(q,1);
        go_on(p,1,id[1],0,8);
        go_on(q,1,small_id,0,5);
        go_on(q,1,small_id,0,5,&large);
        CHECK(stream(q,1).right==5 && stream(q,1).failed>=4,"grew into what was kept: %u right, %u errors",stream(q,1).right,stream(q,1).failed);
        for (unsigned n=1;n<=many;n++) {const unsigned right=stream(p,n).right;go_on(p,n,id[n],0,5);CHECK(stream(p,n).right==right+5,"kept from growth, %u: %u right",n,stream(p,n).right-right);}
        end("kept from growth");
    }
    // A small one becomes large in the middle, and that is too much: errors, one for each frame, the others go on, and what the program
    // begins next is refused, or fits.
    {
        begin();
        Program &p=program(),&q=program();
        int64_t id[8]={},small_id=0;
        for (unsigned n=1;n<=many;n++) {ask_start(p,n,large);CHECK(started(p,n) && stream(p,n).started,"large %u",n);go_on(p,n,id[n],0,3);}
        ask_start(q,1,small);started(q,1);
        Stream &s=stream(q,1);
        go_on(q,1,small_id,0,5);
        CHECK(s.right==5,"small: %u",s.right);
        go_on(q,1,small_id,0,9,&large);
        CHECK(s.right==5 && !s.wrong && s.failed>=8 && s.said && s.failure==vtstream::Malfunction,"it grew: %u right, %u dropped, %u of them with an error (%d)",s.right,s.dropped,s.failed,s.failure);
        go_on(q,1,small_id,0,3);
        CHECK(s.failed==s.dropped || s.failed>=11,"after that: %u errors for %u frames",s.failed,s.dropped);
        once("grew",s);
        ask_start(q,2,large);
        CHECK(started(q,2) && stream(q,2).start_error==vtstream::Busy,"large from the beginning: %d",stream(q,2).start_error);
        small_id=0;
        ask_start(q,3,small);
        CHECK(started(q,3) && stream(q,3).started,"small again");
        go_on(q,3,small_id,0,5);
        CHECK(stream(q,3).right==5,"small again: %u",stream(q,3).right);
        for (unsigned n=1;n<=many;n++) {go_on(p,n,id[n],3,8);CHECK(stream(p,n).right==8,"large %u beside it: %u of 8",n,stream(p,n).right);}
        report("grew");
        end("grew");
    }
    // A large one becomes small: there is room for another large one.
    {
        begin();
        Program &p=program(),&q=program();
        int64_t id[8]={},other=0;
        for (unsigned n=1;n<=many;n++) {ask_start(p,n,large);started(p,n);go_on(p,n,id[n],0,3);}
        go_on(p,1,id[1],0,6,&small);
        CHECK(stream(p,1).right==9,"it shrank: %u right",stream(p,1).right);
        ask_start(q,1,large);
        CHECK(started(q,1) && stream(q,1).started,"beside one that shrank: %d",stream(q,1).start_error);
        go_on(q,1,other,0,5);
        CHECK(stream(q,1).right==5,"beside one that shrank: %u right",stream(q,1).right);
        end("shrank");
    }
    // The firmware wants more pictures than were reckoned: errors, and the next time it is known.
    {
        begin();
        Program &p=program();
        int64_t id[8]={};
        plan_now.pictures=16;
        for (unsigned n=1;n<=2;n++) {ask_start(p,n,large);started(p,n);}
        for (unsigned n=1;n<=2;n++) if (stream(p,n).started) go_on(p,n,id[n],0,9);
        CHECK(stream(p,1).failed>=8 && stream(p,1).said,"16 pictures: %u right, %u dropped, %u errors",stream(p,1).right,stream(p,1).dropped,stream(p,1).failed);
        ask_start(p,3,large);
        CHECK(started(p,3) && stream(p,3).start_error==vtstream::Busy,"16 pictures, again: %d",stream(p,3).start_error);
        stop(p,2);
        ask_start(p,3,large);
        started(p,3);
        if (stream(p,3).started) {go_on(p,3,id[3],0,5);CHECK(stream(p,3).right==5,"16 pictures, alone: %u",stream(p,3).right);}
        end("more pictures");
    }
    // It broke, and no frame comes to begin with: dropped for a while, and then the program is told. What it begins next works.
    for (int async=0;async<2;async++) {
        begin();
        plan_now.error_at=9;plan_now.victim=1;
        Program &p=program(),&q=program();
        ask_start(p,1,small);started(p,1);
        ask_start(q,1,small);started(q,1);
        Stream &s=stream(p,1);
        for (unsigned i=0;i<150;i++) {give_frame(p,1,i,i%200,async);give_frame(q,1,i,i%20,async);turn(3);}
        CHECK(until([&] {return all_back(s) && all_back(stream(q,1)) && s.replies==150;}),"no beginning: %u answers, %zu came back",s.replies,s.given.size());
        CHECK(s.right==8 && s.failed>=70 && s.said && s.failure==vtstream::Malfunction,"no beginning, async %d: %u right, %u dropped, %u of them with an error (%d)",async,s.right,s.dropped,s.failed,s.failure);
        CHECK(stream(q,1).right==150,"the sound one: %u",stream(q,1).right);
        once("no beginning",s);
        int64_t id=0;
        ask_start(p,2,small);
        CHECK(started(p,2) && stream(p,2).started,"a new one");
        go_on(p,2,id,0,5);
        CHECK(stream(p,2).right==5,"a new one: %u right",stream(p,2).right);
        // The same session, begun again.
        ask_start(p,1,small);
        CHECK(started(p,1) && stream(p,1).started,"the same one again");
        id=1000;
        const unsigned failed=s.failed,right=s.right;
        go_on(p,1,id,0,5);
        CHECK(s.right==right+5 && s.failed==failed,"the same one again: %u right, %u errors",s.right-right,s.failed-failed);
        end("no beginning");
    }
}
static void trouble(void)
{
    const Kind k={0,640,360,false},k2={1,848,480,true};
    // The size changes in the middle, and back.
    for (int async=0;async<2;async++) {
        begin();
        Program &p=program();
        ask_start(p,1,k);
        started(p,1);
        Stream &s=stream(p,1);
        int64_t id=0;
        for (int round=0;round<4;round++) {
            const Kind now={0,round&1 ? 1280u : 640u,round&1 ? 720u : 360u,false};
            for (unsigned i=0;i<12;i++) {const unsigned before=s.replies;give_sample(p,s,id++,sample(now,i),crc_of(now,i),async);CHECK(until([&] {return s.replies>before;}),"answer");}
        }
        CHECK(until([&] {return all_back(s);}) && s.right==48 && !s.wrong && !s.dropped,"size change, async %d: %u right %u wrong %u dropped",async,s.right,s.wrong,s.dropped);
        CHECK(seen.while_on>20,"%u blocks given back while on",seen.while_on);
        end("size");
    }
    // A decoder that hands out in the order of display: slower, but nothing is lost and nobody waits for ever.
    for (int async=0;async<2;async++) {
        begin();
        plan_now.by_display=true;
        Program &p=program();
        ask_start(p,1,k);
        started(p,1);
        Stream &s=stream(p,1);
        for (unsigned i=0;i<13;i++) {const unsigned before=s.replies;give_frame(p,1,i,model_order(i,13),async);CHECK(until([&] {return s.replies>before;}),"answer");}
        CHECK(until([&] {return all_back(s);}),"display order, async %d",async);
        once("display",s);
        CHECK(!s.wrong && s.right>=(async ? 10u : 1u),"display order, async %d: %u right %u dropped",async,s.right,s.dropped);
        end("display");
    }
    // Things that break, with a sound program next to it.
    struct {const char *name; struct plan plan; bool all;} cases[8]={};
    cases[0].name="session error";cases[0].plan.error_at=9;cases[0].plan.victim=1;
    cases[1].name="crash";cases[1].plan.crash_at=9;cases[1].plan.victim=1;cases[1].all=true;
    cases[2].name="watchdog";cases[2].plan.watchdog_at=9;cases[2].plan.victim=1;cases[2].all=true;
    cases[3].name="stray access";cases[3].plan.stray_at=9;cases[3].plan.victim=1;cases[3].all=true;
    cases[4].name="lost picture";cases[4].plan.lost_picture=5;cases[4].plan.victim=1;
    cases[5].name="no answer to close";cases[5].plan.deaf_close=true;cases[5].plan.victim=1;cases[5].plan.error_at=9;cases[5].all=true;
    cases[6].name="too many buffers";cases[6].plan.many=true;cases[6].all=true;
    cases[7].name="TLB does not answer";cases[7].plan.sync_stuck=true;cases[7].plan.error_at=9;cases[7].plan.victim=1;cases[7].all=true;
    for (const auto &x : cases) for (int async=0;async<2;async++) {
        begin();
        Program &p=program(),&q=program();
        plan_now=x.plan;
        ask_start(p,1,k);started(p,1);
        ask_start(q,2,k2);started(q,2);
        Stream &s=stream(p,1),&t=stream(q,2);
        for (unsigned i=0;i<60;i++) {
            if (i==20 && x.all) plan_now=(struct plan){};        // it was a single accident
            if (s.started) give_frame(p,1,i,i%15,async);
            if (t.started) give_frame(q,2,i,i%15,async);
            turn(12);
        }
        CHECK(until([&] {return all_back(s) && all_back(t);}),"%s: frames are missing",x.name);
        CHECK(!s.wrong && !t.wrong,"%s: %u and %u wrong",x.name,s.wrong,t.wrong);
        CHECK(s.replies==s.want.size() && t.replies==t.want.size(),"%s: %u answers to %zu frames, %u to %zu",x.name,s.replies,s.want.size(),t.replies,t.want.size());
        if (!x.all) CHECK(t.right==60 && !t.dropped,"%s: the sound program had %u of 60",x.name,t.right);
        else if (!strcmp(x.name,"crash")) CHECK(s.right>=30 && t.right>=30,"%s: %u and %u pictures",x.name,s.right,t.right);
        if (!async) {char a[1024];vt_status(a,sizeof a);printf("%-20s %u right %u dropped %u errors (%d); the other %u right %u dropped %u errors | %s",x.name,s.right,s.dropped,s.errors,s.last_error,t.right,t.dropped,t.errors,strstr(a,"power-ups"));}
        end(x.name);
    }
    // It crashes each time: after three nobody gets it any more, and it can be switched on again.
    begin();
    {
        Program &p=program();
        plan_now.crash_at=3;
        unsigned refused=0;
        for (unsigned n=1;n<8;n++) {ask_start(p,n,k);started(p,n);refused+=!stream(p,n).started;if (stream(p,n).started) for (unsigned i=0;i<6;i++) {give_frame(p,n,i,i,true);turn(8);}turn(100);}
        CHECK(refused>=4,"%u refused",refused);
        report("crashes");
        plan_now=(struct plan){};
        CHECK(!vt_switch(false) && !vt_switch(true),"off and on");
        ask_start(p,1,k);
        CHECK(started(p,1) && stream(p,1).started,"after that");
        end("crashes");
    }
    // Damaged streams: bits, lengths, missing frames.
    for (int strict=0;strict<2;strict++) for (unsigned codec=0;codec<3;codec++) {
        begin();
        plan_now.strict=strict;
        const Kind kind={codec,640,360,false};
        Program &p=program();
        ask_start(p,1,kind);started(p,1);
        Stream &s=stream(p,1);
        srand(codec+1);
        int64_t id=0;
        for (unsigned i=0;i<200;i++) {
            if (!s.started) {turn(3);ask_start(p,1,kind);started(p,1);}
            auto d=sample(kind,i%20);
            const int how=rand()%6;
            if (how==0) d[size_t(rand())%d.size()]^=uint8_t(1+rand()%255);
            if (how==1) d.resize(size_t(rand())%d.size()+1);
            if (how==2 && rand()%2) continue;
            give_sample(p,s,id++,d,how<2 ? 0 : crc_of(kind,i%20),rand()&1);
            turn(4);
            if (s.errors) s.started=false;                       // it is over: a new one
            s.errors=0;
        }
        CHECK(until([&] {return all_back(s) && s.replies==s.want.size();}),"damaged: %u answers to %zu",s.replies,s.want.size());
        once("damaged",s);
        CHECK(!s.untaken,"damaged: %u frames were not taken",s.untaken);
        printf("damaged, strict %d, codec %u: %u right, %u other, %u dropped\n",strict,codec,s.right,s.wrong,s.dropped);
        CHECK(s.right>(strict ? 0u : 40u),"%u right",s.right);
        end("damaged");
    }
    // A session that ends in the middle: at each moment, and also from another thread, while a frame is waited for (vtplay -n).
    for (unsigned codec=0;codec<3;codec++) for (unsigned at=0;at<30;at++) for (int async=0;async<2;async++) {
        begin();
        Program &p=program();
        const Kind kind={codec,640,360,false};
        for (unsigned n=1;n<4;n++) {
            ask_start(p,n,kind);
            CHECK(started(p,n) && stream(p,n).started,"session %u",n);
            Stream &s=stream(p,n);
            for (unsigned i=0;i<5;i++) {give_frame(p,n,i,i,async);if (at%3==0) turn();}
            turn(at/3);
            plain(p,n,cc("dinv"));
            give_frame(p,n,5,5,async);                           // too late
            const uint64_t from=iris_hw_ns();
            CHECK(until([&] {return s.invalid;}) && until([&] {return all_back(s);}),"cut off at %u: %zu frames given, %zu came back",at,s.want.size(),s.given.size());
            CHECK(iris_hw_ns()-from<1000000000,"cut off at %u: it took %llu ms",at,(unsigned long long)(iris_hw_ns()-from)/1000000);
            CHECK(s.errors<=1 && s.replies==6 && !s.wrong,"cut off at %u: %u errors, %u answers",at,s.errors,s.replies);
            p.send(p.message(cc("-dec"),0,s.uuid,0));
        }
        end("cut off");
    }
    // Samples over 2 MiB come in pieces. The size of a piece is up to the program; some never come to an end.
    for (const size_t piece : {size_t(1),size_t(7),size_t(100),size_t(900)}) {
        begin();
        Program &p=program();
        ask_start(p,1,k);started(p,1);
        Stream &s=stream(p,1);
        for (unsigned i=0;i<12;i++) {
            if (i%4==2) {
                auto b=p.message(cc("dfrm"),More,s.uuid,p.next_request++);
                Program::s64(b,cc(",frm"),1000+i);
                Program::para(b,cc(",sbf"),cc("=sbf"),"abcdefg",7);
                p.send(b);
            }
            give_sample(p,s,i,sample(k,i),crc_of(k,i),i&1,i%3==1 ? 2u<<20 : piece);
            turn(3);
        }
        CHECK(until([&] {return all_back(s);}) && s.right==12,"pieces of %zu: %u right, %u dropped, %u not taken",piece,s.right,s.dropped,s.untaken);
        auto b=p.message(cc("dfrm"),Request,s.uuid,p.next_request++);
        Program::para(b,cc(",sbf"),cc("=sbf"),"abcdefg",7);
        CHECK(!p.send(b),"a last piece without a first");
        const std::vector<uint8_t> large(17u<<20,7);             // more than a frame may have
        give_sample(p,s,50,large,0,true);
        CHECK(s.untaken==1 && s.given[50]==1,"17 MiB: %u not taken",s.untaken);
        give_sample(p,s,51,sample(k,0),crc_of(k,0),true);
        CHECK(until([&] {return all_back(s);}) && s.right==13,"after that");
        end("pieces");
    }
    // A program that does not read its messages for a while: they are sent once more.
    for (const uint64_t pause : {300u,5000u}) {
        begin();
        Program &p=program();
        ask_start(p,1,k);started(p,1);
        Stream &s=stream(p,1);
        for (unsigned i=0;i<6;i++) give_frame(p,1,i,i,true);
        until([&] {return !p.in.empty();});
        p.mute=true;
        p.most_messages=p.in.size()+2;
        const uint64_t from=iris_hw_ns();
        while (iris_hw_ns()-from<pause*1000000) turn();
        p.mute=false;
        p.most_messages=1000000;
        if (pause<2000) CHECK(until([&] {return all_back(s);}) && !s.wrong,"not read for %llu ms: %zu of 6 came back",(unsigned long long)pause,s.given.size());
        give_frame(p,1,10,0,true);
        CHECK(until([&] {return s.given.count(10);}),"it reads again");
        end("not read");
    }
    // Killed in the middle, at many moments; the other program does not notice.
    for (unsigned at=1;at<60;at+=2) {
        begin();
        Program &p=program(),&q=program();
        ask_start(p,1,k);ask_start(q,2,k2);
        for (unsigned i=0;i<at;i++) {
            if (stream(p,1).started) give_frame(p,1,i,i,true);
            turn();
        }
        p.close();
        started(q,2);
        for (unsigned i=0;i<12;i++) {give_frame(q,2,i,i,true);turn(2);}
        CHECK(until([&] {return all_back(stream(q,2));}) && stream(q,2).right==12,"killed at %u: %u",at,stream(q,2).right);
        CHECK(p.dropped,"killed at %u: still known",at);
        end("killed");
    }
    // One that does not answer, one that sends no more, off in the middle, an operation at work.
    for (int how=0;how<4;how++) {
        begin();
        operation=how==3;
        Program &p=program();
        ask_start(p,1,k);started(p,1);
        Stream &s=stream(p,1);
        CHECK(s.started==(how!=3),"start");
        if (how<2) {
            p.deaf=true;
            for (unsigned i=0;i<60;i++) {give_frame(p,1,i,i%15,how);turn(3);}
            until([&] {return s.replies==60;});
            CHECK(s.replies==60,"deaf: %u answers, %u errors",s.replies,s.errors);
            p.deaf=false;
            give_frame(p,1,100,0,true);
            CHECK(until([&] {return s.given.count(100);}),"it listens again");
        } else if (how==2) {
            for (unsigned i=0;i<10;i++) give_frame(p,1,i,i,true);
            turn(3);
            CHECK(!vt_switch(false),"off in the middle");
            turn(3);
            CHECK(s.replies==10 && all_back(s),"off: %u answers, %zu came back",s.replies,s.given.size());
            give_frame(p,1,20,0,true);
            CHECK(s.untaken==1,"a frame after off was taken");
            ask_start(p,1,k);turn();
            CHECK(stream(p,1).start_error<0,"start after off");
        }
        operation=false;
        end("deaf");
    }
    // Every piece of memory that is not there, one after the other.
    for (int kind=0;kind<2;kind++) for (int at=1;;at++) {
        begin();
        Program &p=program();
        seen.memory=0;
        if (kind) plan_now.memory_at=at;
        else alloc_at=at;
        ask_start(p,1,k);started(p,1);
        Stream &s=stream(p,1);
        for (unsigned i=0;i<20 && s.started;i++) {give_frame(p,1,i,i%10,i&1);turn(4);}
        until([&] {return s.replies==s.want.size() && all_back(s);},3000);
        CHECK(s.replies==s.want.size() && all_back(s) && !s.wrong,"memory %d %d: %u answers to %zu",kind,at,s.replies,s.want.size());
        const bool through=kind ? seen.memory<at : alloc_at>0;
        alloc_at=0;
        end("memory");
        if (through) {printf("memory: %d places\n",at-1);break;}
    }
}
static void fuzz(unsigned seed,unsigned count)
{
    srand(seed);
    // What real programs send, to change it.
    std::vector<std::vector<uint8_t>> known;
    begin();
    Program &p=program();
    p.record=&known;
    for (unsigned c=0;c<3;c++) {
        const Kind k={c,640,360,c==1};
        ask_start(p,c+1,k);started(p,c+1);
        for (unsigned i=0;i<9;i++) {give_frame(p,c+1,i,i,i&1);turn(3);}
        plain(p,c+1,cc("dfin"));plain(p,c+1,cc("dsup"));plain(p,c+1,cc("dinv"));turn(9);p.send(p.message(cc("-dec"),0,stream(p,c+1).uuid,0));
    }
    auto b=p.message(cc("dcop"),Request,stream(p,1).uuid,5);
    Plist l;uint8_t bytes[300];
    const int top=l.string("UsingHardwareAcceleratedVideoDecoder");
    Program::para(b,cc(",key"),cc("=pls"),bytes,l.write(top,bytes,sizeof bytes));
    p.send(b);
    for (const uint32_t t : {cc("+enc"),cc("esta"),cc("efrm")}) p.send(p.message(t,Request,stream(p,1).uuid,3));
    p.record=nullptr;
    end("record");
    fuzzing=true;
    unsigned answers=0,shown=0;
    for (unsigned round=0;round<count;round++) {
        begin();
        tampering=rand()%2;
        plan_now.strict=rand()%2;
        Program *q[2]={&program(),&program()};
        for (unsigned c=0;c<3;c++) for (Program *x : q) {
            Stream &s=stream(*x,c+1);
            name(s.uuid,c+1);
            s.k={c,640,360,c==1};s.w=640;s.h=360;
            if (rand()%2) ask_start(*x,c+1,s.k);
        }
        turn(20);
        for (unsigned i=0;i<200;i++) {
            Program &x=*q[rand()%2];
            if (x.gone) continue;
            const unsigned c=unsigned(rand()%3)+1;
            if (rand()%8==0 && !stream(x,c).started) ask_start(x,c,stream(x,c).k);
            if (rand()%2 && stream(x,c).started) {give_frame(x,c,int64_t(10000+i),i%12,rand()%2);if (rand()%2) turn();continue;}
            const auto &from=known[size_t(rand())%known.size()];
            auto m=from;
            for (int n=rand()%4;n>0;n--) switch (rand()%7) {
            case 0: m[size_t(rand())%m.size()]=uint8_t(rand());break;
            case 1: m[size_t(rand())%m.size()]^=uint8_t(1<<rand()%8);break;
            case 2: m.resize(size_t(rand())%m.size()+1);break;
            case 3: {const size_t at=size_t(rand())%m.size()&~3ull;static const uint32_t odd[]={0,1,7,8,0x7fffffff,0x80000000,0xffffffff,0xfffffff8,16,47};uint8_t v[4];put32(v,odd[rand()%10]);for (size_t j=0;j<4 && at+j<m.size();j++) m[at+j]=v[j];break;}
            case 4: m.insert(m.end(),size_t(rand()%200),uint8_t(rand()));break;
            case 5: if (m.size()>120) {const size_t at=48+size_t(rand())%(m.size()-60);m.erase(m.begin()+long(at),m.begin()+long(at)+1+rand()%8);}break;
            case 6: {const auto &o=known[size_t(rand())%known.size()];const size_t at=size_t(rand())%m.size();if (at<o.size()) m.insert(m.begin()+long(at),o.begin()+long(at),o.end());break;}
            }
            // An answer to something that was asked, now and then to something else.
            uint32_t ids[5]={uint32_t(rand()%6),1,2,0xffffffff,0};
            if (m.size()>47 && be32(m.data()+12)==GuestReply) put64(m.data()+32,uint64_t(100+rand()%300));
            x.send(m,ids,unsigned(rand()%5));
            if (rand()%3==0) turn(unsigned(rand()%4));
            if (rand()%200==0) {x.close();x.c=x.c;}
        }
        for (Program *x : q) for (auto &s : x->streams) for (const auto &w : s.second.want) if (w.first>=10000) {
            CHECK(until([&] {return s.second.given.count(w.first) || s.second.forgotten || x->gone;},4000),"frame %lld never came back",(long long)w.first);
            CHECK(s.second.given[w.first]<=1,"frame %lld came %d times",(long long)w.first,s.second.given[w.first]);
        }
        turn(30);
        for (Program *x : q) for (auto &s : x->streams) {answers+=s.second.replies;shown+=s.second.right;}
        end("fuzz");
        tampering=false;
        if (failures) {printf("^ seed %u round %u\n",seed,round);break;}
    }
    fuzzing=false;
    printf("fuzz: %u rounds, %u pictures\n",count,shown);
    (void)answers;
}
// Real threads: the decoder's, and one or two for each program. For the thread sanitizer.
static std::atomic<bool> over;
static void *decoder_thread(void *)
{
    while (!over) {
        const uint32_t wait=vt_round();
        vt_os_lock();
        if (!rung && wait) {
            struct timespec t={0,300000};
            held=false;
            pthread_cond_timedwait_relative_np(&bell,&lock,&t);
            held=true;
        }
        rung=false;
        vt_os_unlock();
        pthread_mutex_lock(&decoder);
        iris_hw_ms(wait>5 ? 5 : wait);                           // the model's time
        pthread_mutex_unlock(&decoder);
    }
    return nullptr;
}
static std::atomic<unsigned> all_right,all_wrong,all_dropped,stuck;
static void *program_thread(void *argument)
{
    unsigned seed=unsigned(uintptr_t(argument));
    for (unsigned life=0;life<6;life++) {
        auto p=new Program;
        p->open();
        if (!p->c) {delete p;usleep(1000);continue;}
        const Kind k={unsigned(rand_r(&seed))%3,rand_r(&seed)%2 ? 640u : 848u,rand_r(&seed)%2 ? 360u : 480u,false};
        ask_start(*p,life+1,k);
        Stream &s=stream(*p,life+1);
        for (unsigned i=0;i<60000 && s.start_error>0;i++) {p->handle();usleep(50);}
        if (s.start_error>0) stuck++;
        const bool killed=rand_r(&seed)%3==0;
        for (unsigned i=0;i<40 && s.started;i++) {
            const unsigned before=s.replies;
            give_frame(*p,life+1,i,i%20,rand_r(&seed)%4);
            for (unsigned j=0;j<60000 && s.replies==before;j++) {p->handle();if (j) usleep(20);}
            if (s.replies==before) {stuck++;break;}
            if (killed && i==20) break;
        }
        if (!killed && s.started) {
            if (rand_r(&seed)%2) plain(*p,life+1,cc("dinv"));    // now, or when all are back
            for (unsigned j=0;j<60000 && !all_back(s);j++) {p->handle();usleep(20);}
            if (!all_back(s)) stuck++;
        }
        all_right+=s.right;all_wrong+=s.wrong;all_dropped+=s.dropped;
        p->close();
        // The thread is through with it soon.
        for (unsigned j=0;j<100000;j++) {vt_os_lock();const bool d=p->dropped;vt_os_unlock();if (d) break;usleep(50);}
        vt_os_lock();
        const bool d=p->dropped;
        vt_os_unlock();
        if (d) delete p;
        else stuck++;
    }
    return nullptr;
}
static void threads(void)
{
    threaded=true;
    begin();
    pthread_t t,u[4];
    pthread_create(&t,nullptr,decoder_thread,nullptr);
    for (unsigned i=0;i<4;i++) pthread_create(&u[i],nullptr,program_thread,reinterpret_cast<void *>(uintptr_t(i*977+5)));
    for (unsigned i=0;i<4;i++) pthread_join(u[i],nullptr);
    report("threads");
    CHECK(!vt_switch(false),"off");
    over=true;
    pthread_join(t,nullptr);
    threaded=false;
    CHECK(!stuck && !all_wrong && all_right>200,"threads: %u right %u wrong %u dropped %u stuck",all_right.load(),all_wrong.load(),all_dropped.load(),stuck.load());
    end("threads");
}
int main(int argc,char **argv)
{
    const char *what=argc>2 ? argv[2] : "play";
    if (argc<2 || !model_firmware(argv[1])) {printf("no firmware image\n");return 2;}
    setvbuf(stdout,nullptr,_IOLBF,0);
    model_quiet(true);
    if (!strcmp(what,"play")) play();
    else if (!strcmp(what,"memory")) memory();
    else if (!strcmp(what,"trouble")) trouble();
    else if (!strcmp(what,"fuzz") && argc>4) fuzz(unsigned(atoi(argv[3])),unsigned(atoi(argv[4])));
    else if (!strcmp(what,"threads")) threads();
    else return 2;
    printf("vt %s: %u checks, %u failures\n",what,checks.load(),failures.load());
    return failures!=0;
}
