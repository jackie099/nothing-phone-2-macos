// SPDX-License-Identifier: BSD-2-Clause-Patent
// Apple80211 transport on 26C5035r. Layout from UniXNU-sheng 358df514
// package/ShengEthernet.cpp. Pointers and padding are never trusted.
#pragma once
struct AirRequest {
    char name[16];
    int32_t type, value;
    uint32_t length, pad;
    uint64_t address;
};
constexpr uint32_t AirGet = 0xc02869c9, AirSet = 0x802869c8, AirMax = 0x3c00;
struct AirFrame {
    uint32_t op, sent;
    uint8_t data[AirMax];
    AirRequest request;
};
static_assert(sizeof(AirFrame)==0x3c30 && __builtin_offsetof(AirFrame,request)==0x3c08);
static_assert(sizeof(AirRequest)==40 && __builtin_offsetof(AirRequest,address)==32);
extern "C" int pong_air_dispatch(bool, int32_t, int32_t *, uint32_t *, uint8_t *, unsigned *);
static int airFrame(AirFrame &f, uint32_t room, unsigned *cursor, uint32_t &written)
{
    written = 0;
    bool set = f.op == AirSet;
    auto &q = f.request;
    if ((!set && f.op != AirGet) || f.sent > AirMax || q.length > AirMax) return EINVAL;
    if (set) {
        if (q.length && q.length != f.sent) return EINVAL;
        q.length = f.sent;
    } else {
        if (!q.length) q.length = f.sent ? f.sent : room > 4 ? room : 0;
        if (q.length > room || q.length > AirMax || room < 1) return EINVAL;
        memset(f.data, 0, AirMax);
    }
    const unsigned capacity = q.length;
    int e = pong_air_dispatch(set,q.type,&q.value,&q.length,f.data,cursor);
    if (e || set) return e;
    if (q.length > capacity) return EOVERFLOW;
    written = q.length;
    if (!written) {
        if (room < 4) return EINVAL;
        memcpy(f.data,&q.value,4);
        written = 4;
    }
    return 0;
}
