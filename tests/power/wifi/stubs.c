// SPDX-License-Identifier: BSD-2-Clause-Patent
/* What Join.inc takes from the rest of the driver, for the tests that do not look at it. */
unsigned nw_wifi_full_waits, nw_wifi_rx_errors;
__attribute__((weak)) unsigned nw_wifi_mgmt_rate(void) { return 0; }
__attribute__((weak)) void nw_wifi_stale_rate(int five) { (void)five; }
__attribute__((weak)) void nw_wifi_country(const u8 letters[2], int sure) { (void)letters; (void)sure; }
unsigned nw_wifi_yields[2];
__attribute__((weak)) void nw_wifi_awdl_yield(int join) { nw_wifi_yields[join]++; }
