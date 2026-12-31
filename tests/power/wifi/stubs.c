// SPDX-License-Identifier: BSD-2-Clause-Patent
/* What Join.inc takes from the rest of the driver, for the tests that do not look at it. */
unsigned nw_wifi_full_waits, nw_wifi_rx_errors;
__attribute__((weak)) unsigned nw_wifi_mgmt_rate(void) { return 0; }
__attribute__((weak)) void nw_wifi_stale_rate(int five) { (void)five; }
__attribute__((weak)) void nw_wifi_country(const u8 letters[2], int sure) { (void)letters; (void)sure; }
unsigned nw_wifi_yields[2];
__attribute__((weak)) void nw_wifi_awdl_yield(int join) { nw_wifi_yields[join]++; }
/* Sae.h: the CMAC of the driver over the AES of the tests. The sums of SAE are C++, and sae_test.c has the real ones: who has only this cannot join such a network. */
#include <stdint.h>
#include <stddef.h>
#include "nw_crypto.h"
#include "../Sae.h"
static void cmac_block(const void *aes, const uint8_t in[16], uint8_t out[16]) { nw_aes128_encrypt(aes, in, out); }
#include "../Cmac.inc"
int nw_aes_cmac(const uint8_t key[16], const uint8_t *head, size_t hn, const uint8_t *src, size_t n, uint8_t mac[16]) { uint32_t rk[44]; nw_aes128_expand(key, rk); cmac(rk, head, hn, src, n, mac); return 0; }
#define NONE __attribute__((weak))
NONE int nw_sae_begin(uint64_t *room, const uint8_t own[6], const uint8_t peer[6], const uint8_t *ssid, size_t n, const char *pass, size_t len, int h2e) { return 0; }
NONE unsigned nw_sae_commit(const uint64_t *room, uint8_t out[SaeFrame]) { return 0; }
NONE unsigned nw_sae_confirm(uint64_t *room, uint8_t out[SaeFrame]) { return 0; }
NONE int nw_sae_heard_commit(uint64_t *room, const uint8_t *frame, size_t n) { return SaeWrong; }
NONE int nw_sae_heard_confirm(uint64_t *room, const uint8_t *frame, size_t n) { return SaeWrong; }
NONE void nw_sae_pmk(const uint64_t *room, uint8_t pmk[32]) { }
NONE void nw_sae_ptk(const uint8_t pmk[32], const uint8_t ap[6], const uint8_t own[6], const uint8_t anonce[32], const uint8_t snonce[32], uint8_t ptk[48]) { }
