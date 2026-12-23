// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongIrisCore.c. Streams for programs, up to four at a time, on a firmware that stays up between them. PongVtHost.c is
// the user, PongIrisCheck.h the test without it. Everything runs on one thread. What goes wrong in a stream ends that stream; what
// goes wrong in the block, its firmware or its route sets c->bad and ends all of them.
// Two differences from operation 9: pictures leave in the order in which they were fed (a program may wait for each one before it
// sends the next), and a stream's memory comes and goes while the firmware runs (buffer_sweep).
static struct stream {
    struct iris_state *c;
    struct iris_kind kind;
    struct qcom_iris_session session;
    struct qcom_iris_session_ops ops;
    struct buffer *in[INPUTS], *out[OUTPUTS];
    uint32_t in_bytes, in_free;                 // bits of access unit buffers that are ours
    uint32_t out_ours, lent;                    // bits of picture buffers that are not at the firmware, and that the user holds
    struct qcom_iris_frame came[OUTPUTS];       // handed back and not looked at yet, in order
    unsigned head, waiting;
    struct qcom_iris_stream_info info, next;    // what the picture buffers are made for, and what the stream wants now
    struct iris_kind kind_next;
    uint32_t pictures;                          // that the firmware works with; 0: it has not said yet
    uint64_t needs, needs_next;                 // of IRIS_STREAM_MEMORY: now, and when the old size is gone
    bool used, begun, change, last, finishing, failed, starved;
    uint32_t error;
} streams[IRIS_STREAMS];
static uint64_t kept;                           // iris_serve_keep
static struct {struct iris_kind kind; uint32_t pictures;} odd;  // the last one that wanted more pictures than there was memory for

static void stream_end(struct stream *s,uint32_t error)
{
    if (!s->failed) s->error=s->starved ? IRIS_STREAM_FULL : error;
    s->failed=true;
}
static int stream_allocate(void *p,uint32_t bytes,uint64_t *address,void **handle)
{
    const char *why;
    struct stream *s=p;
    struct buffer *b=s->failed ? NULL : buffer_try(s->c,bytes,IRIS_LEAF,IrisMemoryBlock,&why);
    if (!b) {s->starved=true;return -ENOMEM;}
    *address=b->iova;
    *handle=b;
    return 0;
}
static void stream_release(void *p,void *handle) {(void)p;buffer_drop(handle);}
static bool stream_wait(void *p,struct qcom_iris_session *s,unsigned ms) {return until(((struct stream *)p)->c,&s->responded,ms);}
static void stream_input_done(void *p,struct qcom_iris_session *q,const struct qcom_iris_frame *f)
{
    struct stream *s=p;
    (void)q;
    if (f->index<INPUTS) s->in_free|=1u<<f->index;
}
static void stream_output_done(void *p,struct qcom_iris_session *q,const struct qcom_iris_frame *f)
{
    struct stream *s=p;
    (void)q;
    if (f->index>=OUTPUTS || !s->out[f->index] || (s->out_ours&1u<<f->index) || s->waiting==OUTPUTS || f->device_addr!=s->out[f->index]->iova ||
        f->data_size>s->info.output_size) {
        stream_end(s,IRIS_STREAM_OURS);      // a buffer that it does not have
        return;
    }
    s->out_ours|=1u<<f->index;
    s->came[(s->head+s->waiting++)%OUTPUTS]=*f;
}
static void stream_failed(void *p,struct qcom_iris_session *q,uint32_t error) {(void)q;stream_end(p,error);}

