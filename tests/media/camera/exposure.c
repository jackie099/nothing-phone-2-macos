/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The automatic exposure (phone/camera/auto.c) in front of a sensor as this phone's are: what is written after picture n is in the header of
 * n + 2 and in the light of n + 3. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "auto.h"

#define CHECK(yes, ...) do { if (!(yes)) { printf("FAIL line %d, %s: ", __LINE__, camera->word), printf(__VA_ARGS__), puts(""); exit(1); } } while (0)
enum { W = 512, H = 384, STRIDE = W / 4 * 5, GREY = 172 /* .18 * (1023 - 64) */ };
static const struct pong_camera *camera;
static struct pong_auto a;
static uint32_t asked[4][2], sequence, writes;
static uint8_t raw[STRIDE * H];
static float middle = 1;                                /* how much brighter the middle of the scene is */

static float noise(void) { return (rand() % 2001 - 1000) / 1000.f; }
static void put(uint32_t x, uint32_t y, float v)
{
    const uint32_t n = (uint32_t)lrintf(fminf(fmaxf(v, 0), 1023));
    uint8_t *const p = raw + y * STRIDE + x / 4 * 5;
    p[x % 4] = (uint8_t)(n >> 2), p[4] = (uint8_t)((p[4] & ~(3 << x % 4 * 2)) | (n & 3) << x % 4 * 2);
}
/* light: with a product of 1 the level of the picture above black. Returns the level it had. */
static float picture(float light, bool missed)
{
    const float level = light * asked[3][0] * asked[3][1], grain = sqrtf(asked[3][1] / 32.f);
    if (!missed) {
        for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
            const bool in = x > W * 3 / 8 && x < W * 5 / 8 && y > H * 3 / 8 && y < H * 5 / 8;
            put(x, y, 64 + level * (in ? middle : 1) + 2 * grain * noise());
        }
        const uint32_t was[2] = { a.exposure, a.gain };
        const bool set = pong_auto_frame(&a, raw, STRIDE, true, (struct pong_rect){ 0, 0, W, H }, sequence, asked[2][0], asked[2][1]);
        CHECK(set || (a.exposure == was[0] && a.gain == was[1]), "changed without a word");
        CHECK(a.exposure >= camera->exposure[0] && a.exposure <= camera->exposure[1] && a.gain >= camera->gain[0] && a.gain <= camera->gain[1], "%u lines, gain %u", a.exposure, a.gain);
        CHECK(a.exposure < camera->mains || a.exposure % camera->mains == 0 || (a.exposure == camera->exposure[1] && a.gain > camera->gain[1] / 4), "%u lines: bands of a lamp", a.exposure);
        writes += set;
    }
    sequence++;
    memmove(asked[1], asked[0], sizeof asked - sizeof asked[0]);
    asked[0][0] = a.exposure, asked[0][1] = a.gain;
    return level;
}
static void start(uint32_t from)
{
    pong_auto_start(&a, camera);
    sequence = from;
    for (int i = 0; i < 4; i++) asked[i][0] = a.exposure, asked[i][1] = a.gain;
}
static void change(float from, float to, int missing)
{
    for (int i = 0; i < 90; i++) picture(from, false);
    float last = 0, off = 0;
    int there = 0;
    for (int i = 0; i < 90; i++) {
        const float level = picture(to, missing && rand() % missing == 0);
        off = log2f(level / GREY);
        if (i) {
            const float step = log2f(level / last);
            CHECK(step < .39f && step > -.59f, "a jump of %.2f stops", step);
            CHECK((to > from ? off : -off) > -.15f, "went past it by %.2f stops", off);
        }
        last = level;
        if (!there && fabsf(off) < .15f) there = i;
    }
    CHECK(fabsf(off) < .12f, "ends %.2f stops off", off);
    CHECK(there && there < (missing ? 2 : 1) * (9 + 6 * fabsf(log2f(to / from))), "%d pictures for %.1f stops", there, log2f(to / from));
}

int main(void)
{
    for (int i = 0; i < PONG_CAMERAS; i++) {
        camera = &pong_cameras[i];
        memset(&a, 0, sizeof a);
        const float usual = (float)GREY / (2 * camera->mains * 4 * 32);    /* the light for which it starts right */

        /* A start in other light: right in a few pictures, and nobody sees the first ones. */
        for (float light = usual / 8; light < usual * 9; light *= 4) {
            memset(&a, 0, sizeof a), start((uint32_t)i * 1000);
            int n = 0;
            while (!a.ready) { picture(light, false); CHECK(++n < 9, "not ready after %d pictures, light %.2f", n, light / usual); }
            for (int k = 0; k < 6; k++) picture(light, false);
            const float off = log2f(light * asked[3][0] * asked[3][1] / GREY);
            const bool all = a.exposure == camera->exposure[1] && a.gain == camera->gain[1];
            CHECK(fabsf(off) < .15f || (all && off < 0), "%.2f stops off after the start, light %.2f", off, light / usual);
        }
        /* The light changes: every picture a little, never past the goal; also when some are missed. */
        for (int missing = 0; missing < 8; missing += 4) change(usual, usual * 6, missing), change(usual * 6, usual, missing), change(usual, usual / 3, missing), change(usual / 3, usual, missing);
        /* The same light: nothing is written. */
        for (int k = 0; k < 60; k++) picture(usual, false);
        writes = 0;
        for (int k = 0; k < 300; k++) picture(usual, false);
        CHECK(writes == 0, "%u changes in the same light", writes);
        /* Somebody else has written: ours come back. */
        for (int k = 0; k < 4; k++) asked[k][0] = 300, asked[k][1] = 40;
        const uint32_t mine[2] = { a.exposure, a.gain };
        for (int k = 0; k < 40; k++) { picture(usual, false); if (!writes) asked[0][0] = 300, asked[0][1] = 40; }
        CHECK(writes, "%u lines, gain %u stay", mine[0], mine[1]);
        for (int k = 0; k < 60; k++) picture(usual, false);
        CHECK(fabsf(log2f(usual * asked[3][0] * asked[3][1] / GREY)) < .12f, "wrong afterwards");
        /* Night and the sun: it ends at a limit and rests there. */
        for (int k = 0; k < 90; k++) picture(usual / 1e4f, false);
        CHECK(a.exposure == camera->exposure[1] && a.gain == camera->gain[1] && a.ready, "%u lines, gain %u in the dark", a.exposure, a.gain);
        for (int k = 0; k < 120; k++) picture(usual * 1e5f, false);
        CHECK(a.exposure == camera->exposure[0] && a.gain == camera->gain[0], "%u lines, gain %u in the sun", a.exposure, a.gain);
        /* A face in the middle counts more than the wall around it (without weights it would be 0.89). */
        for (int k = 0; k < 200; k++) picture(usual, false);
        const float without = a.want;
        middle = 3;
        for (int k = 0; k < 90; k++) picture(usual, false);
        CHECK(a.want < without / 1.18f, "%.2f of the light for a bright middle", a.want / without);
        middle = 1;
    }
    puts("right after a few pictures, small steps, never past the goal, still in the same light, whole flashes of lamps, limits, the middle");
}
