// SPDX-License-Identifier: BSD-2-Clause-Patent
// What this processor asks of the power controller (RPMh) while the phone sleeps, and what it asks for again on the way out. The controller keeps a
// "sleep" and a "wake" set for us: it applies the first when the last core is off and the second before that core runs again (Linux: rpmh-rsc.c,
// tcs.h, bcm-voter.c). After OPPO-Pad-Mini-macOS-Release Opd2515SleepVotes.h. Tables and register order only, tests/power/sleep/votes.c runs them.
//
// Whether a set was sent shows nowhere in its slot (tried on the phone: a node nobody uses kept the vote of the wake set, all status words stayed 0).
// It is sent whenever kern.pong_dsp_sleep counts another sleep of the processor: with every core off and the state asked for by us (OSI).
// Only what we hold at that moment is given up, and the wake set asks for exactly that again: a vote nobody has cast stays uncast.
#ifndef PONG_SLEEP_VOTES_H
#define PONG_SLEEP_VOTES_H
#include <stdbool.h>
#include <stdint.h>

// Parts, for kern.pong_sleep_votes. The rails must not go before the flash controller is parked, those of the display not before its registers are stored:
// PongSleep.cpp says each time which may.
enum {PongVotesBuses=1, PongVotesRails=2, PongVotesDisplay=4, PongVotesParts=8};
enum {PongVoteNames=28,PongVotesEach=16,PongVoteSets=2};
#define PONG_BUS_COMMIT 0x40000000u
#define PONG_BUS_VALID 0x20000000u
static const struct pong_vote_name {char name[9]; uint8_t part;} pong_vote_names[PongVoteNames]={   // the buses first, as Linux flushes them
    {"MC0",1},{"SH0",1},{"SH1",1},{"SN0",1},{"SN1",1},{"SN2",1},{"SN3",1},{"SN4",1},{"SN7",1},{"MM1",1},{"CN0",1},{"CE0",1},{"QUP0",1},{"QUP1",1},{"QUP2",1},
    {"CO0",1},{"ACV",1},{"MM0",4},{"mmcx.lvl",4},{"xo.lvl",2},{"mx.lvl",2},{"mxc.lvl",2},{"cx.lvl",2},
    {"ebi.lvl",0},{"lcx.lvl",0},{"lmx.lvl",0},{"gfx.lvl",0},{"mss.lvl",0}};   // 0: only shown

struct pong_vote {uint32_t address,sleep,wake;};
struct pong_votes {struct pong_vote v[PongVotesEach*PongVoteSets]; unsigned count;};

static inline bool pong_vote_is_bus(uint32_t address) {return address>>16==5;}   // cmd-db: 3 a rail, 5 a bus node
/* held: what the controller says we ask for. False: that is no vote, so nothing is written at all. */
_Static_assert(PongVoteNames<=PongVotesEach*PongVoteSets,"room");
static inline bool pong_votes_plan(struct pong_votes *t,const uint32_t address[PongVoteNames],const uint32_t held[PongVoteNames],unsigned parts)
{
    t->count=0;
    for (unsigned i=0;i<PongVoteNames;i++) {
        const uint32_t v=held[i];
        const bool bus=pong_vote_is_bus(address[i]);
        if (!(pong_vote_names[i].part&parts) || !v) continue;
        if (bus ? !(v&PONG_BUS_VALID) || v&~(PONG_BUS_VALID|0xfffffffu) : v>15) {t->count=0; return false;}
        t->v[t->count++]=(struct pong_vote){address[i],bus?PONG_BUS_COMMIT:0,bus?v|PONG_BUS_COMMIT:v};
    }
    return true;
}

/* The apps processor's voting block (DRV2, version 2.7): slots 0 to 2 send at once, 3 and 4 are the sleep set, 5 and 6 the wake set. */
enum {PongSetsFirst=0xd00,PongSetsStride=0x2a0,PongSetsCommand=20,PongSetsSleep=3,PongSetsWake=5};
enum {PongSetWait=0x10,PongSetIdle=0x18,PongSetEnable=0x1c,PongSetMessage=0x30,PongSetAddress=0x34,PongSetData=0x38};
enum {PongVoteWrite=8|1<<16,PongVoteAnswer=1<<8};   // CMD_MSGID_LEN, _WRITE, _RESP_REQ
static inline uint32_t pong_set(unsigned set,unsigned reg) {return PongSetsFirst+PongSetsStride*set+reg;}
static inline uint32_t pong_set_command(unsigned set,unsigned n,unsigned reg) {return pong_set(set,reg)+PongSetsCommand*n;}

uint32_t pong_set_load(uint32_t at);
void pong_set_store(uint32_t at,uint32_t value);

static inline void pong_votes_off(void)
{
    for (unsigned set=PongSetsSleep;set<PongSetsWake+PongVoteSets;set++) pong_set_store(pong_set(set,PongSetEnable),0);
}
/* How many were written. Negative: nothing will be sent. -16 a request of ours is still under way, -5 the words do not read back. The enables come
 * last, so that no half-written set can be applied. */
static inline int pong_votes_write(const struct pong_votes *t)
{
    if (!t->count) return 0;
    for (unsigned set=0;set<PongSetsSleep;set++)
        if (pong_set_load(pong_set(set,PongSetEnable)) && !(pong_set_load(pong_set(set,PongSetIdle))&1)) return -16;
    pong_votes_off();
    for (unsigned set=PongSetsSleep;set<PongSetsWake+PongVoteSets;set++) pong_set_store(pong_set(set,PongSetWait),0);
    for (unsigned check=0;check<2;check++)
        for (unsigned i=0;i<t->count;i++) for (unsigned wake=0;wake<2;wake++) {
            const unsigned set=(wake?PongSetsWake:PongSetsSleep)+i/PongVotesEach,n=i%PongVotesEach;
            const uint32_t at[3]={pong_set_command(set,n,PongSetMessage),pong_set_command(set,n,PongSetAddress),pong_set_command(set,n,PongSetData)};
            const uint32_t word[3]={PongVoteWrite|(wake?PongVoteAnswer:0),t->v[i].address,wake?t->v[i].wake:t->v[i].sleep};
            for (unsigned k=0;k<3;k++) {
                if (!check) pong_set_store(at[k],word[k]);
                else if (pong_set_load(at[k])!=word[k]) return -5;
            }
        }
    for (unsigned s=0;s<PongVoteSets;s++) {
        const unsigned have=t->count>PongVotesEach*s?t->count-PongVotesEach*s:0;
        const uint32_t mask=have>=PongVotesEach?0xffff:(1u<<have)-1;
        // Every wake command has to be done before the next one and before the processor runs. Without this OPPO's port read registers behind the
        // configuration bus while that was still off, which resets the chip.
        pong_set_store(pong_set(PongSetsWake+s,PongSetWait),mask);
        pong_set_store(pong_set(PongSetsSleep+s,PongSetEnable),mask);
        pong_set_store(pong_set(PongSetsWake+s,PongSetEnable),mask);
    }
    return (int)t->count;
}
#endif
