// 26C5035r WSDisplayRenderSpaceReferenceToScreenTransform. Normalized
// panel coordinates, clockwise in screen space with positive Y down.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>

typedef struct { unsigned x, y; } XY;

static inline XY panelToDesktop(unsigned angle, unsigned x, unsigned y) {
    switch (angle) {
        case 90:  return (XY){2411-y, x};
        case 180: return (XY){1079-x, 2411-y};
        case 270: return (XY){y, 1079-x};
        default:  return (XY){x, y};
    }
}

// Coordinates printed here are the last addressable pixels, not the
// exclusive endpoints of the unit square. No input is ever posted.
static inline bool checkCorners(const uint8_t *r, size_t length, unsigned angle,
                                unsigned w, unsigned h, bool verbose) {
    const char *names[] = {"TL","TR","BR","BL"};
    if (!r || length != 62 || r[0] != 3 || r[61] != 4 || angle%90 || angle>=360)
        return false;
    unsigned turn = angle/90;
    if (w != (turn%2 ? 1206u : 540u) || h != (turn%2 ? 540u : 1206u))
        return false;
    for (int j=25; j<61; j++) if (r[j]) return false;
    for (unsigned i=0; i<4; i++) {
        const uint8_t *p = r+1+6*i;
        unsigned x=p[2]+256u*p[3], y=p[4]+256u*p[5];
        if (p[0]!=3 || p[1]!=i+1 || x!=((i==1 || i==2)?1079u:0u) || y!=(i>1?2411u:0u))
            return false;
        XY q=panelToDesktop(angle,x,y);
        unsigned d=(i+turn)%4;
        if (q.x/2!=((d==1 || d==2)?w-1:0) || q.y/2!=(d>1?h-1:0)) return false;
        if (verbose) printf("panel %s (%u,%u) -> expected desktop %s (%u,%u)\n",
                            names[i],x,y,names[d],q.x/2,q.y/2);
    }
    return true;
}
