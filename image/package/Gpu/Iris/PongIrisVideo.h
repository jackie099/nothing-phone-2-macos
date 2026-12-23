// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongIrisCore.c. The firmware (loaded and started by the secure world), what UniXNU's message layer needs from its
// platform, and one decode of a clip whose pictures are known. Answers are polled for: the block's interrupt (SPI 174) stays off
// at the GIC, so nothing runs behind this thread's back.
#include "../../Adsp/QcomMdt.h"
#include "QcomIrisBuffers.h"
#include "QcomIrisCore.h"
#include "QcomIrisSession.h"

// ---- The block's registers, for IrisVpu.c ----
static uint32_t vpu_read(void *context,uint32_t offset)
{
    struct iris_state *c=context;
    const uint32_t v=rd(c,IrisVpu,offset);
    if (c->lowering) switch (offset) {case 0xe0004: c->lpi[0]=v;break;case 0xb0060: c->lpi[1]=v;break;case 0xb0058: c->lpi[2]=v;break;}
    return v;
}
static void vpu_write(void *context,uint32_t offset,uint32_t value) {wr(context,IrisVpu,offset,value);}
static void vpu_wait(void *context,unsigned us) {(void)context;iris_hw_us(us);}
static struct qcom_iris_vpu_io vpu_io(struct iris_state *c) {return (struct qcom_iris_vpu_io){.context=c,.read=vpu_read,.write=vpu_write,.delay_us=vpu_wait};}

static const uint32_t look_at[IRIS_LOOK]={0xa004c,0xa0048,0xb000c,0xb0010,0xb0058,0xb0060,0xe0004};
static bool look(struct iris_state *c)
{
    if (!phase(c,"look",true)) return false;
    for (unsigned i=0;i<IRIS_LOOK;i++) c->look[i]=rd(c,IrisVpu,look_at[i]);
    c->looked=!c->bad;
    return !c->bad;
}
static bool preset(struct iris_state *c)
{
    if (!phase(c,"preset",false)) return false;
    const struct qcom_iris_vpu_io io=vpu_io(c);
    qcom_iris_vpu_preset(&io);
    return !c->bad;
}
static void bridges_off(struct iris_state *c)
{
    phase(c,"bridges-off",false);
    c->lpi[0]=c->lpi[1]=c->lpi[2]=~0u;
    const struct qcom_iris_vpu_io io=vpu_io(c);
    qcom_iris_vpu_power_off_controller(&io);
}

static struct {bool engine, answered, stop_tried; const char *failed_at;} video;       // of this operation. engine: is set up

