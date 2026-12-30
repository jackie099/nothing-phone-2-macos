#pragma once
/* AWDL between the worker (Worker.h, Awdl.cpp) and the Linux part (ath11k/Awdl.c). All of it on the worker's thread. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {
    AwdlGood, AwdlRefused, AwdlLost, AwdlUnknown,        /* received as: good frame, REO error, WBM error, RXDMA error */
    AwdlRaw, AwdlNative, AwdlDix, AwdlEther,             /* and in this form */
    AwdlVisits, AwdlVisitErrors, AwdlSent, AwdlSendErrors, AwdlNotAllowed, AwdlLate, AwdlHeld, AwdlYields,
    AwdlDevice, AwdlVisitFrequency,
    AwdlFirstCountry, AwdlCountry, AwdlHeardCountry, AwdlCountryScan, AwdlCountrySeen, /* letters at the start, now, and from the access points; state << 8 | on */
    AwdlNumbers
};
/* 1 when this start of the radio has not seen AWDL yet: events and settings have to be given to nw_wifi_awdl_*() again. */
int nw_wifi_awdl_begin(void);
void nw_wifi_awdl_turn(void);
/* Before the radio rests: the second interface goes, the settings stay. The next turn makes it again. */
void nw_wifi_awdl_rest(void);
void nw_wifi_awdl_end(void);
unsigned nw_wifi_awdl_wait(unsigned most);
void nw_wifi_awdl_numbers(uint32_t numbers[AwdlNumbers]);
/* Regulatory data: the country's letters, and whether this frequency may be sent on without waiting for others' beacons. */
void nw_wifi_awdl_country(char out[3]);
int nw_wifi_awdl_allowed(unsigned mhz);
/* The switch, kern.pong_awdl: 0 off, 1 on. Without Apple's daemon, for tests: 2 listens only, 3 sends as well. */
extern unsigned pong_awdl;
/* Nanoseconds of the clock that Heap.h's lx_now_ms counts. */
uint64_t PongWifiNs(void);
#ifdef __cplusplus
}
#endif