static bool stream_ok(unsigned id) {return id<IRIS_STREAMS && streams[id].used && !streams[id].failed;}
static struct qcom_iris_buffer_query stream_query(const struct iris_kind *k,uint32_t pictures)
{
    const uint32_t a=k->codec==QcomIrisCodecH264 ? 16 : 32,w=(k->width+a-1)/a*a,h=(k->height+a-1)/a*a;
    struct qcom_iris_buffer_query q={.codec=(enum qcom_iris_codec)k->codec,.src_width=w,.src_height=h,.dst_width=(w+127)&~127u,.dst_height=(h+31)&~31u,
        .crop_width=k->width,.crop_height=k->height,.fw_min_count=pictures,.num_vpp_pipe=4,.ten_bit=k->ten_bit,.max_mbpf=138240,.stage=2};
    q.output_min_count=qcom_iris_buffer_count(&q,QcomIrisBufOutput);
    return q;
}
bool iris_kind_ok(const struct iris_kind *k)
{
    return k->codec<QcomIrisCodecs && k->width>=128 && k->height>=128 && k->width<=4096 && k->height<=4096 && !((k->width|k->height)&1) &&
        (uint64_t)k->width*k->height<=4096ull*2304 && !(k->ten_bit && k->codec==QcomIrisCodecH264);
}
// Bytes of a stream whose firmware works with so many pictures: everything, or only the first four, the firmware's work memory. That
// is made anew at the first picture and at each change of size, while the firmware still has the old one: it lets go of it later.
static uint64_t kind_bytes(const struct iris_kind *k,uint32_t pictures,bool work)
{
    static const uint8_t type[]={QcomIrisBufBin,QcomIrisBufComv,QcomIrisBufNonComv,QcomIrisBufLine,QcomIrisBufOutput,QcomIrisBufDpb,QcomIrisBufPersist};
    const struct qcom_iris_buffer_query q=stream_query(k,pictures);
    uint64_t all=work ? 0 : (uint64_t)qcom_iris_buffer_size(&q,QcomIrisBufInput)*INPUTS;
    for (unsigned i=0;i<(work ? 4 : COUNT(type));i++) all+=(uint64_t)((qcom_iris_buffer_size(&q,(enum qcom_iris_buffer)type[i])+IRIS_CPU_PAGE-1)&~(IRIS_CPU_PAGE-1))*
        qcom_iris_buffer_count(&q,(enum qcom_iris_buffer)type[i]);
    return all;
}
uint64_t iris_kind_memory(const struct iris_kind *k)
{
    // The firmware takes the references that the stream may have and two pictures (6 and 7 seen), and at 4K there are six at most.
    uint32_t pictures=k->codec==QcomIrisCodecVp9 ? 10 : 8;
    if (odd.pictures && k->codec==odd.kind.codec && k->width==odd.kind.width && k->height==odd.kind.height && k->ten_bit==odd.kind.ten_bit) pictures=odd.pictures;
    return kind_bytes(k,pictures,false)+kind_bytes(k,0,true);
}
uint64_t iris_serve_memory(void) {return memory.now;}
uint64_t iris_stream_memory(unsigned id) {return id<IRIS_STREAMS ? streams[id].needs : 0;}
void iris_serve_keep(uint64_t bytes) {kept=bytes;}
static uint64_t promised(void)          // to all open streams: a new one must not take it from them
{
    uint64_t all=0;
    for (unsigned n=0;n<IRIS_STREAMS;n++) if (streams[n].used) all+=streams[n].needs;
    return all;
}
// The stream's real size and number of pictures, before anything is made for them. What does not fit ends here.
static void stream_settings(void *p,struct qcom_iris_session *q,const struct qcom_iris_stream_info *i)
{
    struct stream *s=p;
    const uint32_t depth=i->bit_depth&0xffff,deep=depth==10 ? 2 : 1,pictures=q->fw_min_count;
    const struct iris_kind k={s->kind.codec,i->crop_width,i->crop_height,deep==2};
    if (!i->supported || (depth!=8 && depth!=10) || !iris_kind_ok(&k) || i->crop_left+i->crop_width>i->output_width || i->crop_top+i->crop_height>i->output_height ||
        (uint64_t)i->output_width*deep*i->output_height*3/2>i->output_size || !i->output_min_count || i->output_min_count>OUTPUTS || !pictures || pictures>OUTPUTS) {
        stream_end(s,IRIS_STREAM_OURS);
        return;
    }
    const uint64_t old=kind_bytes(&s->kind,s->pictures,true),first=kind_bytes(&k,0,true),now=kind_bytes(&k,pictures,false)+(old>first ? old : first),
        usual=iris_kind_memory(&k),before=s->needs;
    s->needs=s->needs_next=now>usual ? now : usual;             // not less than it takes to open it once more
    if (s->begun) {                     // until the last picture of the old size is out, that one's buffers are there as well
        const uint64_t both=kind_bytes(&s->kind,s->pictures,false)+kind_bytes(&k,pictures,true);
        if (both>s->needs) s->needs=both;
    }
    if (s->needs>before && promised()+kept>IRIS_STREAM_MEMORY) {
        odd.kind=k;
        odd.pictures=pictures;
        s->needs=before;
        stream_end(s,IRIS_STREAM_FULL);
        return;
    }
    s->next=*i;
    s->kind_next=k;
    s->change=true;
}

