// SPDX-License-Identifier: BSD-2-Clause-Patent
// The kernel's side of VideoToolbox's paravirtualized decoder, over the streams of PongIrisServe.h. The protocol is the one that
// UniXNU QcomIris d037ff9 (kernel/VtHost.cpp, same licence) worked out; this is a smaller host for it: decoders only, pictures are
// copied into the program's surfaces, and one thread does everything that touches the decoder.
//   A program's thread brings a message (vt_message): it is checked, put into a list, and answered at once where nothing has to
//   happen first. The one thread (vt_round) opens and closes streams, feeds, copies and tells the program.
//   A frame's way: Waiting -> Inside the decoder -> its picture is there, Asking the program for a surface -> Ready -> copied and
//   Shown -> gone when the program says so.
//   Every frame that a program sent is handed over exactly once: with its picture, or as dropped. VideoToolbox (26A428) insists:
//   it waits for ever for one that is missing. An error as the answer to a frame (dfrm) is not enough, it wants the hand-over
//   (Demt) as well, before the error; only when the message itself could not be sent it does that alone. And it no longer
//   listens once a session's end (dinv) is answered, so that answer waits until the program has seen all frames.
//   A stream that breaks is closed and opened again at the next frame that needs no other one; what is in between is dropped. After
//   three times, after many frames without such a one, or if there is no memory for what it needs now, the session is over: every
//   frame that is not handed over yet, and all that still come, are handed over with an error, so that the program makes a new one.
//   After three failures of the block itself nobody gets it any more, and VideoToolbox decodes as without us.
//   A session is only begun if its stream fits beside all others (fits), and then its memory and its place stay its own, also while
//   it has no stream. Else VideoToolbox goes on to the next decoder in its list, the software one: only the beginning can do that.
// Message bytes are a copy; surfaces and frames are found by number, never by an address from outside.
#include <sys/errno.h>
#include <stdarg.h>
#include "PongVtHost.h"
#include "PongVtStream.h"
extern "C" int vsnprintf(char *,size_t,const char *,va_list);
using namespace vtwire;
using vtstream::Ok; using vtstream::BadParameter; using vtstream::BadSession; using vtstream::NoMemory; using vtstream::NoDecoder; using vtstream::BadData;
using vtstream::Unsupported; using vtstream::Malfunction; using vtstream::Busy; using vtstream::NoProperty;