// ---- Firmware: the layout is that of this phone's vpu20_4v.mbn, anything else is refused before the secure world sees it ----
static const uint8_t *firmware;
void iris_use_firmware(const uint8_t *data) {firmware=data;}
static bool have_firmware(void) {return firmware!=NULL;}
static QcomMdtImage plan;
static int firmware_read(void *context,uint64_t offset,void *to,size_t length)
{
    (void)context;
    if (!firmware || offset>IRIS_FIRMWARE_BYTES || length>IRIS_FIRMWARE_BYTES-offset) return 1;
    memcpy(to,firmware+offset,length);
    return 0;
}
enum {HashSegment=19, Segments=20, MetadataBytes=0x151c, FirmwareAddress=0x0f500000};
static bool firmware_layout(void)
{
    if (qcom_mdt_parse(&plan,IRIS_FIRMWARE_BYTES,firmware_read,NULL) || plan.count!=Segments || plan.hash!=HashSegment || !plan.relocatable ||
        plan.min_address!=FirmwareAddress || qcom_mdt_metadata_size(&plan)!=MetadataBytes || qcom_mdt_span(&plan)!=IRIS_CARVEOUT_BYTES) return false;
    uint64_t end=0;
    for (unsigned i=1;i<HashSegment;i++) {
        const QcomMdtSegment *s=&plan.segment[i];
        uint64_t at=0;
        if (!s->memory_size && !s->file_size) continue;         // five are only names
        if (!s->load || qcom_mdt_place(&plan,i,IRIS_CARVEOUT,IRIS_CARVEOUT_BYTES,&at) || at<end || s->file_size>s->memory_size ||
            s->memory_size>IRIS_CARVEOUT_BYTES-at || s->file_offset>IRIS_FIRMWARE_BYTES || s->file_size>IRIS_FIRMWARE_BYTES-s->file_offset) return false;
        end=at+s->memory_size;
    }
    return true;
}
static bool scm(struct iris_state *c,unsigned call,uint64_t metadata,const char *why)
{
    int64_t answer=0;
    if (c->bad) return false;
    const int failed=iris_hw_scm(call,metadata,&answer);
    if (!failed) return true;
    c->scm_fails++;
    c->scm_last=failed;
    return stop(c,why,IrisWindows,call,(uint32_t)answer,0);
}
static bool firmware_copy(struct iris_state *c)
{
    enum {Piece=65536};
    for (unsigned i=1;i<HashSegment;i++) {
        const QcomMdtSegment *s=&plan.segment[i];
        uint64_t at=0;
        if (!s->memory_size) continue;
        if (qcom_mdt_place(&plan,i,IRIS_CARVEOUT,IRIS_CARVEOUT_BYTES,&at)) return stop(c,"firmware layout",IrisWindows,0,i,0);
        for (uint64_t done=0;done<s->memory_size;) {
            const bool data=done<s->file_size;
            const uint64_t left=(data ? s->file_size : s->memory_size)-done;
            const uint32_t n=left<Piece ? (uint32_t)left : Piece;
            if (!wanted(c)) return false;
            if (!iris_hw_carveout_store((uint32_t)(at+done),data ? firmware+s->file_offset+done : NULL,n))
                return stop(c,"the firmware's memory refused a write",IrisWindows,0,(uint32_t)(at+done),0);
            done+=n;
        }
        iris_hw_ms(1);                  // let sound and the desktop in between
    }
    return true;
}
static bool firmware_on(struct iris_state *c)
{
    if (!phase(c,"firmware-check",false)) return false;
    if (!firmware || !firmware_layout()) return stop(c,"this is not the known firmware image",IrisWindows,0,0,0);
    struct buffer *b=buffer_new(c,IRIS_CPU_PAGE,IRIS_LEAF,IrisMemoryCached);       // headers and hashes, in one page
    if (!b) return false;
    if (qcom_mdt_metadata(&plan,firmware_read,NULL,b->cpu,IRIS_CPU_PAGE)) return stop(c,"firmware metadata",IrisWindows,0,0,0);
    iris_hw_flush(b->cpu,IRIS_CPU_PAGE);
    // Only noted: on this phone the answer is 0, and Linux, which loads this very image here, does not ask before a video firmware.
    // The next call decides. It only checks the headers.
    if (!phase(c,"pas-supported",true)) return false;
    int64_t known=0;
    iris_hw_scm(IrisScmSupported,0,&known);
    c->supported=(uint32_t)known;
    begin(c,IrisItemFirmware);
    if (!phase(c,"pas-init",true) || !scm(c,IrisScmInit,iris_hw_memory_page(b->handle,0),"the secure world refused the firmware's headers")) return false;
    if (!phase(c,"pas-memory",true) || !scm(c,IrisScmMemory,0,"the secure world refused the firmware's memory")) return false;
    if (!phase(c,"firmware-copy",true) || (!iris_hw_carveout_open() && !stop(c,"cannot map the firmware's memory",IrisWindows,0,0,0))) return false;
    const bool copied=firmware_copy(c);
    iris_hw_carveout_close();
    if (!copied || !phase(c,"pas-start",true)) return false;
    c->alive=true;                      // also after a refusal: only a successful stop proves that it does not run
    if (!scm(c,IrisScmStart,0,"the secure world refused the firmware")) return false;
    // Which addresses hold protected video, which the firmware's other data. We never use protected video, Linux sets this anyway.
    return phase(c,"pas-protect",true) && scm(c,IrisScmProtect,0,"the secure world refused the address layout");
}
// Once, and only with power: the secure world may look at the block for it. If it refuses, the power goes off all the same, as in
// Linux, but the item counts as lost: no other firmware is loaded in this boot, and the memory stays taken.
static void firmware_off(struct iris_state *c)
{
    if (!c->alive || !c->ctl_on || video.stop_tried) return;
    video.stop_tried=true;
    phase(c,"pas-stop",true);
    const bool ok=scm(c,IrisScmStop,0,"the secure world did not stop the firmware");
    c->alive=!ok;
    lower_step(c,IrisItemFirmware,ok);
}

