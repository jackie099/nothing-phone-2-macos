/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A worker that sleeps until something happens instead of looking a thousand times a second. One waiter, any number of ringers.
 *
 * The waiter does, in this order:
 *     seen = pong_bell_seen(b);  look at the rings, the registers, the requests;  pong_bell_rest(b,seen,ms);
 * and a ringer:
 *     make the work visible;  pong_bell_ring(b);
 * Nothing gets lost: a ring before `seen` is followed by the look, a ring after it changes `rung`, and rest() compares again once it is
 * on the wait queue. ring() goes through the same queue's lock, so one of the two sees the other. The time limit is a safety net.
 *
 * An interrupt is trusted only as long as it earns it. pong_bell_nap() gets told whether a look has found something from the other
 * side, and compares that with the interrupts so far: eight finds that an interrupt had announced, and the worker may sleep long. One
 * find that nobody had announced, and it goes back to its old rhythm until there are eight again. Sixteen of those, and it stays there.
 * A thousand announced finds make up for one of them, so that a hiccup a day does not add up. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef KERNEL
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#endif

enum {PongBellProof=8,PongBellTooLate=16,PongBellGraceMs=3,PongBellForgive=1000};
struct pong_bell {
    unsigned rung;                      // a reason to look, by anybody
    unsigned heard;                     // interrupts alone
    // The waiter writes these. Others only read them, for the status texts.
    unsigned start,known;               // `heard` when this look began, and when the last one did
    unsigned trust,late,good;           // announced finds in a row, up to Proof; finds that nobody announced; announced ones since then
    unsigned naps,polls;                // sleeps with and without trust
    bool open;                          // a find whose interrupt may still be on its way,
    uint64_t since;                     // from this time on
};

static inline unsigned pong_bell_seen(struct pong_bell *b)
{
    const unsigned rung=__atomic_load_n(&b->rung,__ATOMIC_ACQUIRE);
    b->start=__atomic_load_n(&b->heard,__ATOMIC_ACQUIRE);
    return rung;
}
static inline bool pong_bell_trusted(const struct pong_bell *b) {return b->trust>=PongBellProof && b->late<PongBellTooLate;}
static inline void pong_bell_distrust(struct pong_bell *b) {b->trust=0;b->open=false;}

// How long to sleep at most, after a look. `poll` is the old rhythm, `nap` the time until the worker has something to do by itself.
// *lost becomes true when an interrupt is missing.
static inline unsigned pong_bell_nap(struct pong_bell *b,bool found,uint64_t now,unsigned poll,unsigned nap,bool *lost)
{
    const unsigned heard=__atomic_load_n(&b->heard,__ATOMIC_ACQUIRE);
    // The interrupt for something comes after it. If the last look has not found it, it is newer than the start of that look, and so is
    // its interrupt. To compare with the end of that look would miss one that came between the look and the nap.
    const bool news=heard!=b->known;
    if (b->open) {
        if (news) b->open=false;        // it was only a moment behind
        else if (now-b->since>=PongBellGraceMs) {
            pong_bell_distrust(b);
            b->late++;
            b->good=0;
            *lost=true;
        }
    }
    if (found) {
        if (news) {
            if (b->trust<PongBellProof) b->trust++;
            if (++b->good>=PongBellForgive) {
                b->good=0;
                if (b->late && b->late<PongBellTooLate) b->late--;
            }
        }
        else if (!b->open) {b->open=true;b->since=now;}
    }
    b->known=b->start;
    if (!pong_bell_trusted(b)) {b->polls++;return poll;}
    if (nap) b->naps++;
    return b->open && nap>PongBellGraceMs ? PongBellGraceMs : nap;
}

#ifdef KERNEL
// From any context that may wake a thread, interrupts included.
static inline void pong_bell_ring(struct pong_bell *b)
{
    __atomic_fetch_add(&b->rung,1u,__ATOMIC_SEQ_CST);
    thread_wakeup((event_t)&b->rung);
}
static inline void pong_bell_rest(struct pong_bell *b,unsigned seen,unsigned ms)
{
    if (!ms) return;
    // Up to an eighth later, so that this timer can share a wake-up with others.
    assert_wait_timeout_with_leeway((event_t)&b->rung,THREAD_UNINT,TIMEOUT_URGENCY_SYS_NORMAL,ms,ms/8,NSEC_PER_MSEC);
    if (__atomic_load_n(&b->rung,__ATOMIC_SEQ_CST)!=seen) clear_wait(current_thread(),THREAD_AWAKENED);
    thread_block(THREAD_CONTINUE_NULL);
}
#endif