namespace {
constexpr uint64_t ms=1000000;
constexpr unsigned MostClients=48, MostSessions=16, MostFrames=48, MostKnown=32;        // sessions, frames, surfaces: of one program, session, session
constexpr unsigned StreamsEach=3, Ahead=6;                      // decoders for one program; frames under way before a program waits
constexpr uint32_t MostUnit=16u<<20, MostBytes=64u<<20;         // one access unit, and all that wait
constexpr uint64_t Linger=5000*ms, Patience=2000*ms, Quiet=500*ms;      // power stays on; for an answer; for a picture
constexpr unsigned MostFailures=3, MostEmpty=4, MostSkipped=60;     // skipped: frames in a row that wait for one to begin with

enum State : uint8_t {Waiting, Inside, Asking, Ready, Drop, Shown};
struct Frame {
    Frame *next;
    State state; bool async,owed,sync,hidden,holds,busy,late;   // owed: its dfrm has no answer yet; holds: a picture of the decoder; late: Demt could not be sent
    int error;                                                  // its session is over, and the program is to know
    int64_t id; uint64_t request,tag,asked,since;
    uint8_t *bytes; uint32_t n,room;
    struct iris_picture picture;
    uint8_t pixels[16]; struct vt_surface surface;
};
struct Session {
    Session *next; struct vt_client *client;
    uint8_t uuid[16];
    vtstream::Format *format;                                   // of the program's threads
    struct iris_kind kind; bool full;
    bool start,stop,answer_stop,finish,gone;                    // asked for
    uint64_t start_request,stop_request,finish_request;
    bool started,open,need_sync,mixed,over;                     // mixed: pictures do not come in the order of decoding; over: failed for good
    unsigned stream,failures,frames,empty,skipped;              // empty: how often in a row no picture came
    uint64_t needs;                                             // of IRIS_STREAM_MEMORY, while it is started
    uint64_t tags,newest,moved;
    Frame *first;
    struct {uint8_t *bytes; uint32_t n; int64_t id; int32_t flags;} part;   // of a large sample, which comes in pieces. The programs' threads'
    void *surfaces; struct {uint32_t id; struct vt_surface s;} known[MostKnown]; unsigned knowns;
};
}
struct vt_client {struct vt_client *next; void *port; Session *sessions; unsigned count; bool closed,busy,leaving;};    // leaving: inside vt_client_close
namespace {
struct vt_client *clients;
bool enabled;
uint64_t requests=100;                                          // numbers of our own requests
uint32_t bytes_now;
Plist list_scratch; uint8_t message_scratch[4096];              // under the lock
struct {struct iris_state *c; bool up; uint64_t idle,memory; unsigned failures; const char *why; char last[96];} unit;
struct {uint32_t clients,sessions,refused,frames,shown,dropped,failed,over,lost,boots,boot_us,most_us,unknown,returned; uint64_t copied,copy_ns;} count;

// ---- Messages to a program, under the lock ----
bool send(const Session *s,const Writer &w) {return w.ok() && !s->client->closed && vt_os_send(s->client->port,message_scratch,w.size());}
void status(struct vt_client *c,uint32_t type,const uint8_t *uuid,uint64_t request,int error)
{
    Writer w(message_scratch,sizeof message_scratch);
    w.header(type,Reply,uuid,request);
    w.s32(cc(",err"),error);
    if (!c->closed) vt_os_send(c->port,message_scratch,w.size());
}
void answer(const Session *s,const Frame *f)                            // a dfrm's
{
    Writer w(message_scratch,sizeof message_scratch);
    w.header(cc("dfrm"),Reply,s->uuid,f->request);
    w.s32(cc(",err"),f->error);
    w.u32(cc(",inf"),f->async ? 1 : 0);
    send(s,w);
}
void give_back(const Session *s,const uint8_t *pixels)                  // a surface that nothing was put into
{
    Writer w(message_scratch,sizeof message_scratch);
    w.header(cc("Dfub"),HostRequest,s->uuid,requests++);
    w.uuids(cc(",uu+"),pixels,1);
    send(s,w);
}
bool hand_over(Session *s,Frame *f,bool picture)                        // Demt
{
    Writer w(message_scratch,sizeof message_scratch);
    f->asked=requests++;
    w.header(cc("Demt"),HostRequest,s->uuid,f->asked);
    w.s64(cc(",frm"),f->id);
    w.s32(cc(",err"),f->error);
    w.u32(cc(",inf"),(f->async ? 1 : 0)|(picture ? 0 : 2));             // 2: dropped. An error here would end most players.
    if (picture) w.uuid(cc(",uui"),f->pixels);
    const bool sent=send(s,w);
    if (sent) {if (picture) count.shown++;else count.dropped++;count.failed+=f->error!=0;}
    if (sent || !f->late) f->since=iris_hw_ns();
    f->late=!sent;
    f->state=sent ? Shown : Drop;                                       // once more, for a while: the program does not read its messages
    return sent;
}
void pixel_format(Session *s)                                           // Dpba: what the surfaces should be like
{
    Plist &p=list_scratch;
    p.clear();
    const int format=p.integer(int64_t(s->kind.ten_bit ? s->full ? cc("xf20") : cc("x420") : s->full ? cc("420f") : cc("420v")));
    const int names[]={p.string("Width"),p.string("Height"),p.string("PixelFormatType"),p.string("BytesPerRowAlignment"),p.string("PlaneAlignment"),p.string("IOSurfaceProperties")};
    const int values[]={p.integer(s->kind.width),p.integer(s->kind.height),p.array(&format,1),p.integer(s->kind.ten_bit ? 64 : 128),p.integer(256),p.dict(nullptr,nullptr,0)};
    const int top=p.dict(names,values,6);
    Writer w(message_scratch,sizeof message_scratch);
    w.header(cc("Dpba"),0,s->uuid,0);
    w.plist(cc(",pba"),p,top);
    send(s,w);
}

// ---- Frames, under the lock ----
void bytes_free(uint8_t *&bytes,uint32_t n)
{
    if (bytes) {bytes_now-=n;vt_os_bytes_free(bytes,n);}
    bytes=nullptr;
}
void frame_free(Frame *f)
{
    bytes_free(f->bytes,f->room);
    vt_os_free(f,sizeof *f);
}
void settle(Session *s)                 // answers what was held back, once enough frames are through
{
    for (Frame *f=s->first;f && s->frames<=Ahead;f=f->next) if (f->owed && f->async && !f->error) {f->owed=false;answer(s,f);break;}
    if (s->finish && !s->first) {s->finish=false;status(s->client,cc("dfin"),s->uuid,s->finish_request,Ok);}
}
void frame_done(Session *s,Frame *f)
{
    for (Frame **at=&s->first;*at;at=&(*at)->next) if (*at==f) {*at=f->next;s->frames--;break;}
    if (f->owed) answer(s,f);
    frame_free(f);
    settle(s);
}
// The stream is gone, and what was in it.
void frames_lost(Session *s)
{
    for (Frame *f=s->first;f;f=f->next) {
        if (f->state==Ready) give_back(s,f->pixels);
        if (f->state==Inside || f->state==Asking || f->state==Ready) f->state=Drop;
        f->holds=false;
    }
    s->open=false;
    s->need_sync=true;
}

// ---- The decoder. The lock is held on entry and on return, and given up while it works. ----
void remember(const struct iris_state *c)
{
    const char *why=c && c->up.why ? c->up.why : "?";
    size_t n=0;
    for (;why[n] && n<sizeof unit.last-1;n++) unit.last[n]=why[n];
    unit.last[n]=0;
}
void decoder_off(bool failed)
{
    struct iris_state *c=unit.c;
    if (failed) {unit.failures++;count.lost++;remember(c);}
    vt_os_unlock();
    const int e=iris_serve_end(c);
    vt_os_decoder_done(true);
    vt_os_lock();
    unit.up=false;
    unit.c=nullptr;
    if (e==ENXIO) unit.failures=MostFailures;           // locked until a reboot
    for (struct vt_client *k=clients;k;k=k->next) for (Session *s=k->sessions;s;s=s->next) if (s->open) frames_lost(s);
    vt_os_wake();
}
bool decoder_on(void)
{
    if (unit.up) return true;
    if (unit.failures>=MostFailures || !enabled) return false;
    const uint64_t from=iris_hw_ns();
    vt_os_unlock();
    struct iris_state *c=vt_os_decoder(true);           // refused while kern.pong_iris works: that is no failure
    const int e=c ? iris_serve_start(c) : EBUSY;
    if (c && e) vt_os_decoder_done(true);
    vt_os_lock();
    if (e) {
        if (c && e!=EBUSY) {unit.failures=e==ENXIO ? MostFailures : unit.failures+1;count.lost++;remember(c);}
        return false;
    }
    unit.up=true;
    unit.c=c;
    unit.idle=iris_hw_ns();
    count.boots++;
    count.boot_us=uint32_t((iris_hw_ns()-from)/1000);
    return true;
}
void stream_close(Session *s)
{
    if (!s->open) return;
    s->open=false;
    if (!unit.up) return;
    vt_os_unlock();
    const bool good=iris_stream_close(unit.c,s->stream);
    vt_os_lock();
    unit.idle=iris_hw_ns();
    if (!good) decoder_off(true);
}
bool fits(const Session *s,uint64_t needs)      // beside all other sessions, whether they have a stream now or not
{
    unsigned all=0,ours=0;
    for (const struct vt_client *c=clients;c;c=c->next) for (const Session *o=c->sessions;o;o=o->next) if (o!=s && o->started) {
        all++;
        ours+=c==s->client;
        needs+=o->needs;
    }
    return all<IRIS_STREAMS && ours<StreamsEach && needs<=IRIS_STREAM_MEMORY;
}
int stream_open(Session *s)
{
    unsigned id=0;
    const struct iris_kind k=s->kind;
    const uint64_t needs=iris_kind_memory(&k);
    if (!fits(s,needs)) return Busy;
    if (!decoder_on()) return NoDecoder;
    vt_os_unlock();
    const int e=iris_stream_open(unit.c,&k,&id);
    vt_os_lock();
    unit.idle=iris_hw_ns();
    if (e) return e==EINVAL ? Unsupported : e==EIO ? Malfunction : Busy;
    s->stream=id;
    s->needs=needs;
    s->open=s->need_sync=true;
    s->mixed=false;
    s->empty=0;
    s->newest=0;
    s->moved=iris_hw_ns();
    return Ok;
}
void give_up(Session *s)                // for good
{
    stream_close(s);
    frames_lost(s);
    for (Frame *f=s->first;f;f=f->next) if (f->state!=Shown) {f->state=Drop;f->error=Malfunction;}
    s->started=false;
    s->over=true;
    count.over++;
}
void stream_lost(Session *s)
{
    uint32_t error=0;
    if (s->open && unit.up && iris_stream_failed(s->stream,&error) && error==IRIS_STREAM_FULL) s->failures=MostFailures;        // it would be the same again
    if (++s->failures>=MostFailures) {give_up(s);return;}
    stream_close(s);
    frames_lost(s);
}
void skip(Session *s,Frame *f) {f->state=Drop;s->skipped++;}            // it needs pictures that are not there

// ---- One session, one round. True: something was done. ----
bool feed(Session *s)
{
    bool moved=false;
    for (Frame *f=s->first;f && s->open;f=f->next) {
        if (f->state!=Waiting) continue;
        uint32_t room=0;
        if (s->need_sync && !f->sync) {skip(s,f);moved=true;continue;}
        uint8_t *to=iris_stream_room(s->stream,&room);
        if (!to) break;
        if (f->n>room) {f->state=Drop;s->need_sync=moved=true;continue;}
        f->tag=++s->tags;
        vt_os_unlock();
        memcpy(to,f->bytes,f->n);
        const bool fed=iris_stream_feed(unit.c,s->stream,f->n,f->tag);
        vt_os_lock();
        if (!fed) break;
        s->need_sync=false;
        s->skipped=0;
        bytes_free(f->bytes,f->room);
        f->state=f->hidden ? Drop : Inside;
        s->moved=iris_hw_ns();
        moved=true;
    }
    return moved;
}
bool fetch(Session *s)
{
    bool moved=false;
    while (s->open && iris_stream_pending(s->stream)) {
        struct iris_picture p;
        vt_os_unlock();
        const bool got=iris_stream_picture(unit.c,s->stream,&p);
        vt_os_lock();
        if (!got) break;
        moved=true;
        s->moved=iris_hw_ns();
        s->empty=0;
        s->mixed|=p.tag<s->newest;
        s->newest=p.tag;
        Frame *f=s->first;
        while (f && (f->tag!=p.tag || f->state!=Inside)) f=f->next;
        if (!f) {iris_stream_give(unit.c,s->stream,p.index);continue;}          // of one that was given up
        // In the order of decoding: whatever is before this one and has no picture will never have one.
        if (!s->mixed) for (Frame *g=s->first;g!=f;g=g->next) if (g->state==Inside) g->state=Drop;
        if (p.width!=s->kind.width || p.height!=s->kind.height || p.ten_bit!=s->kind.ten_bit) {
            s->kind.width=p.width;s->kind.height=p.height;s->kind.ten_bit=p.ten_bit;
            pixel_format(s);
        }
        if (s->failures) s->failures-=s->tags%64==0;            // a long good stretch
        f->picture=p;
        f->holds=true;
        f->state=p.broken ? Drop : Asking;                      // something in it was missing or damaged: not to be seen
        if (p.broken) continue;
        f->since=iris_hw_ns();
        f->asked=requests++;
        Writer w(message_scratch,sizeof message_scratch);
        w.header(cc("Dbuf"),HostRequest,s->uuid,f->asked);
        w.s64(cc(",frm"),f->id);
        send(s,w);
    }
    return moved;
}
void let_go(Session *s,Frame *f)
{
    if (f->holds && s->open) {iris_stream_give(unit.c,s->stream,f->picture.index);s->moved=iris_hw_ns();}
    f->holds=false;
}
bool deliver(Session *s)
{
    bool moved=false;
    for (Frame *f=s->first,*after;f;f=after) {
        after=f->next;
        const bool old=iris_hw_ns()-f->since>Patience;
        if (f->state==Ready) {
            if (s->client->closed) break;
            // vt_client_close waits for this: the surface is memory of the program.
            const uint64_t from=iris_hw_ns();
            s->client->busy=f->busy=true;
            vt_os_unlock();
            const bool good=vt_os_copy(s->client->port,&f->surface,&f->picture);
            vt_os_lock();
            s->client->busy=f->busy=false;
            vt_os_wake();
            const uint64_t ns=iris_hw_ns()-from;
            count.copied++;count.copy_ns+=ns;
            if (ns/1000>count.most_us) count.most_us=uint32_t(ns/1000);
            let_go(s,f);
            if (!good) give_back(s,f->pixels);
            hand_over(s,f,good);
            after=f->next;
            moved=true;
        } else if (f->state==Drop) {
            let_go(s,f);
            if (hand_over(s,f,false)) moved=true;
            else if (f->late && old) {frame_done(s,f);moved=true;}
        } else if (f->state==Asking && old) {f->state=Drop;moved=true;}
        else if (f->state==Shown && old) {frame_done(s,f);moved=true;}
    }
    return moved;
}
bool shut(Session *s)                   // ends when no frame is left: the program has seen all of them, or did not answer for two seconds
{
    stream_close(s);
    s->started=false;
    for (Frame *f=s->first;f;f=f->next) {
        if (f->state==Ready) give_back(s,f->pixels);
        if (f->state!=Shown) f->state=Drop;
        f->holds=false;
    }
    if (!s->gone && !s->client->closed) return deliver(s);
    const bool some=s->first;
    while (s->first) frame_done(s,s->first);                    // nobody is there any more
    return some;
}
bool unstick(Session *s)
{
    bool inside=false,waiting=false,held=false;
    for (Frame *f=s->first;f;f=f->next) {inside|=f->state==Inside;waiting|=f->state==Waiting;held|=f->holds;}
    if (!s->open || held || !(inside || waiting)) return false;
    const uint64_t since=iris_hw_ns()-s->moved;
    if (since>Patience) {stream_lost(s);return true;}
    if (!inside || waiting || since<=Quiet) return false;
    // In the order of decoding nothing is held back: a damaged unit gave no picture. One that comes all the same goes back (fetch).
    // Asking for the rest (iris_stream_finish) would cost the references, and with them everything up to the next key frame.
    for (Frame *f=s->first;f;f=f->next) if (f->state==Inside) f->state=Drop;
    s->moved=iris_hw_ns();
    if (++s->empty>=MostEmpty) stream_lost(s);
    return true;
}
bool step(Session *s)
{
    if (s->stop || s->gone || s->client->closed || !enabled) {
        const bool some=s->open || s->stop || s->start,moved=shut(s);
        if (s->first) return moved;
        if (s->stop && s->answer_stop) status(s->client,cc("dinv"),s->uuid,s->stop_request,Ok);
        s->stop=s->answer_stop=false;
        if (s->start && !enabled) {s->start=false;status(s->client,cc("dsta"),s->uuid,s->start_request,NoDecoder);}
        if (s->gone || s->client->closed) s->start=false;
        if (!s->start) return some || moved;
    }
    if (s->start) {
        const int e=stream_open(s);
        s->start=s->over=false;
        s->started=!e;
        s->failures=s->skipped=0;
        if (e) count.refused++;
        else {count.sessions++;pixel_format(s);}
        status(s->client,cc("dsta"),s->uuid,s->start_request,e);
        return true;
    }
    if (!s->started && !s->first) return false;
    if (s->open) {
        s->needs=iris_stream_memory(s->stream);                 // it changes with the size of the pictures
        if (iris_stream_failed(s->stream,nullptr)) {stream_lost(s);return true;}
    }
    bool moved=false;
    if (!s->open) for (Frame *f=s->first;f;f=f->next) if (f->state==Waiting) {
        moved=true;
        if (!s->started || !f->sync) {skip(s,f);continue;}
        if (stream_open(s)) give_up(s);
        break;
    }
    moved|=feed(s);
    if (s->started && s->skipped>=MostSkipped) {give_up(s);return true;}
    moved|=fetch(s);
    moved|=deliver(s);
    return unstick(s) || moved;
}
void sweep(void)                        // sessions and clients that nobody can name any more
{
    for (struct vt_client **at=&clients;*at;) {
        struct vt_client *c=*at;
        for (Session **t=&c->sessions;*t;) {
            Session *s=*t;
            if ((!s->gone && !c->closed) || s->open || s->first) {t=&s->next;continue;}
            *t=s->next;
            c->count--;
            vt_os_unlock();                                     // the last to know it is this thread
            if (s->surfaces) vt_os_surfaces_close(s->surfaces);
            vt_os_free(s->format,sizeof *s->format);
            vt_os_lock();
            bytes_free(s->part.bytes,s->part.n);
            vt_os_free(s,sizeof *s);
            t=&c->sessions;
        }
        if (!c->closed || c->sessions || c->leaving) {at=&c->next;continue;}
        while (*at!=c) at=&(*at)->next;                         // a new one may have come in front
        *at=c->next;
        vt_os_unlock();
        vt_os_drop(c->port);
        vt_os_free(c,sizeof *c);
        vt_os_lock();
        at=&clients;
    }
}

// ---- From the programs' threads. One message of a client at a time. ----
Session *find(const struct vt_client *c,const uint8_t *uuid)
{
    for (Session *s=c->sessions;s;s=s->next) if (!s->gone && !memcmp(s->uuid,uuid,16)) return s;
    return nullptr;
}
void decoders(struct vt_client *c,const Header &h,bool any)             // decs, encs: what we have. No encoders, ever.
{
    static const char *const have[3][3]={{"avc1","local.pong.decoder.avc","Pong Video Decoder - AVC"},{"hvc1","local.pong.decoder.hevc","Pong Video Decoder - HEVC"},
        {"vp09","local.pong.decoder.vp9","Pong Video Decoder - VP9"}};
    Plist &p=list_scratch;
    p.clear();
    int entry[3];
    unsigned n=0;
    for (;any && n<3;n++) {
        const int type=p.string(have[n][0]);
        const int names[]={p.string("VTCodecType"),p.string("CMClassImplementationName"),p.string("IsPreferredInternalPlugin"),p.string("VTRating"),p.string("CMClassImplementationID")};
        const int values[]={p.array(&type,1),p.string(have[n][2]),p.boolean(false),p.integer(400),p.string(have[n][1])};
        entry[n]=p.dict(names,values,5);
    }
    const int top=p.array(entry,n);
    Writer w(message_scratch,sizeof message_scratch);
    w.header(h.type,Reply,h.uuid,h.request);
    w.plist(h.type==cc("encs") ? cc(",enc") : cc(",dec"),p,top);
    w.u32(cc(",ver"),6);
    if (w.ok()) vt_os_send(c->port,message_scratch,w.size());
}
// dcap: how much of a codec we can. AVFoundation asks before it calls a film playable; without an answer it says no, though it would play.
// VideoToolbox asks only for HEVC, whose decoders on Apple's chips differ. Profiles 1 and 2 are Main and Main 10, a level is 30 times its number.
void capabilities(struct vt_client *c,const Header &h,Bytes m)
{
    enum {Level=186};                                           // 6.2, as Linux has it for this decoder (iris_hfi_gen2.c)
    int32_t codec=0;
    if (!enabled || !paramS32(m,cc(",cod"),codec) || uint32_t(codec)!=cc("hvc1")) {status(c,h.type,h.uuid,h.request,NoProperty);return;}
    Plist &p=list_scratch;
    p.clear();
    const int profiles[]={p.integer(1),p.integer(2)},names[]={p.string("1"),p.string("2")};
    const int limit_names[]={p.string("VTIsHardwareAccelerated"),p.string("VTMaxDecodeLevel"),p.string("VTMaxPlaybackLevel")};
    const int limit_values[]={p.boolean(true),p.integer(Level),p.integer(Level)},limits=p.dict(limit_names,limit_values,3);
    const int each[]={limits,limits};
    const int fields[]={p.string("VTSupportedProfiles"),p.string("VTPerProfileSupport")},values[]={p.array(profiles,2),p.dict(names,each,2)};
    Writer w(message_scratch,sizeof message_scratch);
    w.header(h.type,Reply,h.uuid,h.request);
    w.s32(cc(",err"),Ok);
    w.plist(cc(",dca"),p,p.dict(fields,values,2));
    if (w.ok()) vt_os_send(c->port,message_scratch,w.size());
}
void create(struct vt_client *c,const Header &h)
{
    Session *s=find(c,h.uuid);
    if (!s && enabled && c->count<MostSessions && (s=static_cast<Session *>(vt_os_alloc(sizeof *s)))) {
        if (!(s->format=static_cast<vtstream::Format *>(vt_os_alloc(sizeof *s->format)))) {vt_os_free(s,sizeof *s);s=nullptr;}
        else {
            memcpy(s->uuid,h.uuid,16);
            s->client=c;
            Session **at=&c->sessions;
            while (*at) at=&(*at)->next;
            *at=s;
            c->count++;
        }
    }
    if (!s) {status(c,h.type,h.uuid,h.request,enabled ? NoMemory : NoDecoder);return;}
    Plist &p=list_scratch;
    p.clear();
    const int name=p.string("VTHostBuildVersion"),value=p.string("Pong iris"),top=p.dict(&name,&value,1);
    Writer w(message_scratch,sizeof message_scratch);
    w.header(h.type,Reply,h.uuid,h.request);
    w.s32(cc(",err"),Ok);
    w.u32(cc(",ver"),6);
    w.plist(cc(",hin"),p,top);
    send(s,w);
}
void property(struct vt_client *c,const Header &h,Bytes m)              // dsup, dcop: the one that says that it is hardware
{
    static const char hardware[]="UsingHardwareAcceleratedVideoDecoder";
    Plist &p=list_scratch;
    p.clear();
    Writer w(message_scratch,sizeof message_scratch);
    w.header(h.type,Reply,h.uuid,h.request);
    w.s32(cc(",err"),Ok);
    if (h.type==cc("dsup")) {
        const int names[]={p.string("PropertyType"),p.string("ReadWriteStatus")},values[]={p.string("Boolean"),p.string("ReadOnly")};
        const int name=p.string(hardware),value=p.dict(names,values,2);
        w.plist(cc(",sup"),p,p.dict(&name,&value,1));
    } else {
        Param key;
        char name[64];
        if (!param(m,cc(",key"),key) || !plistString(key.value,name,sizeof name) || strcmp(name,hardware)) {status(c,h.type,h.uuid,h.request,NoProperty);return;}
        w.plist(cc(",val"),p,p.boolean(true));
    }
    if (w.ok()) vt_os_send(c->port,message_scratch,w.size());
}
// dsta, without the lock: the format is this thread's until `start` is set.
void begin(struct vt_client *c,Session *s,const Header &h,Bytes m)
{
    Param p;
    int e=param(m,cc(",fds"),p) ? vtstream::format(p.value,*s->format) : BadParameter;
    const struct iris_kind k={s->format->codec,s->format->width,s->format->height,s->format->ten};
    if (!e && !iris_kind_ok(&k)) e=Unsupported;
    vt_os_lock();
    if (s->started || s->first || s->open) s->stop=true;        // once more: what there was ends first
    if (e) {count.refused++;status(c,h.type,h.uuid,h.request,e);}
    else {s->kind=k;s->full=s->format->full;s->start=true;s->start_request=h.request;}
    vt_os_wake();
    vt_os_unlock();
}
// A sample over 2 MiB comes in pieces: messages with `More`, and a last one without. Only the first has the frame's number.
bool part_add(Session *s,Bytes b)
{
    const uint32_t old=s->part.n,n=old+b.n;                     // a message has 24 MiB at most
    auto to=b.n && n<=MostUnit+4096 ? static_cast<uint8_t *>(vt_os_bytes(n)) : nullptr;
    if (!to) return false;
    if (old) memcpy(to,s->part.bytes,old);
    memcpy(to+old,b.p,b.n);
    vt_os_lock();
    bytes_free(s->part.bytes,old);
    s->part.bytes=to;
    s->part.n=n;
    const bool good=(bytes_now+=n)<=MostBytes;
    vt_os_unlock();
    return good;
}
void part_free(Session *s)
{
    if (!s->part.bytes) return;
    vt_os_lock();
    bytes_free(s->part.bytes,s->part.n);
    s->part.n=0;
    vt_os_unlock();
}
// dfrm, without the lock: the unit is taken apart first. A frame that is no good is taken all the same, and handed over as dropped.
bool take_frame(Session *s,const Header &h,Bytes m,bool live)
{
    int64_t id=0;
    int32_t flags=0;
    Param p;
    Bytes sbuf,data;
    const bool first=paramS64(m,cc(",frm"),id),more=h.flags&More;
    paramS32(m,cc(",dfl"),flags);
    if (first) part_free(s);                                    // what was begun before never came to its end
    if (!first && !s->part.bytes) return false;
    if (!param(m,cc(",sbf"),p)) p={};
    if (more || !first) {
        if (first) {s->part.id=id;s->part.flags=flags;}
        const bool good=part_add(s,p.value);
        if (good && more) return true;
        id=s->part.id;flags=s->part.flags;
        p.value={s->part.bytes,s->part.n};
        if (!good) {part_free(s);return false;}
    }
    auto f=static_cast<Frame *>(vt_os_alloc(sizeof(Frame)));
    if (!f) {part_free(s);return false;}
    f->id=id;f->request=h.request;f->async=flags&1;
    bool good=false;
    if (live && vtwire::find(p.value,cc("sbuf"),sbuf) && vtwire::find(sbuf,cc("sdat"),data) && data.n && data.n<=MostUnit) {
        const vtstream::Format &format=*s->format;
        const uint32_t room=vtstream::annexb_room(format,data.n)+format.sets_bytes;
        vtstream::Unit u;
        if ((f->bytes=static_cast<uint8_t *>(vt_os_bytes(room)))) {
            // The parameter sets go in front of each frame that decoding can start with.
            f->room=room;
            if ((good=vtstream::unit(format,data,f->bytes+format.sets_bytes,room-format.sets_bytes,u))) {
                if (u.sync) {memcpy(f->bytes,format.sets,format.sets_bytes);f->n=format.sets_bytes+u.bytes;}
                else {memmove(f->bytes,f->bytes+format.sets_bytes,u.bytes);f->n=u.bytes;}
                f->sync=u.sync;f->hidden=u.hidden;
            }
        }
    }
    part_free(s);
    vt_os_lock();
    if (f->bytes) bytes_now+=f->room;
    if (!enabled || s->frames>=MostFrames) {frame_free(f);vt_os_unlock();return false;}
    if (!live || !s->started || s->stop) f->error=s->over ? Malfunction : BadSession;
    if (f->error || !good || bytes_now>MostBytes) {f->state=Drop;bytes_free(f->bytes,f->room);}
    Frame **at=&s->first;
    while (*at) at=&(*at)->next;
    *at=f;
    s->frames++;
    s->moved=iris_hw_ns();
    count.frames++;
    f->owed=!f->async || s->frames>Ahead || f->error;
    if (!f->owed) answer(s,f);
    vt_os_wake();
    vt_os_unlock();
    return true;
}
// The program's answers to Dbuf and Demt.
bool surface_for(Session *s,uint32_t id,struct vt_surface *out)         // under the lock, which is given up for a new one
{
    for (unsigned i=0;i<s->knowns;i++) if (s->known[i].id==id) {
        const auto hit=s->known[i];
        memmove(&s->known[i],&s->known[i+1],(s->knowns-1-i)*sizeof hit);
        s->known[s->knowns-1]=hit;
        *out=hit.s;
        return true;
    }
    uint32_t old=0;
    if (s->knowns==MostKnown) {                                         // the one that was not used for longest makes room
        for (unsigned i=0;i<s->knowns && !old;i++) {
            bool used=false;
            for (const Frame *f=s->first;f;f=f->next) used|=f->state==Ready && f->surface.id==s->known[i].id;
            if (used) continue;
            old=s->known[i].id;
            memmove(&s->known[i],&s->known[i+1],(--s->knowns-i)*sizeof s->known[0]);
        }
        if (!old) return false;
    }
    vt_os_unlock();
    if (!s->surfaces) s->surfaces=vt_os_surfaces(s->client->port);
    if (old) vt_os_surface_done(s->surfaces,old);
    const bool good=s->surfaces && vt_os_surface(s->surfaces,id,out);
    vt_os_lock();
    if (good) {s->known[s->knowns].id=id;s->known[s->knowns++].s=*out;}
    return good;
}
void answered(struct vt_client *c,const Header &h,Bytes m,const uint32_t *surfaces,unsigned n)
{
    Session *s=find(c,h.uuid);
    if (!s) return;
    int32_t error=0;
    paramS32(m,cc(",err"),error);
    auto asked=[&](State state) {Frame *f=s->first;while (f && (f->state!=state || f->asked!=h.request)) f=f->next;return f;};
    if (h.type==cc("Demt")) {
        if (Frame *f=asked(Shown)) frame_done(s,f);
    } else if (h.type==cc("Dbuf")) {
        Param p;
        struct vt_surface found={};
        const bool pixels=!error && param(m,cc(",uui"),p) && p.value.n>=16;
        const bool good=pixels && n && asked(Asking) && surface_for(s,surfaces[0],&found);
        Frame *f=asked(Asking);                                         // looked for again: the lock was away
        if (f && good) {memcpy(f->pixels,p.value.p,16);f->surface=found;f->state=Ready;}
        else {
            if (pixels) give_back(s,p.value.p);
            if (f) f->state=Drop;
        }
    }
    vt_os_wake();
}
}  // namespace

