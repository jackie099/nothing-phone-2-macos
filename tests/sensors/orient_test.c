#include "../../phone/sensors/orient.h"
#include <assert.h>
#include <stdio.h>
static struct orient o;
static uint64_t t;
static bool touched;
static int hold(float x, float y, float z, int ms) {int last = -9, a; for (int i = 0; i < ms; i += 100) {t += 100; if (orient_feed(&o, x, y, z, t, touched, &a)) last = a;} return last;}
static void at(float degrees, float *x, float *y) {*x = -9.8f * sinf(degrees / 57.29578f); *y = 9.8f * cosf(degrees / 57.29578f);}
int main(void) {
    float x, y;
    o = (struct orient){.angle = -1, .candidate = -1};
    assert(hold(0, 9.8f, 0, 1000) == 0 && hold(0, 9.8f, 0, 5000) == -9);
    assert(hold(-9.8f, 0, 0, 500) == -9);                 // too short
    assert(hold(0, 9.8f, 0, 300) == -9 && hold(-9.8f, 0, 0, 500) == -9);     // and the wait starts over
    assert(hold(-9.8f, 0, 0, 1000) == 90);
    assert(hold(0, 0, 9.8f, 5000) == -9 && hold(0, 0, -9.8f, 5000) == -9);   // flat, face up and down
    assert(hold(0, -9.8f, 0, 5000) == -9);                // upside down is off
    assert(hold(9.8f, 0, 0, 1000) == 270);
    // Around the diagonal nothing changes, from either side.
    at(45, &x, &y); o.angle = 0; assert(hold(x, y, 0, 5000) == -9); o.angle = 90; assert(hold(x, y, 0, 5000) == -9);
    o.angle = 0; at(56, &x, &y); assert(hold(x, y, 0, 5000) == -9); at(62, &x, &y); assert(hold(x, y, 0, 5000) == 90);
    at(34, &x, &y); assert(hold(x, y, 0, 5000) == -9); at(28, &x, &y); assert(hold(x, y, 0, 5000) == 0);
    // Every angle maps to its nearest quarter or to none, all the way round, also when tilted back.
    for (int d = 0; d < 360; d++) {
        at((float)d, &x, &y); struct orient u = {.angle = -1, .upside_down = true};
        int near = ((d + 45) / 90 % 4) * 90, off = d % 90; off = off > 45 ? 90 - off : off;
        for (int tilt = 0; tilt < 3; tilt++) {
            float c = cosf(tilt * 0.4f), s = sinf(tilt * 0.4f); int got = orient_read(&u, x * c, y * c, 9.8f * s);
            if (off < 30) assert(got == near); else if (off > 30) assert(got == -1);
        }
        u.swapped = true; if (off < 30) assert(orient_read(&u, x, y, 0) == (near % 180 ? 360 - near : near));
    }
    assert(orient_read(&o, 0, 20, 0) == -1 && orient_read(&o, 0, 3, 0) == -1 && orient_read(&o, 0, 0, 0) == -1 && orient_read(&o, NAN, 9.8f, 0) == -1);
    // A shaking hand: alternating readings never add up to a change.
    o.angle = 0; for (int i = 0; i < 100; i++) assert(hold(-9.8f, 0, 0, 300) == -9 && hold(0, 9.8f, 0, 200) == -9);
    // Nothing turns under a finger. Once it is gone the turn comes at once, unless the phone is back as it was.
    o.angle = 0; touched = true; assert(hold(-9.8f, 0, 0, 5000) == -9); touched = false; assert(hold(-9.8f, 0, 0, 100) == 90);
    touched = true; assert(hold(0, 9.8f, 0, 5000) == -9 && hold(-9.8f, 0, 0, 200) == -9); touched = false; assert(hold(-9.8f, 0, 0, 5000) == -9);
    puts("PASS orientation");
}