// ---- What the message layer calls. It undoes a failed start itself, in Linux' order, so the off halves begin with a clean slate. ----
static struct qcom_iris_core engine;
static void down_begins(struct iris_state *c)      // the trouble that led here is in c->up already
{
    if (c->lowering) settle(c);
    else {video.failed_at=c->phase;c->bad=false;}
    c->lowering=true;
}
static int failed(const struct iris_state *c,bool ok) {return ok && !c->bad ? 0 : -EIO;}
static int op_controller_on(void *p) {struct iris_state *c=p;return failed(c,controller_on(c));}
static int op_core_on(void *p)
{
    struct iris_state *c=p;
    if (core_on(c)) return 0;
    down_begins(c);                     // the caller goes on with the bridges and the controller
    core_off(c);
    return -EIO;
}
static int op_hwmode(void *p) {struct iris_state *c=p;return failed(c,phase(c,"mvs0-to-firmware",false) && hwmode(c,true));}
static void op_core_off(void *p) {struct iris_state *c=p;down_begins(c);core_off(c);phase(c,"bridges-off",false);c->lpi[0]=c->lpi[1]=c->lpi[2]=~0u;}
static void op_controller_off(void *p) {struct iris_state *c=p;down_begins(c);controller_off(c);}
static void op_firmware_off(void *p) {struct iris_state *c=p;down_begins(c);firmware_off(c);}
static int op_firmware_on(void *p)
{
    struct iris_state *c=p;
    if (look(c) && firmware_on(c)) return 0;
    op_firmware_off(p);                 // the caller only takes the power
    return -EIO;
}
static int op_remote_state(void *p,bool resume) {(void)p;(void)resume;return -EIO;}     // no sleep in between yet
static void op_nothing(void *p) {(void)p;}
static void op_later(void *p,unsigned ms) {(void)p;(void)ms;}                           // no sleep, and no second try after a failure
static uint64_t op_now(void *p) {(void)p;return iris_hw_ns()/1000000;}
static void op_log(void *p,const char *text)
{
    struct iris_state *c=p;
    size_t n=strnlen(text,240);
    while (n && (text[n-1]=='\n' || text[n-1]==' ')) n--;
    if (!n) return;
    if (c->log_used+n+2>IRIS_LOG) {     // the last lines matter most: drop the older half
        const unsigned half=c->log_used/2;
        memmove(c->log,c->log+half,c->log_used-half);
        c->log_used-=half;
        c->log_lost+=half;
    }
    for (size_t i=0;i<n;i++) c->log[c->log_used++]=text[i]>=32 && text[i]<127 ? text[i] : ' ';
    c->log[c->log_used++]='\n';
    c->log[c->log_used]=0;
}
// Looks for messages until `done`, a problem, or the time is up. The interrupt's work, without the interrupt.
static bool until(struct iris_state *c,const bool *done,unsigned ms)
{
    const uint64_t end=iris_hw_ns()+ms*1000000ull;
    for (;;) {
        qcom_iris_core_thread(&engine);
        if (*done) return true;
        if (engine.state==QcomIrisCoreError || !wanted(c) || !route_healthy(c) || iris_hw_ns()>=end) return false;
        iris_hw_ms(1);
    }
}
static bool op_wait_init(void *p,unsigned ms)
{
    struct iris_state *c=p;
    phase(c,"firmware-answer",false);
    return until(c,&video.answered,ms);
}
static void op_answered(void *p) {(void)p;video.answered=true;}