// ---- Open, close ----
bool iris_stream_close(struct iris_state *c,unsigned id)
{
    if (id>=IRIS_STREAMS || !streams[id].used) return !c->bad;
    struct stream *s=&streams[id];
    struct qcom_iris_session *q=&s->session;
    phase(c,"stream-close",false);
    // In order, as long as the firmware listens. A session that failed only gets the last message.
    if (!c->bad && engine.state==QcomIrisCoreInit) {
        if (q->state==QcomIrisStreaming || q->state==QcomIrisOutputStreaming) qcom_iris_session_stop(q,false);
        if (!c->bad && q->state==QcomIrisInputStreaming) qcom_iris_session_stop(q,true);
        // Without this answer the firmware may still write to the stream's memory: then it has to be stopped first.
        if (!c->bad && qcom_iris_session_close(q)) stop(c,"the firmware did not let go of a stream",IrisWindows,0,q->last_error,engine.last_error);
    }
    qcom_iris_core_remove_session(&engine,q);
    for (unsigned n=0;n<INPUTS;n++) if (s->in[n]) buffer_drop(s->in[n]);
    for (unsigned n=0;n<OUTPUTS;n++) if (s->out[n]) buffer_drop(s->out[n]);
    memset(s,0,sizeof *s);
    buffer_sweep(c);
    return !c->bad;
}
int iris_stream_open(struct iris_state *c,const struct iris_kind *k,unsigned *id)
{
    static const struct qcom_iris_session_ops shape={.send=op_send,.allocate=stream_allocate,.release=stream_release,.wait=stream_wait,.signal=op_signal,
        .input_done=stream_input_done,.output_done=stream_output_done,.settings_change=stream_settings,.failed=stream_failed};
    unsigned n=0;
    const char *why=NULL;
    if (c->bad || engine.state!=QcomIrisCoreInit) return EIO;
    if (!iris_kind_ok(k)) return EINVAL;
    while (n<IRIS_STREAMS && streams[n].used) n++;
    if (n==IRIS_STREAMS) return EBUSY;
    const uint64_t needs=iris_kind_memory(k);
    if (promised()+needs>IRIS_STREAM_MEMORY) return ENOMEM;     // what is kept may be for this one: the user knows
    if (!phase(c,"stream-open",false)) return EIO;
    struct stream *s=&streams[n];
    struct qcom_iris_session *q=&s->session;
    memset(s,0,sizeof *s);
    s->c=c;
    s->kind=*k;
    s->needs=needs;
    s->ops=shape;
    s->ops.context=s;
    qcom_iris_session_init(q,&s->ops,&engine.header_id,&engine.packet_id,qcom_iris_core_session_id(&engine),(enum qcom_iris_codec)k->codec,4);
    if (qcom_iris_core_add_session(&engine,q)) return EBUSY;
    s->used=true;
    bool ok=!qcom_iris_session_open(q) && !qcom_iris_decoder_set_format(q,k->width,k->height) && !qcom_iris_session_set_cap(q,QcomIrisCapOutputOrder,1);
    if (ok) {
        const struct qcom_iris_buffer_query size=stream_query(k,0);
        s->in_bytes=qcom_iris_buffer_size(&size,QcomIrisBufInput);
        for (unsigned i=0;i<INPUTS && ok;i++) ok=(s->in[i]=buffer_try(c,s->in_bytes,IRIS_LEAF,IrisMemoryCached,&why))!=NULL;
    }
    if (ok) ok=!qcom_iris_decoder_start_input(q) && !s->failed;
    if (!ok) {
        const bool starved=why || s->starved;
        iris_stream_close(c,n);
        return starved && !c->bad ? ENOMEM : EIO;
    }
    s->in_free=(1u<<INPUTS)-1;
    *id=n;
    return 0;
}
bool iris_stream_failed(unsigned id,uint32_t *error)
{
    if (id<IRIS_STREAMS && streams[id].used && !streams[id].failed) return false;
    if (error) *error=id<IRIS_STREAMS ? streams[id].error : IRIS_STREAM_OURS;
    return true;
}

