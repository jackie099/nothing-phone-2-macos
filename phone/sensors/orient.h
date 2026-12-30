// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which way up the phone is, as an angle for pong-rotate. Android axes, m/s^2, at rest the reading points up:
// +y is the top edge, +x the right edge. pong-rotate 90 is the picture for the top edge on the right.
// A new angle has to hold for a while, be clearly nearer than the old one, and come from a phone that is neither
// flat nor being shaken. Everything between keeps the current angle.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
struct orient {
    int angle;                         // what the desktop shows, -1 while unknown
    int candidate;
    uint64_t since;                    // of the candidate
    bool upside_down, swapped;         // allow 180; exchange 90 and 270
};
enum {ORIENT_HOLD_MS = 600, ORIENT_LIFTED_MS = 150};
// The nearest quarter turn, or -1 when the reading does not name one.
static inline int orient_read(const struct orient *o, float x, float y, float z)
{
    const float g = 9.81f, total = sqrtf(x * x + y * y + z * z), plane = sqrtf(x * x + y * y);
    if (!(total > 0.75f * g && total < 1.25f * g)) return -1;      // moving, or not a number
    if (plane < 0.5f * total) return -1;                            // within 30 degrees of flat
    float turn = atan2f(-x, y) * 57.29578f;                         // 0 upright, 90 with the top on the right
    if (turn < 0) turn += 360;
    const int quarter = ((int)(turn / 90 + 0.5f) % 4) * 90;
    float off = fabsf(turn - (float)quarter);
    if (off > 180) off = 360 - off;
    if (off > 30) return -1;                                        // 15 degrees short of the diagonal
    if (quarter == 180 && !o->upside_down) return -1;
    return o->swapped && quarter % 180 ? 360 - quarter : quarter;
}
// Feed every sample. True once per change: turn the desktop to *angle. Not while a finger is on the screen: turning in the middle of a drag
// leaves what is dragged behind on the desktop (OPPO #441). If the phone is turned back before the finger lifts, nothing happens at all.
static inline bool orient_feed(struct orient *o, float x, float y, float z, uint64_t now, bool touched, int *angle)
{
    const int seen = orient_read(o, x, y, z);
    if (seen < 0 || seen == o->angle) {o->candidate = -1; return false;}
    if (seen != o->candidate) {o->candidate = seen; o->since = now; return false;}
    if (now - o->since < ORIENT_HOLD_MS || touched) return false;
    o->candidate = -1;
    o->angle = *angle = seen;
    return true;
}
