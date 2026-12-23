// SPDX-License-Identifier: BSD-2-Clause-Patent
// The query requests that may be sent while the disk is online (PongQuery.inc), kept apart from PmosGate.h: packetOK still refuses every
// query then. There are 15 of them, all about WriteBooster: twelve that read and, for three flags, set or clear. All have index 0 and
// selector 0. No other opcode has a form here, so nothing can write an attribute or a descriptor, resize a buffer or unmap.
#pragma once
#include "PmosGate.h"
namespace pmos {
struct Query { uint8_t opcode, idn; };
constexpr uint8_t readDescriptor=1, readAttribute=3, readFlag=5, setFlag=6, clearFlag=7;
// fWriteBoosterEn, fWriteBoosterBufferFlushEn, fWriteBoosterBufferFlushDuringHibernate. The device forgets all three at a reset.
constexpr uint8_t flagBooster=0x0e, flagFlush=0x0f, flagFlushAsleep=0x10;
inline bool queryChanges(Query q) { return q.opcode==setFlag || q.opcode==clearFlag; }
inline bool queryKnown(Query q) {
    if (q.opcode==readDescriptor) return !q.idn || q.idn==2 || q.idn==7; // device, unit (index 0 = LUN 0), geometry
    if (q.opcode==readAttribute) return q.idn>=0x1d && q.idn<=0x1f;       // available, life time, current size
    return (q.opcode==readFlag || queryChanges(q)) && q.idn>=flagBooster && q.idn<=flagFlushAsleep;
}
// The whole 32-byte request, unused bytes too, against the one that was meant. The query function (standard read or standard write)
// must agree with the opcode, and a request that changes a flag passes only while the switch runs.
inline __attribute__((noinline)) bool queryOK(const uint8_t *u,Query q,bool switching) {
    return u && queryKnown(q) && (switching || !queryChanges(q)) &&
           u[0]==0x16 && !u[1] && !u[2] && u[3]==1 && !u[4] && u[5]==(queryChanges(q) ? 0x81 : 1) && zeros(u+6,6) &&
           u[12]==q.opcode && u[13]==q.idn && zeros(u+14,5) && u[19]==(q.opcode==readDescriptor ? 255 : 0) && zeros(u+20,12);
}
}