// ---- Access units in ----
uint8_t *iris_stream_room(unsigned id,uint32_t *bytes)
{
    if (!stream_ok(id) || streams[id].finishing || !streams[id].in_free) return NULL;
    *bytes=streams[id].in_bytes;
    return streams[id].in[__builtin_ctz(streams[id].in_free)]->cpu;
}
bool iris_stream_feed(struct iris_state *c,unsigned id,uint32_t bytes,uint64_t tag)
{
    (void)c;
    if (!stream_ok(id) || !streams[id].in_free || !bytes || bytes>streams[id].in_bytes) return false;
    struct stream *s=&streams[id];
    const unsigned n=(unsigned)__builtin_ctz(s->in_free);
    iris_hw_flush(s->in[n]->cpu,bytes);
    if (qcom_iris_session_queue_input(&s->session,n,s->in[n]->iova,s->in_bytes,0,bytes,tag,0)) {stream_end(s,IRIS_STREAM_OURS);return false;}
    s->in_free&=~(1u<<n);
    return true;
}

// ---- Pictures out ----
static bool stream_queue(struct stream *s,unsigned index)
{
    if (qcom_iris_session_queue_output(&s->session,index,s->out[index]->iova,s->info.output_size)) {stream_end(s,IRIS_STREAM_OURS);return false;}
    s->out_ours&=~(1u<<index);
    return true;
}
bool iris_stream_picture(struct iris_state *c,unsigned id,struct iris_picture *p)
{
    (void)c;
    if (!stream_ok(id)) return false;
    struct stream *s=&streams[id];
    while (s->waiting) {
        const struct qcom_iris_frame f=s->came[s->head];
        s->head=(s->head+1)%OUTPUTS;
        s->waiting--;
        s->last|=f.last;
        if (f.data_size && !f.noshow) {
            const struct qcom_iris_stream_info *i=&s->info;
            const uint32_t deep=(i->bit_depth&0xffff)==10 ? 2 : 1,stride=i->output_width*deep;
            const uint8_t *base=s->out[f.index]->cpu;
            s->lent|=1u<<f.index;
            iris_hw_flush(base,i->output_size);                 // the block does not look into the cache
            *p=(struct iris_picture){.index=f.index,.tag=f.timestamp,.stride=stride,.width=i->crop_width,.height=i->crop_height,.ten_bit=deep==2,.broken=f.error,
                .luma=base+(size_t)i->crop_top*stride+i->crop_left*deep,
                .chroma=base+(size_t)stride*(i->output_height+i->crop_top/2)+i->crop_left*deep};
            return true;
        }
        // Without a picture: hidden pictures of VP9. The end of a drain or of the old size stays here until the buffers go in again.
        if (!f.last && !stream_queue(s,f.index)) return false;
    }
    return false;
}
unsigned iris_stream_pending(unsigned id) {return stream_ok(id) ? streams[id].waiting : 0;}
bool iris_stream_give(struct iris_state *c,unsigned id,unsigned index)
{
    (void)c;
    if (!stream_ok(id) || index>=OUTPUTS || !(streams[id].lent&1u<<index)) return false;
    struct stream *s=&streams[id];
    s->lent&=~(1u<<index);
    if (s->change && s->last) return true;              // of the old size: it goes, stream_buffers
    return stream_queue(s,index);
}
// The first picture's size is known, or it has changed and all pictures of the old size are through: buffers for it.
static void stream_buffers(struct iris_state *c,struct stream *s)
{
    const struct qcom_iris_stream_info i=s->next;
    const char *why;
    s->change=false;
    if (!phase(c,"stream-pictures",false)) return;
    if (s->begun) {
        if (qcom_iris_session_stop(&s->session,false)) {stream_end(s,IRIS_STREAM_OURS);return;}
        for (unsigned n=0;n<OUTPUTS;n++) if (s->out[n]) {buffer_drop(s->out[n]);s->out[n]=NULL;}
        buffer_sweep(c);
    }
    s->info=i;
    s->kind=s->kind_next;
    s->pictures=s->session.fw_min_count;
    s->needs=s->needs_next;
    s->last=false;
    s->head=s->waiting=0;
    s->out_ours=(uint32_t)((1ull<<i.output_min_count)-1);
    for (unsigned n=0;n<i.output_min_count;n++) if (!(s->out[n]=buffer_try(c,i.output_size,IRIS_LEAF,IrisMemoryCached,&why))) {stream_end(s,IRIS_STREAM_FULL);return;}
    if (qcom_iris_decoder_start_output(&s->session,0,0)) {stream_end(s,IRIS_STREAM_OURS);return;}
    s->begun=true;
    for (unsigned n=0;n<i.output_min_count;n++) if (!stream_queue(s,n)) return;
}

