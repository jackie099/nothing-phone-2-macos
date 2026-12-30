/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * /dev/pongtee, see PongTee.h. The message format and the invoke loop are UniXNU's QcomTeeMsg.c, unchanged; here are the secure monitor
 * call, the memory QTEE may see, the listeners that a program serves, and the clean-up behind a program that went away.
 *   kern.pong_tee          1 makes the node (root). The secure world takes our memory as it is; Android registers it first ("SHM bridge"),
 *                          which would change the rules for every other secure call and is not needed
 *   kern.pong_tee_status   one line
 * All of it lives in one block that is taken when the node is made and never given back: the trustlet needs 13 MB in one piece, and a few
 * minutes after the start no such piece is left. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/conf.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <miscfs/devfs/devfs.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include "QcomTeeMsg.h"
#include "PongTee.h"
#include "PongTeeSensor.h"
void IOSleep(unsigned ms);
/* PongTeeMemory.cpp: zeroed, physically contiguous, cached */
bool pong_tee_memory(uint32_t bytes,void **va,uint64_t *pa);

enum {Memories=16,Remotes=48,PoolBytes=18<<20,InBytes=0x10000,OutBytes=0x1000,ServeMs=10000};
enum {Primordial=0x80000000u,FirstMemory=0x80000100u,FirstMapping=0x80000200u,FirstListener=0x80010000u};
struct block {void *va; uint64_t pa; uint32_t bytes; int held;};          /* held: references QTEE has, to it or to its mapping */
static LCK_GRP_DECLARE(group,"pong tee");
static LCK_MTX_DECLARE(calls,&group);           /* one call into QTEE at a time, from its start to its end */
static LCK_MTX_DECLARE(state,&group);           /* the rest */
static struct {
    struct block in,out,block[Memories];
    void *pool; uint64_t pool_pa;
    struct qtee_session session;
    uint32_t remote[Remotes];                   /* QTEE's objects the program holds */
    bool open,dying,broken;
    enum {Quiet,Asked,Taken,Answered} serve; uint32_t listener,op; int32_t answer;
    uint32_t loads,leaks,interrupts,busy; int64_t last;
} t;
static void *node;

