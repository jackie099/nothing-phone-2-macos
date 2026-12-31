// SPDX-License-Identifier: BSD-2-Clause-Patent
// What macOS shows about the link: ath11k/LinkCount.c fills it in, Air.h answers with it.
#pragma once
struct nw_link_now {
 unsigned kind;      // 0 802.11a, or b and g, 2 n, 3 ac, 4 ax
 unsigned width;     // MHz
 unsigned mcs,rate;  // of the last sent frame, 100 kbit/s, 0 before the first
};
#ifdef __cplusplus
extern "C"
#endif
void nw_wifi_link_now(struct nw_link_now *);
