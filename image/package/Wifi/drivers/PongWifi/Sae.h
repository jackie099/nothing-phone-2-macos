// SPDX-License-Identifier: BSD-2-Clause-Patent
// WPA3-Personal (SAE, group 19) for the station (ath11k/Sae.inc), which is C. The sums are those of the OPPO Pad Mini port, Opd2515Sae.h.
// room is one exchange with one access point. It holds secrets: whoever has it wipes it.
#pragma once
enum { SaeWords = 72, SaeFrame = 200 };
enum { SaeIgnored, SaeToken, SaeCommitted, SaeConfirmed, SaeWrong };
#ifdef __cplusplus
extern "C" {
#endif
int nw_sae_begin(uint64_t *room, const uint8_t own[6], const uint8_t peer[6], const uint8_t *ssid, size_t, const char *pass, size_t, int h2e);   // 0: not possible
// Whole authentication frames, header included. Returns the length. Each confirm says a higher number than the one before.
unsigned nw_sae_commit(const uint64_t *room, uint8_t out[SaeFrame]);
unsigned nw_sae_confirm(uint64_t *room, uint8_t out[SaeFrame]);
int nw_sae_heard_commit(uint64_t *room, const uint8_t *frame, size_t);    // SaeToken: the commit has to go out again; SaeCommitted: now the confirm
int nw_sae_heard_confirm(uint64_t *room, const uint8_t *frame, size_t);   // SaeConfirmed: the other side knows the password
void nw_sae_pmk(const uint64_t *room, uint8_t pmk[32]);
void nw_sae_ptk(const uint8_t pmk[32], const uint8_t ap[6], const uint8_t own[6], const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48]);
int nw_aes_cmac(const uint8_t key[16], const uint8_t *head, size_t, const uint8_t *, size_t, uint8_t mac[16]);   // Crypto.c, over both pieces; 0: done
#ifdef __cplusplus
}
#endif
