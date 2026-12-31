// SPDX-License-Identifier: BSD-2-Clause-Patent
// A scan as macOS asks for it: Air.h reads it from the request, the station (scripts/pong_wifi_station.py) hands it to the radio.
#pragma once
struct nw_scan_want {
 unsigned names,channels;           // no channels: all of them
 uint8_t length[10],name[10][32];   // a hidden network answers only to its name; all others are asked in every scan
 uint32_t mhz[64];
};
#ifdef __cplusplus
extern "C" {
extern unsigned nw_wifi_first_mhz;  // the first scan after a start looks at this channel only, 0: at all
#endif
int nw_wifi_scan_want(const struct nw_scan_want *); // nw_wifi_scan(): every channel, one name or none
#ifdef __cplusplus
}
#endif