// ---- The end of what was fed. In the order of decoding nothing is held back, so programs' streams do without it (PongVtHost.cpp) ----
// After a drain Linux tells both sides to RESUME. This firmware then begins without the references that it had, but keeps the buffers
// that they are in (DPB): with six of them and three references the next round stands still at its fourth picture (op 10 on the phone,
// 2026-12-22). They all come back when both sides are stopped, first the units' one; so that is done, and new ones go in. It is
// what a flush does on Linux, where this phone lost them in the same way (notes/pmos-setup.md, FFmpeg patch 5).
static bool stream_again(struct stream *s)
{
    struct qcom_iris_session *q=&s->session;
    if (!phase(s->c,"stream-again",false) || qcom_iris_session_stop(q,true) || qcom_iris_session_stop(q,false)) return false;
    s->c->check.again++;
    for (unsigned k=0;k<QcomIrisInternalMax;k++) s->c->check.kept+=q->internal[k].type==QcomIrisBufDpb && q->internal[k].queued;
    s->last=false;
    s->head=s->waiting=0;
    s->in_free=(1u<<INPUTS)-1;
    s->out_ours=(uint32_t)((1ull<<s->info.output_min_count)-1);
    if (qcom_iris_decoder_start_input(q) || qcom_iris_decoder_start_output(q,0,0)) return false;
    for (unsigned n=0;n<s->info.output_min_count;n++) if (!stream_queue(s,n)) return false;
    return true;
}
bool iris_stream_finish(struct iris_state *c,unsigned id)
{
    (void)c;
    if (!stream_ok(id)) return false;
    struct stream *s=&streams[id];
    if (s->finishing || !s->begun) return true;         // without a first picture there is nothing inside
    if (s->change || s->session.quiet_psc || (s->session.sub_state&(QcomIrisSubDrc|QcomIrisSubDrcLast)) || qcom_iris_decoder_drain(&s->session)) return false;
    s->finishing=true;
    return true;
}
bool iris_stream_finished(struct iris_state *c,unsigned id)
{
    (void)c;
    if (!stream_ok(id)) return true;
    struct stream *s=&streams[id];
    if (!s->finishing) return true;
    if (s->change) {stream_end(s,IRIS_STREAM_OURS);return true;}     // the size changes in the middle of it: begin again instead
    // Both answers: the last buffer, and the one to the command itself, which says that the stream side waits as well.
    if (!s->last || s->waiting || s->lent || (s->session.sub_state&(QcomIrisSubDrainLast|QcomIrisSubInputPause))!=(QcomIrisSubDrainLast|QcomIrisSubInputPause)) return false;
    s->finishing=false;
    if (!stream_again(s)) stream_end(s,IRIS_STREAM_OURS);
    return true;
}

// ---- The firmware's side ----
bool iris_serve_round(struct iris_state *c)
{
    if (!c->bad) qcom_iris_core_thread(&engine);
    if (!wanted(c) || !route_healthy(c)) return false;
    if (engine.state!=QcomIrisCoreInit) return stop(c,"the firmware crashed",IrisWindows,0,engine.last_error,0);
    for (unsigned n=0;n<IRIS_STREAMS && !c->bad;n++) {
        struct stream *s=&streams[n];
        if (s->used && !s->failed && s->change && !s->finishing && (!s->begun || (s->last && !s->waiting && !s->lent))) stream_buffers(c,s);
    }
    buffer_sweep(c);
    return !c->bad;
}
static void streams_close(struct iris_state *c)
{
    for (unsigned n=0;n<IRIS_STREAMS;n++) iris_stream_close(c,n);
}
