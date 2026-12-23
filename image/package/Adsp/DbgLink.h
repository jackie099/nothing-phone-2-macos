// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DbgJob.h"
namespace Bridge {static bool preroll();}
namespace DbgLink {
static DbgJob job;
static bool sent,overflow;
static void receive(const uint8_t *p,unsigned n){
    if(!sent || job.get()!=DbgJob::Running)return;
    GprPacket g={};
    if(n>512 || (n&3) || gpr_decode(p,n,&g)!=GprOk || g.size!=n || g.header_bytes!=24 ||
       g.src_domain!=GPR_DOMAIN_ADSP || g.dst_domain!=GPR_DOMAIN_APPS ||
       g.src_port!=job.in[3] || g.dst_port!=job.in[2] || g.token!=job.in[4])return;
    if(n/4>1024-job.used){overflow=true;return;}
    memcpy(job.out+job.used,p,n);
    job.used+=n/4;
}
static int collect(QcomGlinkChannel *c){
    if(!c || !environment())return ENXIO;
    if(c->open_sent==2)c->open_sent=0;
    uint64_t quiet=0;
    unsigned seen=0;
    while(job.get()==DbgJob::Running && ms()<job.until){
        if(!environment() || !pump() || (sent && !c->up))return EIO;
        if(!sent && c->up && ms()<job.until){
            int rc=qcom_glink_send(&link,c,job.in,job.n*4);
            if(!rc){
                sent=true;
                IOLog("pong-dbg: adsp_apps offset=%x old=na new=%x token=%x words=%u\n",
                      job.in[3],job.in[5],job.in[4],job.n);
            }else if(rc!=QcomGlinkAgain)return EIO;
        }
        if(overflow)return ENOSPC;
        if(job.used!=seen){seen=job.used;quiet=ms()+8;}
        if(seen && ms()>=quiet)return 0;
        IOSleep(1);
    }
    return job.used?0:ETIMEDOUT;
}
static void service(QcomGlinkChannel *c){
    if(!job.claim())return;
    sent=overflow=false;
    int rc=collect(c);
    sent=false;
    job.finish(rc);
}
}
