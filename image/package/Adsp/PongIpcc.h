/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The receiving side of the SoC's doorbells between processors (IPCC), for the links to the sound DSP and the sensor DSP. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {PongIpccAdsp,PongIpccSlpi,PongIpccPeers};
// The rest is for one worker per peer. Open once, when the link is up. Without the interrupt everything below still works, by polling.
void pong_ipcc_open(unsigned peer);
unsigned pong_ipcc_seen(unsigned peer);                 // before looking at the link and at the requests
// After it. found: the peer had sent something. poll: the rhythm without interrupts, in ms. nap: until the worker has to do something by
// itself, 0 for at once.
void pong_ipcc_rest(unsigned peer,unsigned seen,bool found,unsigned poll,unsigned nap);
// Anybody who has left work for the worker. Any context.
void pong_ipcc_ring(unsigned peer);
struct pong_ipcc_count {unsigned heard,naps,polls,late;bool trusted;};
void pong_ipcc_counts(unsigned peer,struct pong_ipcc_count *out);
#ifdef __cplusplus
}
#endif
