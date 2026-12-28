// SPDX-License-Identifier: BSD-2-Clause-Patent
// For the model of the speaker and the microphone: what Adsp.cpp and PongIpcc.c give to Audio.h, in the model's virtual time.
// "bell": the sleep ends when the DSP has an answer ready, at the limit at the latest. "poll": the old rhythm, no doorbell.
#include <cstdlib>
static bool withBell=!getenv("LOOK")||string(getenv("LOOK"))=="bell";
static unsigned rings,naps;
static bool rungNow;
static bool dspRings();
enum {PongIpccAdsp};
struct pong_ipcc_count {unsigned heard,naps,polls,late;bool trusted;};
static void pong_ipcc_ring(unsigned){++rings;rungNow=true;}
static void pong_ipcc_counts(unsigned,pong_ipcc_count *c){*c={};}
static void knock(){pong_ipcc_ring(PongIpccAdsp);}
static void restFor(unsigned poll,unsigned nap){
    if(!withBell){IOSleep(poll);return;}
    if(nap&&qcom_glink_rx_avail(&link.rx))nap=1;
    ++naps;
    const uint64_t until=ticks+nap*1000;
    while(ticks<until&&!rungNow&&!dspRings())IODelay(until-ticks<100?unsigned(until-ticks):100);
    rungNow=false;
}
struct Look {
    void rest(unsigned poll,unsigned nap) const {restFor(poll,nap);}
};