static bool video_memory(struct iris_state *c)
{
    c->mapped=c->buffers=0;
    memset(&video,0,sizeof video);
    return phase(c,"memory",false) && memory_open(c);
}
// Power, firmware, and its first answer.
static bool talk(struct iris_state *c)
{
    static struct qcom_iris_core_ops ops;
    ops=(struct qcom_iris_core_ops){.context=c,.power_on_controller=op_controller_on,.power_on_hardware=op_core_on,.set_hwmode=op_hwmode,
        .power_off_hardware=op_core_off,.power_off_controller=op_controller_off,.load_firmware=op_firmware_on,.unload_firmware=op_firmware_off,
        .set_remote_state=op_remote_state,.enable_irq=op_nothing,.disable_irq=op_nothing,.wait_init=op_wait_init,.signal_init=op_answered,
        .schedule_recovery=op_later,.schedule_suspend=op_later,.now_ms=op_now,.log=op_log};
    const uint32_t bytes=qcom_iris_uc_region_size();
    struct buffer *b=buffer_new(c,bytes,1u<<20,IrisMemoryUncached);
    if (!b) return false;
    if (bytes<QCOM_IRIS_QUEUE_BYTES+QCOM_IRIS_SFR_SIZE) return stop(c,"queue memory",IrisWindows,0,bytes,0);
    const struct qcom_iris_vpu_io io=vpu_io(c);
    const struct qcom_iris_queues queues={.base=b->cpu,.device_addr=b->iova};
    volatile uint32_t *sfr=(volatile uint32_t *)((uint8_t *)b->cpu+QCOM_IRIS_QUEUE_BYTES);
    qcom_iris_core_setup(&engine,&ops,&io,&queues,sfr,b->iova+(uint32_t)QCOM_IRIS_QUEUE_BYTES,4);
    engine.debug_level=iris_get(IrisDebug);
    video.engine=true;
    engine.usage=1;                     // held until the end: nothing sleeps in between
    const uint64_t begin_ns=iris_hw_ns();
    const int e=qcom_iris_core_init(&engine);
    if (c->lowering) c->phase=video.failed_at;
    c->lowering=false;
    c->boot_us=(uint32_t)((iris_hw_ns()-begin_ns)/1000);
    c->system_error=engine.last_error;
    if (e) return stop(c,e==-ETIMEDOUT ? "the firmware did not answer" : "the firmware did not start",IrisWindows,0,(uint32_t)-e,engine.last_error);
    // The version comes with the answer to a second message.
    const uint64_t end=iris_hw_ns()+200000000;
    while (!engine.version[0] && iris_hw_ns()<end && !c->bad) {
        qcom_iris_core_thread(&engine);
        iris_hw_ms(1);
    }
    memcpy(c->version,engine.version,sizeof c->version);
    c->version[sizeof c->version-1]=0;
    for (size_t n=strlen(c->version);n && c->version[n-1]==' ';) c->version[--n]=0;
    return route_healthy(c) && engine.state==QcomIrisCoreInit;
}
// After a crash the firmware leaves a line of text about it.
static void last_words(struct iris_state *c)
{
    char text[200];
    unsigned n=0;
    for (;n+1<sizeof text;n++) if (!(text[n]=((volatile const char *)engine.sfr)[4+n])) break;
    text[n]=0;
    if (n) {op_log(c,"last words:");op_log(c,text);}
}
static void video_off(struct iris_state *c)
{
    if (!video.engine) return;
    video.engine=false;
    if (engine.state!=QcomIrisCoreInit) last_words(c);
    if (engine.state!=QcomIrisCoreDeinit) qcom_iris_core_deinit(&engine);
}

