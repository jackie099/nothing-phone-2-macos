// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runs the driver's real code (PongIrisCore.c and the message layer) against model.c. usage: test FIRMWARE [ladder|streams|trouble|inject OP HOW FIRST STEP]
#include "model.h"
#include "QcomIrisBuffers.h"
#include "QcomIrisCore.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks,failures;
#define CHECK(ok,...) do {checks++;if (!(ok)) {if (failures++<20) {printf("FAILED line %d: ",__LINE__);printf(__VA_ARGS__);printf("\n");}}} while (0)
static struct iris_state s;
static char text[16384];
static void fresh(void) {memset(&s,0,sizeof s);model_reset();}
static void safe(const char *what,long at)          // after any operation, however it went
{
    const char *left;
    const bool off=model_is_off(&left) || (s.tcs_lost && s.spent && !strcmp(left,"a voting slot is in use"));
    CHECK(!seen.pll_words || s.pll_set,"PLL0 values");
    if (!off || seen.violations || (!s.spent && seen.live)) {iris_summary(&s,text,sizeof text);}
    CHECK(off,"%s %ld: %s; %s",what,at,left ? left : "",text);
    CHECK(!seen.violations,"%s %ld: %u violations; %s",what,at,seen.violations,text);
    CHECK(s.spent || !seen.live,"%s %ld: %d blocks of memory left; %s",what,at,seen.live,text);
}
static int climb(unsigned to)                       // all operations up to this one, nothing going wrong
{
    const struct plan keep=plan_now;
    int e=0;
    plan_now=(struct plan){.gcc_off=keep.gcc_off,.cc_off=keep.cc_off,.cc_mute=keep.cc_mute,.camera=keep.camera};
    for (unsigned op=1;op<=to && !e;op++) e=iris_run(&s,op);
    plan_now=keep;
    return e;
}
static void jump(unsigned op) {fresh();s.passed=((1u<<op)-1)&~1u;}   // as if all before it had passed: everything is done for the first time
static void ladder(void)
{
    for (int variant=0;variant<16;variant++) {
        plan_now=(struct plan){.gcc_off=variant&1,.cc_off=variant&2,.cc_mute=variant&8,.camera=variant&4};
        fresh();
        CHECK(iris_run(&s,IrisOpController)==ENOTSUP && iris_run(&s,IrisOpDecode)==ENOTSUP && iris_run(&s,0)==EINVAL && iris_run(&s,IrisOps)==EINVAL && !seen.steps,"refusals");
        iris_summary(&s,text,sizeof text);
        CHECK(strstr(text,"op=9 REFUSED: operation 1 (look at"),"refused: %s",text);
        for (unsigned op=1;op<IrisOps;op++) {
            const long before=seen.steps;
            if (!variant) printf("== %u %s\n",op,iris_op_name(op));
            const int e=iris_run(&s,op);
            iris_detail(&s,text,sizeof text);
            if (!variant) printf("%s%ld accesses\n",text,seen.steps-before);
            CHECK(!e,"variant %d op %u: %d %s",variant,op,e,text);
            CHECK(strlen(text)<15000,"text");
            CHECK(!s.spent && s.down_passes<=1 && !s.down_faults,"variant %d op %u: %u passes %u faults",variant,op,s.down_passes,s.down_faults);
            safe("ladder",op);
        }
        CHECK(seen.mxc_votes==(variant&4 ? 0 : 1) && seen.mm1_votes==1,"votes %d %d",seen.mxc_votes,seen.mm1_votes);
        CHECK(s.passed==(1u<<IrisOps)-2,"passed %x",s.passed);
        iris_detail(&s,text,sizeof text);
    }
}
static void lists(void)
{
    static const struct {unsigned window; uint32_t offset;} never[]={{IrisVpu,0xb2000},{IrisVpu,0xb2014},{IrisVpu,0xa0000},{IrisVpu,0},{IrisGcc,0x42000},{IrisGcc,0x42008},
        {IrisGcc,0x36004},{IrisCc,0x8060},{IrisCc,0x80a0},{IrisRsc,0xd00+0x2a0*3+0x14},{IrisRsc,0x1c00},{IrisSmmu,0x400},{IrisSmmu,0x80000},{IrisDb,0x20000}};
    fresh();
    for (unsigned i=0;i<sizeof never/sizeof *never;i++)
        CHECK(!iris_allowed(never[i].window,never[i].offset,false) && !iris_allowed(never[i].window,never[i].offset,true),"%u+%x is allowed",never[i].window,never[i].offset);
    for (uint32_t o=0;o<0x20000;o+=4) CHECK(!iris_allowed(IrisDb,o,true),"command db is writable");
    for (uint32_t o=0;o<0x100000;o+=4) if (iris_allowed(IrisSmmu,o,true)) CHECK(false,"smmu+%x is writable without a claim",o);
    CHECK(iris_set(IrisRate,240) && iris_set(IrisRate,338) && iris_set(IrisRate,366) && !iris_set(IrisRate,444) && !iris_set(IrisRate,481) && !iris_set(IrisRate,533) && !iris_set(IrisDebug,32) && !iris_set(7,1),"settings");
    iris_set(IrisRate,240);
}
// An encoder must not get past the last door, however the message is made.
static void encoder(void)
{
    uint8_t m[512] __attribute__((aligned(8)));
    static const uint32_t good[]={1,3,5},bad[]={0,2,4,6,7,8,0x101,0xffffffff};
    struct qcom_iris_hfi_writer w;
    for (unsigned i=0;i<3+sizeof bad/4;i++) {
        const uint32_t codec=i<3 ? good[i] : bad[i-3];
        for (unsigned where=0;where<3;where++) {
            uint32_t v=7;
            qcom_iris_hfi_begin(&w,m,sizeof m,1,1);
            for (unsigned k=0;k<where;k++) qcom_iris_hfi_add(&w,HFI_PROP_STAGE,0,HFI_PAYLOAD_U32,0,k,&v,4);
            qcom_iris_hfi_add(&w,HFI_PROP_CODEC,0,HFI_PAYLOAD_U32_ENUM,0,9,&codec,4);
            CHECK(qcom_iris_decoder_only(m,qcom_iris_hfi_size(&w))==(i<3),"codec %u",codec);
        }
    }
    for (uint32_t type=0;type<16;type++) {
        struct qcom_iris_hfi_buffer b={.type=type};
        qcom_iris_hfi_begin(&w,m,sizeof m,1,1);
        qcom_iris_hfi_add(&w,HFI_CMD_BUFFER,0,HFI_PAYLOAD_STRUCTURE,2,1,&b,sizeof b);
        CHECK(qcom_iris_decoder_only(m,qcom_iris_hfi_size(&w))==(type!=9 && type!=13),"buffer %u",type);
    }
    // A codec hidden behind the counted packets, or in a message that is cut short.
    uint32_t v=2;
    qcom_iris_hfi_begin(&w,m,sizeof m,1,1);
    qcom_iris_hfi_add(&w,HFI_PROP_CODEC,0,HFI_PAYLOAD_U32_ENUM,0,9,&v,4);
    ((struct qcom_iris_hfi_header *)m)->num_packets=0;
    CHECK(!qcom_iris_decoder_only(m,qcom_iris_hfi_size(&w)),"uncounted packet");
    CHECK(!qcom_iris_decoder_only(m,40) && !qcom_iris_decoder_only(m,0) && !qcom_iris_decoder_only(NULL,0),"short message");
}
static uint8_t *clip;
static bool use(unsigned codec,unsigned w,unsigned h,bool ten,unsigned frames)
{
    uint32_t bytes;
    iris_use_clip(NULL,0);
    free(clip);
    clip=model_clip(codec,w,h,ten,frames,&bytes);
    return iris_use_clip(clip,bytes);
}
static void streams(void)
{
    static const struct {unsigned w,h;} sizes[]={{1280,720},{640,360},{1920,1080},{128,128},{850,478},{3840,2160}};
    static const uint32_t rates[]={240,338,366};
    unsigned n=0;
    for (unsigned codec=0;codec<3;codec++) for (unsigned ten=0;ten<=(codec ? 1 : 0);ten++) for (unsigned i=0;i<6;i++) {
        CHECK(use(codec,sizes[i].w,sizes[i].h,ten,i==5 ? 6 : 20),"clip");
        plan_now=(struct plan){0};
        iris_set(IrisRate,rates[n++%3]);
        fresh();
        int e=climb(IrisOpDecode);
        iris_summary(&s,text,sizeof text);
        CHECK(!e && s.decode.good==s.decode.frames && s.decode.colour_line==(sizes[i].h+31)/32*32,"%u %ux%u: %d %s",codec,sizes[i].w,sizes[i].h,e,text);
        CHECK(seen.mhz>iris_get(IrisRate)-0.5 && seen.mhz<iris_get(IrisRate)+0.5,"clock %f",seen.mhz);
        safe("stream",n);
        printf("%s\n   %u buffers, %llu MiB, clock %.1f MHz\n",text,s.buffers,(unsigned long long)s.mapped>>20,seen.mhz);
    }
    iris_set(IrisRate,240);
    // Two of 4K at once: logs/op10-hevc-4k-two.txt.
    static const struct {unsigned codec,h; bool ten;} two[]={{0,2160,false},{1,2160,false},{1,2160,true},{2,2160,false},{2,2160,true},{1,2304,true}};
    for (unsigned i=0;i<sizeof two/sizeof *two;i++) for (unsigned op=IrisOpStreams;op<=IrisOpDamage;op++) {
        CHECK(use(two[i].codec,two[i].h==2160 ? 3840 : 4096,two[i].h,two[i].ten,12),"clip");
        fresh();
        const int e=climb(op);
        iris_summary(&s,text,sizeof text);
        CHECK(!e && seen.most_bytes<=IRIS_MOST_MEMORY+IRIS_TABLE_MEMORY,"two of 4K, codec %u, %s: %d, %llu KiB: %s",two[i].codec,two[i].ten ? "10 bits" : "8 bits",e,(unsigned long long)seen.most_bytes>>10,text);
        safe("two of 4K",i);
    }
    CHECK(use(0,1280,720,false,1),"clip");
    fresh();
    CHECK(!climb(IrisOpDecode),"one picture");
    // Again and again in one boot: groups, bank and memory are found again.
    CHECK(use(0,1280,720,false,20),"clip");
    for (int i=0;i<20;i++) {CHECK(!iris_run(&s,i&1 ? IrisOpDecode : IrisOpTalk),"round %d",i);safe("round",i);}
    CHECK(use(1,640,360,true,7),"clip");
    CHECK(!iris_run(&s,IrisOpDecode),"other clip");
    // Clips that must be refused
    uint32_t bytes;
    uint8_t *c=model_clip(0,640,360,false,3,&bytes);
    struct iris_clip *h=(struct iris_clip *)c;
    struct iris_unit *u=(struct iris_unit *)(h+1);
    CHECK(iris_use_clip(c,bytes) && !iris_use_clip(c,bytes-4),"size");
#define REFUSED(field,value) do {const uint32_t keep=field;field=value;CHECK(!iris_use_clip(c,bytes),#field);field=keep;} while (0)
    REFUSED(h->magic,1);REFUSED(h->codec,3);REFUSED(h->codec,0xffffffff);REFUSED(h->units,0);REFUSED(h->units,1201);REFUSED(h->frames,0x40000000);REFUSED(h->width,0);REFUSED(h->width,8192);
    REFUSED(h->height,361);REFUSED(u[1].offset,8);REFUSED(u[1].offset,0xfffffff0);REFUSED(u[2].bytes,0xffffffff);REFUSED(u[2].bytes,0);REFUSED(h->ten_bit,2);
    iris_use_clip(NULL,0);
    free(c);
}
static void trouble(void)
{
    CHECK(use(0,1280,720,false,12),"clip");
    static const struct {const char *name; struct plan plan; unsigned op; int want; bool spent;} cases[]={
        {"PLL does not lock",{.no_lock=true},IrisOpPll,EIO,false},{"PLL does not lock",{.no_lock=true},IrisOpTalk,EIO,false},
        {"bridge stuck",{.bridge_stuck=true},IrisOpController,0,false},{"bridge stuck",{.bridge_stuck=true},IrisOpDecode,0,false},
        {"vote stuck",{.tcs_stuck=true},IrisOpVotes,EIO,true},{"vote stuck",{.tcs_stuck=true},IrisOpDecode,EIO,true},
        {"no boot",{.no_boot=true},IrisOpTalk,EIO,false},{"silent",{.silent=true},IrisOpTalk,EIO,false},{"bad init",{.bad_init=true},IrisOpTalk,EIO,false},
        {"wrong picture",{.wrong_picture=5},IrisOpDecode,EIO,false},{"lost picture",{.lost_picture=4},IrisOpDecode,EIO,false},
        {"colour packed",{.packed=1},IrisOpDecode,0,false},{"other size",{.second_change=6},IrisOpDecode,EIO,false},
        {"stray access",{.stray_at=3},IrisOpDecode,EIO,false},{"crash",{.crash_at=4},IrisOpDecode,EIO,false},{"session error",{.error_at=4},IrisOpDecode,EIO,false},
        {"watchdog",{.watchdog_at=4},IrisOpDecode,EIO,false},{"smmu held",{.route_lease_at=1},IrisOpCore,EIO,false},{"smmu held",{.route_lease_at=2},IrisOpCore,EIO,false},
        {"smmu held",{.route_lease_at=3},IrisOpCore,EIO,false},{"votes held",{.lease_at=1},IrisOpVotes,EIO,false},{"votes held",{.lease_at=2},IrisOpDecode,EIO,false},
    };
    for (unsigned i=0;i<sizeof cases/sizeof *cases;i++) {
        plan_now=(struct plan){0};
        fresh();
        CHECK(!climb(cases[i].op),"climb");
        plan_now=cases[i].plan;
        seen.scm=seen.memory=seen.stores=seen.says=seen.leases=seen.route_leases=0;
        const int e=iris_run(&s,cases[i].op);
        iris_summary(&s,text,sizeof text);
        printf("%-18s %s\n",cases[i].name,text);
        CHECK(e==cases[i].want,"%s: %d",cases[i].name,e);
        CHECK(s.spent==cases[i].spent,"%s: locked %d",cases[i].name,s.spent);
        if (!cases[i].plan.tcs_stuck) safe(cases[i].name,i);
        else CHECK(!seen.violations,"%s",cases[i].name);
        if (cases[i].plan.packed) CHECK(s.decode.colour_line==720,"colour at %u",s.decode.colour_line);
        if (cases[i].plan.crash_at) {iris_detail(&s,text,sizeof text);CHECK(strstr(text,"last words") && strstr(text,"assert at line 42") && strstr(text,"about to fail"),"last words");}
        plan_now=(struct plan){0};
        CHECK((s.spent ? iris_run(&s,cases[i].op)==ENXIO : !iris_run(&s,cases[i].op)),"%s: again",cases[i].name);
        if (!s.spent) safe("again",i);
    }
    CHECK(use(0,1280,712,false,4),"clip");
    plan_now=(struct plan){.packed=2};
    fresh();
    CHECK(!climb(IrisOpTalk) && !(plan_now.packed=2,iris_run(&s,IrisOpDecode)) && s.decode.colour_line==720,"colour after the coded lines, %u",s.decode.colour_line);
    plan_now=(struct plan){0};
    CHECK(use(0,1280,720,false,12),"clip");
    // Every call that can be refused, one after the other, until a run has no more of them.
    CHECK(use(0,128,128,false,4),"clip");
    static const char *const kinds[]={"memory","secure call","secure call, done","firmware store","stop","vote lease","route lease"};
    for (unsigned kind=0;kind<7;kind++) for (unsigned op=IrisOpPll;op<IrisOps;op++) for (int at=1;;at+=kind==3 ? (op<IrisOpStreams ? 37 : 997) : kind==4 && op>=IrisOpStreams ? 13 : 1) {
        plan_now=(struct plan){0};
        jump(op);
        *(kind==0 ? &plan_now.memory_at : kind<3 ? &plan_now.scm_at : kind==3 ? &plan_now.store_at : kind==4 ? &plan_now.stop_at : kind==5 ? &plan_now.lease_at : &plan_now.route_lease_at)=at;
        plan_now.scm_how=kind==2;
        const int e=iris_run(&s,op);
        const int made=kind==0 ? seen.memory : kind<3 ? seen.scm : kind==3 ? seen.stores : kind==4 ? seen.says : kind==5 ? seen.leases : seen.route_leases;
        if (made<at) {CHECK(!e,"%s op %u: %d",kinds[kind],op,e);break;}
        CHECK(e || kind==2 || (kind==1 && at==1) || (kind==0 && op==IrisOpDamage),"%s %d op %u: passed",kinds[kind],at,op);      // the first only asks, and its answer is only noted
        safe(kinds[kind],op*1000+at);
    }
}
// One register access misbehaves. Whatever it is, all that is switched on must go off again and no other block may notice.
static void inject(unsigned op,int how,long first,long step)
{
    CHECK(use(0,128,128,false,4),"clip");
    plan_now=(struct plan){0};
    jump(op);
    CHECK(!iris_run(&s,op),"clean run");
    const long count=seen.steps;
    long runs=0,locked=0,passed=0;
    for (long at=first+1;at<=count;at+=step) {
        jump(op);
        plan_now.fail_at=at;
        plan_now.fail_how=how;
        const int e=iris_run(&s,op);
        runs++;locked+=s.spent;passed+=!e;
        const unsigned before=failures;
        safe("inject",at);
        if (failures!=before) printf("^ access %ld of op %u, how %d\n",at,op,how);
        if (how==1) CHECK(e || s.pll_set || s.pll_back,"access %ld of op %u: nobody noticed",at,op);
    }
    printf("op %u how %d: %ld accesses, %ld tried, %ld passed all the same, %ld locked\n",op,how,count,runs,passed,locked);
}
// A file from tools/make_clip.py: is it taken, and do its access units fit the buffers they go to?
static void file(const char *path)
{
    FILE *f=fopen(path,"rb");
    if (!f) {CHECK(false,"%s",path);return;}
    fseek(f,0,SEEK_END);
    const long bytes=ftell(f);
    rewind(f);
    uint8_t *c=malloc((size_t)bytes);
    CHECK(fread(c,1,(size_t)bytes,f)==(size_t)bytes,"read");
    fclose(f);
    CHECK(iris_use_clip(c,(uint32_t)bytes),"%s is refused",path);
    const struct iris_clip *h=(const struct iris_clip *)c;
    const struct iris_unit *u=(const struct iris_unit *)(h+1);
    const uint32_t a=h->codec ? 32 : 16;
    const struct qcom_iris_buffer_query q={.codec=(enum qcom_iris_codec)h->codec,.src_width=(h->width+a-1)/a*a,.src_height=(h->height+a-1)/a*a,.crop_width=h->width,.crop_height=h->height,.num_vpp_pipe=4,.max_mbpf=138240};
    const uint32_t room=qcom_iris_buffer_size(&q,QcomIrisBufInput);
    uint32_t most=0;
    for (unsigned i=0;i<h->units;i++) if (u[i].bytes>most) most=u[i].bytes;
    CHECK(most<=room,"unit of %u bytes, buffer of %u",most,room);
    printf("%s: %ux%u, %u units, largest %u of %u\n",path,h->width,h->height,h->units,most,room);
    iris_use_clip(NULL,0);
    free(c);
}
int main(int argc,char **argv)
{
    const char *what=argc>2 ? argv[2] : "ladder";
    if (argc<2 || !model_firmware(argv[1])) {printf("no firmware image\n");return 2;}
    setvbuf(stdout,NULL,_IOLBF,0);
    if (!strcmp(what,"ladder")) {
        lists();
        encoder();
        CHECK(use(0,1280,720,false,12),"clip");
        model_quiet(false);
        ladder();
    } else {
        model_quiet(true);
        if (!strcmp(what,"streams")) streams();
        else if (!strcmp(what,"trouble")) trouble();
        else if (!strcmp(what,"clip") && argc>3) file(argv[3]);
        else if (!strcmp(what,"inject") && argc>6) inject((unsigned)atoi(argv[3]),atoi(argv[4]),atol(argv[5]),atol(argv[6]));
        else return 2;
    }
    if (strcmp(what,"clip")) printf("%s: %u checks, %u failures\n",what,checks,failures);
    return failures!=0;
}