/* ---- the secure monitor call ---- */
static void clean(const void *p,uint32_t bytes)
{
    uintptr_t a=(uintptr_t)p&~63ull;
    for (const uintptr_t end=(uintptr_t)p+bytes;a<end;a+=64) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
struct answer {int64_t error; uint64_t a,b,c;};
static struct answer smc(uint32_t function,uint32_t info,uint64_t a,uint64_t b,uint64_t c,uint64_t d)
{
    struct answer r={-1,0,0,0};
    for (unsigned busy=0;busy<200;busy++) {
        uint64_t f=function,session=0;
        for (;;) {
            register uint64_t x0 __asm__("x0")=f; register uint64_t x1 __asm__("x1")=info;
            register uint64_t x2 __asm__("x2")=a; register uint64_t x3 __asm__("x3")=b;
            register uint64_t x4 __asm__("x4")=c; register uint64_t x5 __asm__("x5")=d;
            register uint64_t x6 __asm__("x6")=session; register uint64_t x7 __asm__("x7")=0;
            __asm__ volatile("smc #0" : "+r"(x0),"+r"(x1),"+r"(x2),"+r"(x3),"+r"(x4),"+r"(x5),"+r"(x6),"+r"(x7) ::
                "x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory");
            r=(struct answer){(int64_t)x0,x1,x2,x3};
            if (r.error!=1) break;                  /* 1: interrupted, go on with the session in x6 */
            f=1; session=x6; t.interrupts++;
        }
        if (r.error!=-12) break;                    /* another secure call is under way */
        t.busy++;
        IOSleep(5);
    }
    t.last=r.error;
    return r;
}
#define FUNCTION(owner,service,command) (1u<<30|(uint32_t)(owner)<<24|(service)<<8|(command))
enum {TrustedOs=50};

/* The lowest place in the pool that overlaps nothing: first the start, then behind each block. */
static bool free_at(uint32_t at,uint32_t bytes,uint32_t *behind)
{
    if (at>PoolBytes || bytes>PoolBytes-at) return false;
    for (int i=-2;i<Memories;i++) {
        const struct block *b=i==-2 ? &t.in : i==-1 ? &t.out : &t.block[i];
        const uint32_t from=b->bytes ? (uint32_t)(b->pa-t.pool_pa) : 0;
        if (b->bytes && at<from+b->bytes && from<at+bytes) {*behind=from+b->bytes; return false;}
    }
    return true;
}
static bool take(struct block *m,uint32_t bytes)
{
    uint32_t at=0;
    while (!free_at(at,bytes,&at)) if (at>=PoolBytes || bytes>PoolBytes-at) return false;
    *m=(struct block){(uint8_t *)t.pool+at,t.pool_pa+at,bytes,0};
    bzero(m->va,bytes);
    clean(m->va,bytes);
    return true;
}
static void give(struct block *m)
{
    if (!m->bytes) return;
    if (m->held>0) {t.leaks++; return;}             /* QTEE may still write there: the place stays taken */
    *m=(struct block){0};
}

/* ---- calls ---- */
static void released(uint32_t object)
{
    uint32_t i=object-FirstMemory;
    if (i>=Memories) i=object-FirstMapping;
    if (i<Memories && t.block[i].held>0) t.block[i].held--;
}
/* QTEE tells about released objects in the rest of the answer buffer; the loop only counts them. Same layout as qtee_drain_async. */
static void look_for_releases(bool callback)
{
    const uint8_t *out=t.out.va;
    const uint32_t *w=t.out.va;
    uint32_t at=0;
    if (callback) {
        if ((w[2]&0xffff)==QTEE_OP_RELEASE) released(w[1]);
        struct qtee_callback cb;
        if (qtee_parse_callback(t.out.va,OutBytes,&cb)) return;
        at=(16+4*0+8*cb.n+7)&~7u;
        for (unsigned i=0;i<cb.n;i++) if (cb.args[i].type==QteeIB || cb.args[i].type==QteeOB) at+=(cb.args[i].size+7)&~7u;
    }
    while (at+12<=OutBytes) {
        const uint32_t *m=(const uint32_t *)(const void *)(out+at);
        if (m[0]>>16!=1 || m[1]!=QTEE_OP_RELEASE || m[2]>(OutBytes-at-12)/4) break;
        for (uint32_t i=0;i<m[2];i++) released(m[3+i]);
        at+=(12+4*m[2]+7)&~7u;
    }
}
static int monitor(void *ctx,int response,uint64_t *type,int64_t *result)
{
#pragma unused(ctx)
    clean(t.in.va,InBytes);
    clean(t.out.va,OutBytes);
    /* argument types: 2 = a buffer that is read and written, 0 = a value */
    const struct answer r=response ? smc(FUNCTION(TrustedOs,6,1),2|2<<4,t.out.pa,OutBytes,0,0) :
        smc(FUNCTION(TrustedOs,6,2),4|2<<4|2<<8,t.in.pa,InBytes,t.out.pa,OutBytes);
    clean(t.in.va,InBytes);
    clean(t.out.va,OutBytes);
    *type=r.a; *result=(int64_t)r.b;
    if (!r.error) look_for_releases(r.a==QTEE_RESULT_CALLBACK);
    return r.error ? -EIO : 0;
}
static int32_t map(struct qtee_callback *cb)
{
    if (cb->n!=3 || cb->args[0].type!=QteeOB || cb->args[0].size<20 || cb->args[1].type!=QteeIO || cb->args[2].type!=QteeOO) return -22;
    const uint32_t i=cb->args[1].object-FirstMemory;
    if (i>=Memories || !t.block[i].bytes) return -22;
    struct {uint64_t pa,bytes; uint32_t access;} __attribute__((packed)) where={t.block[i].pa,t.block[i].bytes,6};
    clean(t.block[i].va,t.block[i].bytes);
    memcpy(cb->args[0].buf,&where,sizeof where);
    cb->args[0].size=sizeof where;
    cb->args[2].object=FirstMapping+i;
    t.block[i].held++;                              /* the mapping; it is released like the object */
    return 0;
}
static void clean_listeners(void)                   /* their memory: 0x7e000 bytes at most, unlike the 13 MB of a program */
{
    for (uint32_t i=0;i<Memories;i++) if (t.block[i].bytes) clean(t.block[i].va,MIN(t.block[i].bytes,0x80000));
}
static int32_t dispatch(void *ctx,struct qtee_callback *cb)
{
#pragma unused(ctx)
    if (cb->cxt==Primordial) {
        uint32_t ms=1;
        if (cb->op==0) return map(cb);
        if (cb->op==2 && cb->n && cb->args[0].type==QteeIB && cb->args[0].size>=4) memcpy(&ms,cb->args[0].buf,4);
        else if (cb->op!=1) return -22;
        IOSleep(ms>1000 ? 1000 : ms);
        return 0;
    }
    if (cb->cxt<=FirstListener || cb->cxt>FirstListener+0xffff) return -22;
    if (cb->op==1) return 0;                        /* "wait": nothing to do */
    /* The program's other thread serves it, out of the listener's memory object. */
    struct timespec limit={ServeMs/1000,0};
    int error=0;
    clean_listeners();
    lck_mtx_lock(&state);
    t.listener=cb->cxt-FirstListener; t.op=cb->op; t.answer=-19; t.serve=Asked;
    wakeup(&t.serve);
    while (t.serve!=Answered && !t.dying && !error) error=msleep(&t.answer,&state,PCATCH,"pongtee",&limit);
    const int32_t answer=t.serve==Answered ? t.answer : -19;
    t.serve=Quiet;
    lck_mtx_unlock(&state);
    clean_listeners();
    for (unsigned i=0;i<cb->n;i++) {
        if (cb->args[i].type==QteeOB) {memset(cb->args[i].buf,0,cb->args[i].size); if (cb->args[i].size!=4) cb->args[i].size=0;}
        if (cb->args[i].type==QteeOO) cb->args[i].object=QTEE_OBJ_NULL;
    }
    return answer;
}
static int call(uint32_t object,uint32_t op,struct qtee_arg *args,unsigned n,int32_t *result)   /* with `calls` held */
{
    if (t.broken) return EIO;
    const int error=qtee_invoke(&t.session,object,op,args,n,result);
    if (error==QTEE_ERR_TOO_MANY_CALLBACKS || error==-EIO) t.broken=true;
    return error ? (error==-7 ? E2BIG : error==-22 ? EINVAL : EIO) : 0;
}
static bool remote_known(uint32_t object)
{
    if (object==PONG_TEE_ROOT) return true;
    for (unsigned i=0;i<Remotes;i++) if (object && t.remote[i]==object) return true;
    return false;
}
static int invoke(struct pong_tee_invoke *v)
{
    struct qtee_arg args[PONG_TEE_ARGS]={{0}};
    uint32_t used=0;
    int error=0;
    if (v->count>PONG_TEE_ARGS || v->op>0xffff) return EINVAL;
    uint8_t *room=kalloc_data(PONG_TEE_BUFFER_MAX,Z_WAITOK|Z_ZERO);
    if (!room) return ENOMEM;
    lck_mtx_lock(&calls);
    if (!remote_known(v->object) || (v->object==PONG_TEE_ROOT && v->op==QTEE_OP_RELEASE)) error=EBADF;
    for (uint32_t i=0;i<v->count && !error;i++) {
        const struct pong_tee_arg *a=&v->arg[i];
        args[i].type=(uint8_t)a->type;                  /* same numbers: in, out, object in, object out */
        if (a->type<=PongTeeOut) {
            const uint32_t size=(a->size+7)&~7u;
            if (a->size>PONG_TEE_BUFFER_MAX || size>PONG_TEE_BUFFER_MAX-used) {error=E2BIG; break;}
            args[i].buf=room+used; args[i].size=a->size;
            used+=size;
            if (a->type==PongTeeIn && a->size) error=copyin((user_addr_t)a->data,args[i].buf,a->size);
        } else if (a->type==PongTeeObjectIn) {
            const uint32_t o=a->object,m=o-FirstMemory;
            args[i].object=o;
            if (o && !(m<Memories && t.block[m].bytes) && !(o>FirstListener && o<=FirstListener+0xffff) && !remote_known(o)) error=EBADF;
        } else if (a->type!=PongTeeObjectOut) error=EINVAL;
    }
    if (!error) {
        for (uint32_t i=0;i<v->count;i++) {             /* each object goes over with one reference, which QTEE gives back */
            const uint32_t m=args[i].object-FirstMemory;
            if (args[i].type==QteeIO && m<Memories) {t.block[m].held++; clean(t.block[m].va,t.block[m].bytes);}
        }
        error=call(v->object,v->op,args,v->count,&v->result);
        for (uint32_t i=0;i<v->count;i++) {
            const uint32_t m=args[i].object-FirstMemory;
            if (args[i].type==QteeIO && m<Memories) clean(t.block[m].va,t.block[m].bytes);
        }
    }
    if (!error && v->op==QTEE_OP_RELEASE)
        for (unsigned i=0;i<Remotes;i++) if (t.remote[i]==v->object) {t.remote[i]=0; break;}
    for (uint32_t i=0;i<v->count && !error && !v->result;i++) {
        struct pong_tee_arg *a=&v->arg[i];
        if (a->type==PongTeeOut) {
            a->size=MIN(a->size,args[i].size);
            if (a->size) error=copyout(args[i].buf,(user_addr_t)a->data,a->size);
        } else if (a->type==PongTeeObjectOut) {
            a->object=args[i].object;
            unsigned k=0;
            while (a->object && !(a->object&QTEE_OBJ_LOCAL) && k<Remotes && t.remote[k]) k++;
            if (a->object && k<Remotes) t.remote[k]=a->object;
        }
    }
    lck_mtx_unlock(&calls);
    kfree_data(room,PONG_TEE_BUFFER_MAX);
    return error;
}

/* ---- the node ---- */
static int node_open(dev_t dev,int flags,int type,struct proc *p)
{
#pragma unused(dev,flags,type,p)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    lck_mtx_lock(&calls);
    int error=t.open ? EBUSY : t.broken ? EIO : 0;
    for (unsigned i=0;i<Memories && !error;i++) if (t.block[i].bytes && !t.block[i].held) give(&t.block[i]);   /* released since */
    if (!error && !t.in.bytes && !(take(&t.in,InBytes) && take(&t.out,0x4000))) {give(&t.in); error=ENOMEM;}
    if (!error) {
        t.session=(struct qtee_session){.in=t.in.va,.out=t.out.va,.in_size=InBytes,.out_size=OutBytes,.smc=monitor,.dispatch=dispatch};
        t.open=true; t.dying=false; t.serve=Quiet;
    }
    lck_mtx_unlock(&calls);
    return error;
}
static int node_close(dev_t dev,int flags,int type,struct proc *p)
{
#pragma unused(dev,flags,type,p)
    lck_mtx_lock(&state);
    t.dying=true;
    wakeup(&t.answer); wakeup(&t.serve);
    lck_mtx_unlock(&state);
    lck_mtx_lock(&calls);
    for (unsigned i=Remotes;i--;) {                     /* the newest first: the trustlet before its loader */
        int32_t result;
        if (t.remote[i]) call(t.remote[i],QTEE_OP_RELEASE,NULL,0,&result);
        t.remote[i]=0;
    }
    for (unsigned i=0;i<Memories;i++) give(&t.block[i]);
    t.open=false;
    lck_mtx_unlock(&calls);
    return 0;
}
static int node_ioctl(dev_t dev,u_long command,caddr_t data,int flags,struct proc *p)
{
#pragma unused(dev,flags,p)
    int error=0;
    switch (command) {
    case PONG_TEE_ALLOC: {
        struct pong_tee_alloc *a=(void *)data;
        if (!a->size || a->size>PONG_TEE_MEMORY_MAX) return EINVAL;
        lck_mtx_lock(&calls);
        unsigned i=0;
        while (i<Memories && t.block[i].bytes) i++;
        if (i==Memories) error=ENOSPC;
        else if (!take(&t.block[i],(a->size+0x3fff)&~0x3fffu)) error=ENOMEM;
        else {a->id=i; a->size=t.block[i].bytes;}
        lck_mtx_unlock(&calls);
        return error;
    }
    case PONG_TEE_FREE: {
        const uint32_t i=*(const uint32_t *)(const void *)data;
        lck_mtx_lock(&calls);
        if (i>=Memories || !t.block[i].bytes) error=EINVAL;
        else if (t.block[i].held>0) error=EBUSY;
        else give(&t.block[i]);
        lck_mtx_unlock(&calls);
        return error;
    }
    case PONG_TEE_COPY: {                               /* not under `calls`: listeners are served during a call. Close waits for us */
        const struct pong_tee_copy *c=(const void *)data;
        if (c->id>=Memories || !t.block[c->id].bytes) return EINVAL;
        const struct block m=t.block[c->id];
        if (c->offset>m.bytes || c->size>m.bytes-c->offset) return EINVAL;
        uint8_t *at=(uint8_t *)m.va+c->offset;
        return c->write ? copyin((user_addr_t)c->data,at,c->size) : copyout(at,(user_addr_t)c->data,c->size);
    }
    case PONG_TEE_INVOKE: return invoke((struct pong_tee_invoke *)(void *)data);
    case PONG_TEE_WAIT: {
        struct pong_tee_call *c=(void *)data;
        const uint32_t ms=c->timeout_ms>60000 ? 60000 : c->timeout_ms;
        struct timespec limit={ms/1000,(long)(ms%1000)*1000000};
        lck_mtx_lock(&state);
        if (t.serve!=Asked && !t.dying && ms) error=msleep(&t.serve,&state,PCATCH,"pongteew",&limit);
        if (t.serve==Asked) {t.serve=Taken; c->listener=t.listener; c->op=t.op; error=0;}
        else if (!error || error==EWOULDBLOCK) error=ETIMEDOUT;
        lck_mtx_unlock(&state);
        return error;
    }
    case PONG_TEE_ANSWER:
        lck_mtx_lock(&state);
        if (t.serve!=Taken) error=ESRCH;
        else {t.answer=*(const int32_t *)(const void *)data; t.serve=Answered; wakeup(&t.answer);}
        lck_mtx_unlock(&state);
        return error;
    case PONG_TEE_SENSOR: {
        struct pong_tee_sensor *s=(void *)data;
        lck_mtx_lock(&calls);
        error=pong_tee_sensor(s->power!=0,s->reset_ms>1000 ? 1000 : s->reset_ms,&s->level);
        s->edges=0;
        lck_mtx_unlock(&calls);
        return error;
    }
    }
    return ENOTTY;
}
static const struct cdevsw door={
    .d_open=node_open, .d_close=node_close, .d_read=eno_rdwrt, .d_write=eno_rdwrt, .d_ioctl=node_ioctl, .d_stop=eno_stop, .d_reset=eno_reset,
    .d_select=eno_select, .d_mmap=eno_mmap, .d_strategy=eno_strat, .d_reserved_1=eno_getc, .d_reserved_2=eno_putc
};
/* While the kernel starts its devices. Later there is often no piece that large any more: on 31 December the start script came too late. */
void pong_tee_reserve(void)
{
    if (!t.pool && !pong_tee_memory(PoolBytes,&t.pool,&t.pool_pa)) {t.pool=NULL; printf("pong-tee: no %u MB in one piece\n",PoolBytes>>20);}
}
static int sysctl_pong_tee SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int on=node!=NULL,error=sysctl_handle_int(oidp,&on,0,req);
    if (error || !req->newptr) return error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (on!=1 || t.open) return EINVAL;
    if (node) return 0;
    pong_tee_reserve();                         // kept since the start, or a last try
    if (!t.pool) return ENOMEM;
    const int number=cdevsw_add(-1,&door);
    if (number<0) return ENXIO;
    node=devfs_make_node(makedev(number,0),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0600,"pongtee");
    if (!node) cdevsw_remove(number,&door);
    return node ? 0 : ENXIO;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_tee, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, sysctl_pong_tee, "I", "1: /dev/pongtee, the way into the secure world");
static int sysctl_pong_tee_status SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    char text[256]; unsigned blocks=0,held=0,objects=0;
    for (unsigned i=0;i<Memories;i++) {blocks+=t.block[i].bytes!=0; held+=t.block[i].held>0;}
    for (unsigned i=0;i<Remotes;i++) objects+=t.remote[i]!=0;
    snprintf(text,sizeof text,"open=%d broken=%d calls=%u callbacks=%u releases=%u last=%lld interrupted=%u busy=%u memory=%u held=%u leaks=%u objects=%u sensor=%x",
        t.open,t.broken,t.session.invokes,t.session.callbacks,t.session.releases,(long long)t.last,t.interrupts,t.busy,blocks,held,t.leaks,objects,pong_tee_sensor_seen);
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_tee_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_pong_tee_status, "A", "The way into the secure world");