// ---- One decode ----
static struct {const uint8_t *data; struct iris_clip head; const struct iris_unit *unit; const uint32_t *crc;} clip;
static bool have_clip(void) {return clip.data!=NULL;}
bool iris_use_clip(const uint8_t *data,uint32_t bytes)
{
    memset(&clip,0,sizeof clip);
    if (!data) return true;
    struct iris_clip h;
    if (bytes<sizeof h || ((uintptr_t)data&7)) return false;
    memcpy(&h,data,sizeof h);
    if (h.magic!=IRIS_CLIP_MAGIC || h.bytes!=bytes || bytes>IRIS_CLIP_MOST || h.codec>=QcomIrisCodecs || h.ten_bit>1 || !h.units || h.units>IRIS_CLIP_UNITS ||
        !h.frames || h.frames>IRIS_CLIP_UNITS || h.width<128 || h.height<128 || h.width>4096 || h.height>4096 || (h.width&1) || (h.height&1)) return false;
    const uint32_t first=(uint32_t)sizeof h+8*h.units+4*h.frames;
    if (first>bytes) return false;
    const struct iris_unit *u=(const struct iris_unit *)(data+sizeof h);
    for (uint32_t i=0;i<h.units;i++) if (u[i].offset<first || u[i].offset>bytes || !u[i].bytes || u[i].bytes>bytes-u[i].offset) return false;
    clip.head=h;
    clip.unit=u;
    clip.crc=(const uint32_t *)(data+sizeof h+8*h.units);
    clip.data=data;
    return true;
}

#define INPUTS 4u
#define OUTPUTS 32u
static struct client {
    struct qcom_iris_session session;
    struct buffer *in[INPUTS], *out[OUTPUTS];
    uint32_t in_bytes, in_free, out_held;       // bits of buffers that are ours at the moment
    struct qcom_iris_frame shown[OUTPUTS];      // handed back and not looked at yet, in order
    unsigned head, waiting;
    struct qcom_iris_stream_info info;
    unsigned changes; bool failed, last, begun;
    uint32_t error;
} client;
static int op_send(void *p,const void *message,uint32_t size) {(void)p;return qcom_iris_core_send(&engine,message,size);}
static int op_allocate(void *p,uint32_t bytes,uint64_t *address,void **handle)
{
    struct buffer *b=buffer_new(p,bytes,IRIS_LEAF,IrisMemoryBlock);
    if (!b) return -ENOMEM;
    *address=b->iova;
    *handle=b;
    return 0;
}
static void op_release(void *p,void *handle) {(void)p;(void)handle;}        // stays mapped until the block has no power
static bool op_wait(void *p,struct qcom_iris_session *s,unsigned ms) {return until(p,&s->responded,ms);}
static void op_signal(void *p,struct qcom_iris_session *s) {(void)p;(void)s;}
static void op_input_done(void *p,struct qcom_iris_session *s,const struct qcom_iris_frame *f)
{
    struct iris_state *c=p;
    (void)s;
    if (f->index<INPUTS && !(client.in_free&1u<<f->index)) {client.in_free|=1u<<f->index;c->decode.taken++;}
}
static void op_output_done(void *p,struct qcom_iris_session *s,const struct qcom_iris_frame *f)
{
    (void)p;(void)s;
    client.last|=f->last;
    if (f->index>=OUTPUTS || !client.out[f->index] || (client.out_held&1u<<f->index) || client.waiting==OUTPUTS || f->device_addr!=client.out[f->index]->iova) {
        client.failed=true;             // a buffer that it does not have
        client.error=0;
        return;
    }
    client.out_held|=1u<<f->index;
    client.shown[(client.head+client.waiting++)%OUTPUTS]=*f;
}
static void op_settings(void *p,struct qcom_iris_session *s,const struct qcom_iris_stream_info *info)
{
    (void)p;(void)s;
    client.info=*info;
    client.changes++;
}
static void op_failed(void *p,struct qcom_iris_session *s,uint32_t error)
{
    (void)p;(void)s;
    client.failed=true;
    client.error=error;
}