extern "C" {
// The two planes of a picture into a surface that is mapped at `to`. Its layout comes from the kernel's IOSurface, but it is
// checked as if it did not.
bool vt_copy(uint8_t *to,const struct vt_surface *s,const struct iris_picture *p)
{
    const bool wide=s->format==cc("x420") || s->format==cc("xf20"),narrow=s->format==cc("420v") || s->format==cc("420f");
    if (p->ten_bit ? !wide : !narrow) return false;
    const uint32_t deep=p->ten_bit ? 2 : 1;
    for (unsigned i=0;i<2;i++) {
        const auto &q=s->plane[i];
        const uint64_t across=(q.width<p->width>>i ? q.width : p->width>>i)<<i,bytes=across*deep,rows=q.height<p->height>>i ? q.height : p->height>>i;
        if (!bytes || !rows || q.stride<bytes || q.stride>1u<<20 || q.offset>s->size || q.stride*(rows-1)+bytes>s->size-q.offset) return false;
    }
    for (unsigned i=0;i<2;i++) {
        const auto &q=s->plane[i];
        const uint64_t across=(q.width<p->width>>i ? q.width : p->width>>i)<<i,bytes=across*deep,rows=q.height<p->height>>i ? q.height : p->height>>i;
        const uint8_t *from=i ? p->chroma : p->luma;
        uint8_t *at=to+q.offset;
        if (q.stride==p->stride) memcpy(at,from,size_t(q.stride*(rows-1)+bytes));
        else for (uint64_t y=0;y<rows;y++) memcpy(at+y*q.stride,from+y*p->stride,size_t(bytes));
    }
    return true;
}
struct vt_client *vt_client_open(void *port)
{
    auto c=static_cast<struct vt_client *>(vt_os_alloc(sizeof(struct vt_client)));
    if (!c) return nullptr;
    c->port=port;
    vt_os_lock();
    unsigned n=0;
    for (const struct vt_client *o=clients;o;o=o->next) n++;
    const bool good=n<MostClients && enabled;
    if (good) {c->next=clients;clients=c;count.clients++;}
    vt_os_unlock();
    if (!good) {vt_os_free(c,sizeof *c);return nullptr;}
    return c;
}
void vt_client_close(struct vt_client *c)
{
    vt_os_lock();
    c->closed=c->leaving=true;
    while (c->busy) vt_os_wait();
    c->leaving=false;
    vt_os_wake();
    vt_os_unlock();                     // the thread frees it
}
bool vt_message(struct vt_client *c,const uint8_t *bytes,uint32_t n,const uint32_t *surfaces,unsigned surface_count)
{
    const Bytes m={bytes,n};
    Header h;
    if (!header(m,h)) return false;
    vt_os_lock();
    if (h.flags&GuestReply) {answered(c,h,m,surfaces,surface_count);vt_os_unlock();return true;}
    Session *s=find(c,h.uuid);
    switch (h.type) {
    case cc("decs"): decoders(c,h,enabled);break;
    case cc("encs"): decoders(c,h,false);break;
    case cc("dcap"): capabilities(c,h,m);break;
    case cc("+dec"): create(c,h);break;
    case cc("dset"): case cc("dmul"): status(c,h.type,h.uuid,h.request,Ok);break;
    case cc("dsup"): case cc("dcop"): property(c,h,m);break;
    case cc("dsta"):
        if (!s || s->start || !enabled) {status(c,h.type,h.uuid,h.request,s ? NoDecoder : BadSession);break;}
        vt_os_unlock();
        begin(c,s,h,m);
        return true;
    case cc("dfrm"): {
        const bool live=s && s->started && !s->stop;
        vt_os_unlock();
        const bool taken=s && take_frame(s,h,m,live);
        if (!taken) __atomic_fetch_add(&count.returned,1,__ATOMIC_RELAXED);
        return taken;
    }
    case cc("dfin"):
        if (!s || s->finish) {status(c,h.type,h.uuid,h.request,Ok);break;}
        s->finish=true;
        s->finish_request=h.request;
        settle(s);
        vt_os_wake();
        break;
    case cc("dinv"):
        if (!s || s->stop) {status(c,h.type,h.uuid,h.request,Ok);break;}
        s->stop=s->answer_stop=true;
        s->stop_request=h.request;
        vt_os_wake();
        break;
    case cc("-dec"):
        if (s) {s->gone=true;vt_os_wake();}
        break;
    default:
        count.unknown++;
        if (h.flags&Request) status(c,h.type,h.uuid,h.request,NoProperty);
        break;
    }
    vt_os_unlock();
    return true;
}

uint32_t vt_round(void)
{
    // The decoder's lock before ours, always.
    if (unit.up) vt_os_decoder(false);                          // `unit` changes on this thread only
    vt_os_lock();
    if (unit.up) {
        uint64_t keep=0;                                        // for sessions that wait for a frame to begin with
        for (const struct vt_client *c=clients;c;c=c->next) for (const Session *s=c->sessions;s;s=s->next) if (s->started && !s->open) keep+=s->needs;
        vt_os_unlock();
        iris_serve_keep(keep);
        const bool good=iris_serve_round(unit.c);
        vt_os_lock();
        if (!good) decoder_off(true);
    }
    bool moved=false,open=false,inside=false,frames=false;
    // Those that end first: they make room for those that begin.
    for (int ends=1;ends>=0;ends--) for (struct vt_client *c=clients;c;c=c->next) for (Session *s=c->sessions;s;s=s->next)
        if ((s->stop || s->gone || c->closed)==ends) moved|=step(s);
    sweep();
    for (const struct vt_client *c=clients;c;c=c->next) for (const Session *s=c->sessions;s;s=s->next) {
        open|=s->open;
        moved|=(s->start || s->stop) && !s->first;
        for (const Frame *f=s->first;f;f=f->next) {frames=true;inside|=f->state==Inside || f->state==Waiting;moved|=f->state==Ready || (f->state==Drop && !f->late);}
    }
    const uint64_t now=iris_hw_ns();
    if (open) unit.idle=now;
    if (unit.up && !open && (!enabled || now-unit.idle>Linger)) decoder_off(false);
    unit.memory=unit.up ? iris_serve_memory() : 0;
    const uint32_t wait=moved ? 0 : inside ? 1 : unit.up || frames ? 20 : VtForever;
    vt_os_unlock();
    if (unit.up) vt_os_decoder_done(false);
    return wait;
}
int vt_switch(bool on)
{
    vt_os_lock();
    if (on && !enabled) {unit.failures=0;enabled=true;}
    if (!on) {
        enabled=false;
        vt_os_wake();
        const uint64_t from=iris_hw_ns();
        for (;;) {
            bool some=unit.up;
            for (const struct vt_client *c=clients;c;c=c->next) for (const Session *s=c->sessions;s;s=s->next) some|=s->open || s->first || s->start;
            if (!some || iris_hw_ns()-from>10000*ms) {vt_os_unlock();return some ? EBUSY : 0;}
            vt_os_wait();
        }
    }
    vt_os_unlock();
    return 0;
}
bool vt_is_on(void) {return __atomic_load_n(&enabled,__ATOMIC_RELAXED);}
static void add(char *text,size_t room,size_t &at,const char *format,...) __attribute__((format(printf,4,5)));
static void add(char *text,size_t room,size_t &at,const char *format,...)
{
    va_list a;
    if (at>=room) return;
    va_start(a,format);
    const int n=vsnprintf(text+at,room-at,format,a);
    va_end(a);
    at=n<0 || size_t(n)>=room-at ? room-1 : at+size_t(n);
}
size_t vt_status(char *text,size_t room)
{
    size_t at=0;
    vt_os_lock();
    unsigned programs=0,sessions=0,open=0,frames=0;
    uint64_t needs=0;
    for (const struct vt_client *c=clients;c;c=c->next) {
        programs++;
        for (const Session *s=c->sessions;s;s=s->next) {sessions++;open+=s->open;frames+=s->frames;needs+=s->started ? s->needs : 0;}
    }
    add(text,room,at,"%s, decoder %s; now %u programs, %u sessions, %u streams, %u frames, %u KiB waiting\n",enabled ? "on" : "off",
        unit.up ? "powered" : unit.failures>=MostFailures ? "given up" : "off",programs,sessions,open,frames,bytes_now/1024);
    add(text,room,at,"decoder memory %u MiB, sessions may take %u of %u MiB\n",unsigned(unit.memory>>20),unsigned(needs>>20),unsigned(IRIS_STREAM_MEMORY>>20));
    add(text,room,at,"so far %u programs, %u sessions, %u refused, %u given up; frames %u in, %u shown, %u dropped (%u with an error), %u not taken; unknown messages %u\n",
        count.clients,count.sessions,count.refused,count.over,count.frames,count.shown,count.dropped,count.failed,__atomic_load_n(&count.returned,__ATOMIC_RELAXED),count.unknown);
    add(text,room,at,"power-ups %u, the last took %u us; copies %u us on average, at most %u us; failures %u%s%s\n",count.boots,count.boot_us,
        count.copied ? unsigned(count.copy_ns/count.copied/1000) : 0,count.most_us,count.lost,unit.last[0] ? ", the last: " : "",unit.last);
    vt_os_unlock();
    return at;
}
}  // extern "C"
