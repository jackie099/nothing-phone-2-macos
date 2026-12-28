// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongMicLink.c and PongMicSound.c with two real threads (and a third that starts and stops like Core Audio), under ThreadSanitizer.
// The worker answers, refuses, is late or drops out; the asker gives up at any moment. No answer may ever reach the wrong question.
#include "PongMicLink.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static struct mic_link l;
static PongMicPCM ring;
static int16_t memory[MIC_MEMORY/2];
static unsigned stop,answers,given,periods,rounds;
void mic_hw_fresh(const void *p,size_t n) {(void)p;(void)n;}
static void nap(unsigned us) {nanosleep(&(struct timespec){.tv_nsec=us*1000L},NULL);}
static unsigned dice(unsigned *s) {return *s=*s*1103515245u+12345u,*s>>16&0x7fff;}
static uint32_t answer(uint8_t *out,const GprPacket *q,uint32_t op,const uint32_t *body,uint32_t n)
{
    const GprPacket p={.src_domain=GPR_DOMAIN_ADSP,.dst_domain=GPR_DOMAIN_APPS,.src_port=q->dst_port,.dst_port=q->src_port,.token=q->token,.opcode=op};
    return gpr_encode(out,GPR_MAX_PACKET,&p,body,n);
}
static void *worker(void *unused)
{
    unsigned s=7;
    uint8_t in[GPR_MAX_PACKET],out[GPR_MAX_PACKET];
    uint64_t now=1000000000;
    (void)unused;
    mic_link_online(&l,true);
    while (!MIC_GET(stop)) {
        now+=2000000;
        const unsigned job=mic_link_job(&l);
        if (job) mic_link_did(&l,dice(&s)%8!=0);
        for (uint32_t n;(n=mic_link_next(&l,in));) {
            GprPacket q;
            if (dice(&s)%16==0) break;                  // no room, try again
            if (gpr_decode(in,n,&q)!=GprOk) abort();
            mic_link_sent(&l,true);
            if (q.opcode==AR_OP_READ) {
                const uint32_t *w=(const uint32_t *)(const void *)q.payload;
                const uint32_t body[6]={0,w[0],w[1],w[2],MIC_BYTES,0};
                const uint32_t k=answer(out,&q,AR_OP_READ_DONE,body,sizeof body);
                if (!mic_link_receive(&l,out,k,now)) abort();
                __atomic_fetch_add(&periods,1,__ATOMIC_RELAXED);
                if (dice(&s)%4==0) break;
            } else {
                if (dice(&s)%32==0) nap(300);
                const uint32_t body[2]={q.opcode,dice(&s)%8==0 ? q.token : 0};
                const uint32_t k=answer(out,&q,GPR_OP_BASIC_RESULT,body,sizeof body);
                if (!mic_link_receive(&l,out,k,now)) abort();
                if (!mic_link_receive(&l,out,k,now)) abort();   // twice does no harm
            }
        }
        __atomic_fetch_add(&rounds,1,__ATOMIC_RELEASE);
        nap(20);
    }
    return NULL;
}
static void *client(void *unused)
{
    unsigned s=99;
    (void)unused;
    while (!MIC_GET(stop)) {
        mic_sound_start(&l.sound,1000000000);
        nap(dice(&s)%900);
        mic_sound_stop(&l.sound);
        nap(dice(&s)%300);
    }
    return NULL;
}
int main(void)
{
    pthread_t a,b;
    unsigned s=1;
    uint8_t packet[GPR_MAX_PACKET];
    l.memory=memory;l.sound.ring=&ring;
    MIC_SET(l.sound.mode,MicRecord);
    pthread_create(&a,NULL,worker,NULL);pthread_create(&b,NULL,client,NULL);
    while (!MIC_GET(l.online)) nap(10);
    for (unsigned n=1;n<=20000;n++) {
        if (n%500==1) {
            mic_link_stop(&l);
            for (unsigned i=0;i<1000 && !mic_link_empty(&l);i++) nap(50);
            if (!mic_link_empty(&l) || l.fault || !mic_link_begin(&l)) {printf("FAILED flow, fault %u\n",l.fault);return 1;}
            mic_link_flow(&l,5);
        }
        const unsigned kind=n%7 ? MicPacket : n%14 ? MicAttach : MicDetach;
        const uint32_t token=MIC_TOKEN|n,size=kind==MicPacket ? ar_graph_command(packet,sizeof packet,MIC_PORT,token,AR_OP_GRAPH_START,AR_SG_MIC) : 0;
        if (!mic_link_ask(&l,kind,packet,size)) {puts("FAILED ask");return 1;}
        enum mic_result r;
        ArAnswer x={0};
        const unsigned patience=dice(&s)%64 ? 100000 : dice(&s)%3;
        for (unsigned t=0;;t++) {
            if (mic_link_ready(&l,&r,&x)) {
                answers++;
                // A refusal carries the token of its question.
                if (kind==MicPacket && (r==MicOk ? x.status!=0 : r!=MicRefused || x.status!=token || x.token!=token)) {puts("FAILED answer");return 1;}
                break;
            }
            if (t<patience) {nap(1);continue;}
            r=mic_link_give_up(&l);
            if (r==MicOk) continue;
            given++;
            if (r==MicUnsent) break;
            // On the phone this is the end until a reboot. Here the worker's answer is awaited and the link starts anew.
            if (mic_link_begin(&l)) {puts("FAILED: a lost answer was forgotten");return 1;}
            for (unsigned was=MIC_GET(rounds);MIC_GET(rounds)-was<2;) nap(20);      // one that began after the loss is over
            MIC_SET(l.state,MicIdle);
            break;
        }
    }
    MIC_SET(stop,1);
    pthread_join(a,NULL);pthread_join(b,NULL);
    printf("20000 questions, %u answers, %u given up, %u periods of sound, fault %u\n",answers,given,periods,l.fault);
    return l.fault || !given || !periods;
}