static uint32_t rows(uint32_t crc,const uint8_t *from,uint32_t stride,uint32_t bytes,uint32_t count)
{
    for (uint32_t y=0;y<count;y++) crc=iris_hw_crc32(crc,from+(size_t)y*stride,bytes);
    return crc;
}
// Both strides are the width rounded up to 128 pixels. The colour starts after the luma lines rounded up to 32: that is what the
// firmware is told. Our notes from Linux speak of colour right after the 720 lines of a picture whose buffer has 736, so a mismatch
// is tried with the coded and with the visible number of lines, too. The detail says which one it was.
static bool picture_right(struct iris_state *c,const struct buffer *b,uint32_t want,uint32_t *got)
{
    const struct qcom_iris_stream_info *i=&client.info;
    const uint32_t deep=clip.head.ten_bit ? 2 : 1,stride=i->output_width*deep,bytes=clip.head.width*deep,h=clip.head.height;
    const uint8_t *top=(const uint8_t *)b->cpu+(size_t)i->crop_top*stride+i->crop_left*deep;
    const uint32_t luma=rows(0,top,stride,bytes,h),lines[3]={i->output_height,i->coded_height,h};
    const size_t half=(size_t)(i->crop_top/2)*stride+i->crop_left*deep;
    for (unsigned n=0;n<3;n++) {
        if (n && lines[n]>=lines[n-1]) continue;                // also keeps the last line inside the buffer
        const uint32_t crc=rows(luma,(const uint8_t *)b->cpu+(size_t)lines[n]*stride+half,stride,bytes,h/2);
        if (!n) *got=crc;
        if (crc!=want) continue;
        c->decode.colour_line=lines[n];
        return true;
    }
    return false;
}
static bool show(struct iris_state *c,const struct qcom_iris_frame *f)
{
    struct iris_decode *d=&c->decode;
    struct buffer *b=client.out[f->index];
    if (f->error) d->errors++;
    if (f->data_size && !f->noshow) {
        const uint32_t n=d->shown++;
        uint32_t got=0;
        if (!d->first_ns) d->first_ns=iris_hw_ns();
        const uint64_t from=iris_hw_ns();
        iris_hw_flush(b->cpu,client.info.output_size);          // the block does not look into the cache
        const bool right=n<clip.head.frames && picture_right(c,b,clip.crc[n],&got);
        d->crc_ns+=iris_hw_ns()-from;
        if (right) d->good++;
        else if (!d->bad++) {d->first_bad=n;d->got=got;d->want=n<clip.head.frames ? clip.crc[n] : 0;}
    } else {
        // Hidden pictures of VP9 come back like this, and the end of the stream. The detail lists the first ones.
        if (d->empty<IRIS_EMPTIES) c->empties[d->empty]=(struct iris_empty){f->timestamp,f->hfi_flags,f->picture_type,d->shown};
        d->empty++;
    }
    if (client.last) return true;
    iris_hw_flush(b->cpu,client.info.output_size);
    if (qcom_iris_session_queue_output(&client.session,f->index,b->iova,client.info.output_size)) return stop(c,"cannot hand back a picture",IrisWindows,0,f->index,0);
    client.out_held&=~(1u<<f->index);
    return true;
}
// The first pictures' size is known: buffers for them, and the picture side starts.
static bool begin_output(struct iris_state *c)
{
    struct iris_decode *d=&c->decode;
    const struct qcom_iris_stream_info *i=&client.info;
    d->coded_width=i->coded_width;d->coded_height=i->coded_height;
    d->out_width=i->output_width;d->out_height=i->output_height;
    d->out_bytes=i->output_size;d->out_count=i->output_min_count;
    d->bit_depth=i->bit_depth;
    if (!phase(c,"decode-output",false)) return false;
    const uint32_t deep=clip.head.ten_bit ? 2 : 1;
    if (!i->supported || (i->bit_depth&0xffff)!=(clip.head.ten_bit ? 10u : 8u)) return stop(c,"the stream is of another kind than the clip says",IrisWindows,0,i->bit_depth,0);
    if (i->crop_width!=clip.head.width || i->crop_height!=clip.head.height || i->crop_left+i->crop_width>i->output_width ||
        i->crop_top+i->crop_height>i->output_height || (uint64_t)i->output_width*deep*i->output_height*3/2>i->output_size)
        return stop(c,"the stream has another size than the clip says",IrisWindows,0,i->crop_width,i->crop_height);
    if (!i->output_min_count || i->output_min_count>OUTPUTS) return stop(c,"number of picture buffers",IrisWindows,0,i->output_min_count,OUTPUTS);
    for (unsigned n=0;n<i->output_min_count;n++) if (!(client.out[n]=buffer_new(c,i->output_size,IRIS_LEAF,IrisMemoryCached))) return false;
    if (qcom_iris_decoder_start_output(&client.session,0,0)) return stop(c,"the picture side did not start",IrisWindows,0,client.error,0);
    for (unsigned n=0;n<i->output_min_count;n++)
        if (qcom_iris_session_queue_output(&client.session,n,client.out[n]->iova,i->output_size)) return stop(c,"cannot queue a picture buffer",IrisWindows,0,n,0);
    client.out_held=0;
    client.begun=true;
    return phase(c,"decode-pictures",false);
}
static bool feed(struct iris_state *c)          // the next access unit into a free buffer
{
    struct iris_decode *d=&c->decode;
    const struct iris_unit *u=&clip.unit[d->queued];
    const unsigned n=(unsigned)__builtin_ctz(client.in_free);
    struct buffer *b=client.in[n];
    if (u->bytes>client.in_bytes) return stop(c,"an access unit is too large",IrisWindows,0,u->bytes,client.in_bytes);
    memcpy(b->cpu,clip.data+u->offset,u->bytes);
    iris_hw_flush(b->cpu,u->bytes);
    if (qcom_iris_session_queue_input(&client.session,n,b->iova,client.in_bytes,0,u->bytes,d->queued,0)) return stop(c,"cannot queue an access unit",IrisWindows,0,d->queued,0);
    client.in_free&=~(1u<<n);
    d->queued++;
    return true;
}
static bool decode_all(struct iris_state *c)
{
    struct iris_decode *d=&c->decode;
    struct qcom_iris_session *s=&client.session;
    if (qcom_iris_session_open(s)) return stop(c,"the session did not open",IrisWindows,0,engine.last_error,0);
    if (qcom_iris_decoder_set_format(s,clip.head.width,clip.head.height)) return stop(c,"picture size",IrisWindows,0,clip.head.width,clip.head.height);
    const struct qcom_iris_buffer_query q={.codec=s->codec,.src_width=s->src_width,.src_height=s->src_height,.dst_width=s->dst_width,.dst_height=s->dst_height,
        .crop_width=s->crop_width,.crop_height=s->crop_height,.output_min_count=s->output_min_count,.num_vpp_pipe=4,.max_mbpf=138240};
    client.in_bytes=qcom_iris_buffer_size(&q,QcomIrisBufInput);
    for (unsigned n=0;n<INPUTS;n++) if (!(client.in[n]=buffer_new(c,client.in_bytes,IRIS_LEAF,IrisMemoryCached))) return false;
    client.in_free=(1u<<INPUTS)-1;
    if (qcom_iris_decoder_start_input(s)) return stop(c,"the stream side did not start",IrisWindows,0,client.error,0);
    if (!phase(c,"decode",false)) return false;
    bool drained=false;
    uint64_t moved=iris_hw_ns();
    uint32_t mark=0;
    for (;;) {
        while (client.in_free && d->queued<d->units) if (!feed(c)) return false;
        if (client.begun && !drained && d->queued==d->units) {
            if (qcom_iris_decoder_drain(s)) return stop(c,"the end was not taken",IrisWindows,0,0,0);
            drained=true;
        }
        qcom_iris_core_thread(&engine);
        if (!wanted(c) || !route_healthy(c)) return false;
        if (engine.state!=QcomIrisCoreInit) return stop(c,"the firmware crashed",IrisWindows,0,engine.last_error,0);
        if (client.failed) return stop(c,"the firmware reported an error",IrisWindows,0,client.error,0);
        if (client.changes!=d->settings) {
            if (++d->settings>1) return stop(c,"the picture size changes, which this test does not do",IrisWindows,0,client.info.coded_width,client.info.coded_height);
            if (!begin_output(c)) return false;
        }
        while (client.waiting) {
            const struct qcom_iris_frame f=client.shown[client.head];
            client.head=(client.head+1)%OUTPUTS;
            client.waiting--;
            if (!show(c,&f)) return false;
        }
        if (client.last) return true;
        if (__atomic_load_n(&stop_wanted,__ATOMIC_ACQUIRE)) {d->stopped=true;return true;}
        const uint32_t at=d->queued+d->taken+d->shown+d->empty+d->settings;
        if (at!=mark) {mark=at;moved=iris_hw_ns();continue;}
        if (iris_hw_ns()-moved>2000000000ull) return stop(c,"no progress for two seconds",IrisWindows,0,d->taken,d->shown);
        iris_hw_ms(1);
    }
}
static bool decode(struct iris_state *c)
{
    static const struct qcom_iris_session_ops shape={.send=op_send,.allocate=op_allocate,.release=op_release,.wait=op_wait,.signal=op_signal,
        .input_done=op_input_done,.output_done=op_output_done,.settings_change=op_settings,.failed=op_failed};
    static struct qcom_iris_session_ops ops;
    struct iris_decode *d=&c->decode;
    if (!phase(c,"decode-session",true)) return false;
    ops=shape;
    ops.context=c;
    memset(&client,0,sizeof client);
    *d=(struct iris_decode){.ran=true,.codec=clip.head.codec,.width=clip.head.width,.height=clip.head.height,.units=clip.head.units,.frames=clip.head.frames};
    d->begin_ns=iris_hw_ns();
    struct qcom_iris_session *s=&client.session;
    qcom_iris_session_init(s,&ops,&engine.header_id,&engine.packet_id,qcom_iris_core_session_id(&engine),(enum qcom_iris_codec)clip.head.codec,4);
    if (qcom_iris_core_add_session(&engine,s)) return stop(c,"no room for a session",IrisWindows,0,0,0);
    bool ok=decode_all(c);
    d->end_ns=iris_hw_ns();
    d->last_error=client.error;
    // Leave in order as long as the firmware listens: pictures, stream, session. After trouble the power-down stops it for good.
    if (!c->bad && engine.state==QcomIrisCoreInit) {
        phase(c,"decode-end",false);
        if (client.begun && qcom_iris_session_stop(s,false)) ok=stop(c,"the picture side did not stop",IrisWindows,0,s->last_error,0);
        if (!c->bad && qcom_iris_session_stop(s,true)) ok=stop(c,"the stream side did not stop",IrisWindows,0,s->last_error,0);
        if (!c->bad && qcom_iris_session_close(s)) ok=stop(c,"the session did not close",IrisWindows,0,s->last_error,0);
    }
    qcom_iris_core_remove_session(&engine,s);
    c->system_error=engine.last_error;
    if (ok && !d->stopped && (d->good!=d->frames || d->bad)) ok=stop(c,"pictures differ from the software decoder's",IrisWindows,d->first_bad,d->got,d->want);
    return ok && !c->bad;
}
