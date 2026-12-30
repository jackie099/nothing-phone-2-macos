// SPDX-License-Identifier: BSD-2-Clause-Patent
// phone/camera/develop.c with and without OPDPicture.h: a room that does not exist, seen by a sensor with noise and broken pixels, against
// the picture that a perfect camera would have made. Room and sensor are after tests/camera_picture_host_test.cpp of
// https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release, pull request 453, (c) 2026, OPPO Pad Mini Native macOS Port contributors.
#include "develop.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#define CHECK(yes, ...) do { if (!(yes)) { printf("FAIL line %d: ", __LINE__), printf(__VA_ARGS__), puts(""); exit(1); } } while (0)
typedef std::vector<uint8_t> Bytes;

static int allocations_left = -1;       // -1: there is always memory
static bool spent() { return !allocations_left || (allocations_left > 0 && !--allocations_left); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return spent() ? nullptr : ::operator new(n); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return spent() ? nullptr : ::operator new[](n); }
void *operator new(size_t n, std::align_val_t a, const std::nothrow_t &) noexcept { return spent() ? nullptr : ::operator new(n, a); }

static uint64_t seed = 88172645463325252;
static uint32_t any() { return seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17, (uint32_t)(seed >> 32); }

// ---- The room, 640x480 as the sensor sees it. Its light is linear.
static const uint32_t W = 640, H = 480;
struct Light { double c[3]; };
static double bar = -1000;              // left side of a bright bar that moves through the lower part
static Light room(double x, double y)
{
    if (y >= 330 && x >= bar && x < bar + 60) return { 0.7, 0.6, 0.4 };
    if (x >= 210 && x < 610 && y >= 210 && y < 310) {                                                    // coloured cards on black
        const int i = (int)((x - 210) / 50), j = (int)((y - 210) / 50);
        if (fmod(x - 210, 50) < 6 || fmod(y - 210, 50) < 6) return { 0.03, 0.03, 0.03 };
        return { 0.1 + 0.05 * (i * 5 % 8), 0.12 + 0.05 * ((i * 3 + j * 4) % 8), 0.1 + 0.05 * ((i + j * 3) % 8) };
    }
    if (x >= 210 && x < 410 && y < 160) {                                                                // cloth
        const double v = 0.18 + 0.05 * sin(x * 1.05 + 0.4 * sin(y * 0.11)) * sin(y * 0.8) + 0.03 * sin((x + y) * 0.35);
        return { v * 1.2, v, v * 0.7 };
    }
    if (x >= 420 && x < 620 && y >= 20 && y < 200) { const double v = x - 470 - (y - 110) * 0.09 > 0 ? 0.55 : 0.10; return { v, v, v }; }
    if (x < 200 && y >= 180 && y < 310) {                                                                // print
        const double v = fmod(y, 9) < 5.5 && fmod(x * 1.3 + 3 * sin(y * 0.7), 5) < 2.2 ? 0.05 : 0.6;
        return { v, v, v * 0.95 };
    }
    const double v = 0.16 + 0.12 * x / W + 0.08 * y / H;                                                 // the wall
    return { v * 1.05, v, v * 0.92 };
}
static Light mean(double x, double y, double wide)
{
    Light s = {};
    for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) { const Light v = room(x + i * wide, y + j * wide); for (int k = 0; k < 3; k++) s.c[k] += v.c[k] / 9; }
    return s;
}

struct Picture { Bytes y, uv; };        // 420v
static Picture perfect()
{
    static double e[H][W][3];
    for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
        const Light v = mean(x + .5, y + .5, .33);
        for (int k = 0; k < 3; k++) e[y][x][k] = v.c[k] <= 0.0031308 ? 12.92 * v.c[k] : 1.055 * pow(v.c[k], 1 / 2.4) - 0.055;
    }
    Picture p = { Bytes(W * H), Bytes(W * H / 2) };
    for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) p.y[y * W + x] = (uint8_t)lround(16 + 219 * (0.2126 * e[y][x][0] + 0.7152 * e[y][x][1] + 0.0722 * e[y][x][2]));
    for (uint32_t y = 0; y < H; y += 2) for (uint32_t x = 0; x < W; x += 2) {
        double c[3];
        for (int k = 0; k < 3; k++) c[k] = (e[y][x][k] + e[y][x + 1][k] + e[y + 1][x][k] + e[y + 1][x + 1][k]) / 4;
        const double l = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        p.uv[y / 2 * W + x] = (uint8_t)lround(128 + 224 * (c[2] - l) / 1.8556), p.uv[y / 2 * W + x + 1] = (uint8_t)lround(128 + 224 * (c[0] - l) / 1.5748);
    }
    return p;
}

// ---- The sensor: no colour matrix, red and blue half as strong as green, black 64, one pixel in 3000 always bright or dark.
static const float kSame[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
struct Sensor { struct pong_size size; bool blue_first; double gain; };
static struct pong_raw raw_of(const Sensor &s, const Bytes &data) { return { data.data(), s.blue_first, false, 2, 2, 64, kSame, (uint32_t)(32 * s.gain) }; }
static std::vector<float> light_on(const Sensor &s)
{
    std::vector<float> v(s.size.width * s.size.height);
    const double step = (double)W / s.size.width;
    for (uint32_t y = 0; y < s.size.height; y++) for (uint32_t x = 0; x < s.size.width; x++) {
        const int k = (x ^ y) & 1 ? ((y & 1) == s.blue_first ? 0 : 2) : 1;
        v[y * s.size.width + x] = (float)(mean((x + .5) * step, (y + .5) * step, .47 * step).c[k] * (k == 1 ? 959 : 479.5));
    }
    return v;
}
static Bytes take(const Sensor &s, const std::vector<float> &light)
{
    static const std::vector<float> normal = [] { std::vector<float> t(1 << 16); for (float &v : t) v = (float)(sqrt(-2 * log(1 - any() / 4294967296.)) * cos(any() / 683565275.6)); return t; }();
    Bytes data(s.size.stride * s.size.height);
    for (uint32_t y = 0; y < s.size.height; y++) for (uint32_t x = 0; x < s.size.width; x++) {
        double v = light[y * s.size.width + x];
        v += normal[any() >> 16] * sqrt(v * s.gain / 4.5 + 0.25 * s.gain * s.gain);
        const uint32_t which = (x * 73856093u ^ y * 19349663u) * 0x5bd1e995u >> 8;
        if (which % 3000 == 0) v = which & 4096 ? 900 : 0;
        const uint32_t q = (uint32_t)lround(fmin(1023, fmax(0, v + 64)));
        uint8_t *const four = &data[y * s.size.stride + x / 4 * 5];
        four[x % 4] = (uint8_t)(q >> 2), four[4] = (uint8_t)(four[4] | (q & 3) << x % 4 * 2);
    }
    return data;
}

// ---- Pictures of a stream
struct Stream {
    struct pong_develop *d = nullptr;
    enum pong_pixels pixels;
    uint32_t w, h, turn;
    Stream(struct pong_size size, enum pong_pixels pixels_, uint32_t w_, uint32_t h_, uint32_t turn_, bool fine) : pixels(pixels_), w(w_), h(h_), turn(turn_)
    {
        CHECK(!pong_develop_open(&d, size, pixels, w, h, turn), "%ux%u does not open", w, h);
        if (fine) CHECK(pong_develop_fine(d), "%ux%u, turned by %u, stays as it was", w, h, turn);
    }
    Stream(const Stream &) = delete;
    ~Stream() { pong_develop_close(d); }
    // With room behind each line, which has to stay as it is.
    Bytes next(const struct pong_raw &raw)
    {
        const size_t wide = pixels == PONG_BGRA ? 4 * w : w, stride = wide + 48, lines = pixels == PONG_BGRA ? h : h + h / 2;
        Bytes b(stride * lines, 0xa5), out;
        const struct pong_picture to = { pixels, w, h, { b.data(), b.data() + stride * h }, { stride, stride } };
        pong_develop(d, &raw, &to);
        for (size_t y = 0; y < lines; y++) {
            for (size_t x = wide; x < stride; x++) CHECK(b[y * stride + x] == 0xa5, "%ux%u, turned by %u: something behind line %zu", w, h, turn, y);
            out.insert(out.end(), b.begin() + (ptrdiff_t)(y * stride), b.begin() + (ptrdiff_t)(y * stride + wide));
        }
        return out;
    }
    // 640x480 420v again as the sensor saw it
    Picture turned_back(const Bytes &b) const
    {
        Picture p = { Bytes(W * H), Bytes(W * H / 2) };
        for (uint32_t c = 1; c <= 2; c++) for (uint32_t y = 0; y < H / c; y++) for (uint32_t x = 0; x < W / c; x++) {
            const uint32_t X = turn == 0 ? x : turn == 90 ? H / c - 1 - y : turn == 180 ? W / c - 1 - x : y, Y = turn == 0 ? y : turn == 90 ? x : turn == 180 ? H / c - 1 - y : W / c - 1 - x;
            if (c == 1) p.y[y * W + x] = b[Y * w + X];
            else memcpy(&p.uv[y * W + 2 * x], &b[(h + Y) * w + 2 * X], 2);
        }
        return p;
    }
};

// ---- Numbers. Boxes are in pixels.
struct Box { uint32_t x, y, w, h; };
static const Box kAll = { 8, 8, W - 16, H - 16 };
static double db(const Bytes &a, const Bytes &b, Box k)
{
    double s = 0;
    for (uint32_t y = k.y; y < k.y + k.h; y++) for (uint32_t x = k.x; x < k.x + k.w; x++) s += pow((double)a[y * W + x] - b[y * W + x], 2);
    return 10 * log10(65025. * k.w * k.h / fmax(s, 1e-9));
}
static double colour_db(const Picture &a, const Picture &b) { return db(a.uv, b.uv, { 8, 4, W - 16, H / 2 - 8 }); }
static double noise(const Bytes &a)     // on the wall
{
    double sum = 0;
    for (uint32_t n = 0; n < 8; n++) {
        double s = 0, q = 0;
        for (uint32_t y = 32 + 16 * (n % 4); y < 48 + 16 * (n % 4); y++) for (uint32_t x = 24 + 20 * n; x < 40 + 20 * n; x++) s += a[y * W + x], q += a[y * W + x] * a[y * W + x];
        sum += sqrt(fmax(0, q / 256 - s / 256 * (s / 256))) / 8;
    }
    return sum;
}

static const Sensor kNear = { { 1024, 768, 1280 }, true, 4 }, kFar = { { 1600, 1200, 2016 }, false, 4 }, kFull = { { 2560, 1920, 3200 }, false, 4 };  // 1.6, 2.5 and 4 of its pixels to one

static void still()
{
    const Picture good = perfect();
    for (const Sensor &s : { kNear, kFar, kFull }) {
        const std::vector<float> light = light_on(s);
        std::vector<Bytes> raws;
        for (int i = 0; i < 8; i++) raws.push_back(take(s, light));
        for (uint32_t turn = 0; turn < 360; turn += 90) {
            const uint32_t w = turn % 180 ? H : W, h = turn % 180 ? W : H;
            Stream before(s.size, PONG_420V, w, h, turn, false), now(s.size, PONG_420V, w, h, turn, true), screen(s.size, PONG_BGRA, w, h, turn, true);
            const Picture old = before.turned_back(before.next(raw_of(s, raws[0]))), first = now.turned_back(now.next(raw_of(s, raws[0])));
            screen.next(raw_of(s, raws[0]));
            Bytes b, rgb;
            for (size_t i = 1; i < 8; i++) b = now.next(raw_of(s, raws[i])), rgb = screen.next(raw_of(s, raws[i]));
            const Picture last = now.turned_back(b);
            const double y[3] = { db(old.y, good.y, kAll), db(first.y, good.y, kAll), db(last.y, good.y, kAll) }, c[3] = { colour_db(old, good), colour_db(first, good), colour_db(last, good) };
            printf("%.1f pixels to one, turned by %3u: %.1f dB, colours %.1f, noise %.1f before; %.1f %.1f %.1f the first picture; %.1f %.1f %.1f the eighth\n", (double)s.size.width / W, turn,
                   y[0], c[0], noise(old.y), y[1], c[1], noise(first.y), y[2], c[2], noise(last.y));
            CHECK(y[1] > y[0] + 0.5 && c[1] > c[0] + 2, "the first picture is no better");
            CHECK(y[2] > y[0] + 1 && c[2] > c[0] + 4 && noise(last.y) < noise(old.y) / 2, "the eighth picture is no better");
            // BGRA is the same picture.
            for (uint32_t i = 0; i < w * h; i++) {
                const uint32_t at = w * h + i / w / 2 * w + i % w / 2 * 2;
                const double l = (b[i] - 16) / 219., u = (b[at] - 128) / 224., v = (b[at + 1] - 128) / 224., want[4] = { l + 1.8556 * u, l - 0.18733 * u - 0.46813 * v, l + 1.5748 * v, 1 };
                for (uint32_t k = 0; k < 4; k++) CHECK(fabs(rgb[4 * i + k] - 255 * fmin(1, fmax(0, want[k]))) < 1.5, "BGRA: pixel %u, byte %u is %u", i, k, rgb[4 * i + k]);
            }
        }
    }
}

static void moving()
{
    Stream before(kNear.size, PONG_420V, W, H, 0, false), now(kNear.size, PONG_420V, W, H, 0, true);
    Bytes a, b;
    for (int i = 0; i < 8; i++) {
        bar = 100 + 20 * i;
        const Bytes data = take(kNear, light_on(kNear));
        a = before.next(raw_of(kNear, data)), b = now.next(raw_of(kNear, data));
    }
    const Picture good = perfect(), old = before.turned_back(a), last = now.turned_back(b);
    const Box behind = { (uint32_t)bar - 20, 336, 16, 136 }, on = { (uint32_t)bar + 4, 336, 52, 136 };
    double left = 0;
    for (uint32_t y = behind.y; y < behind.y + behind.h; y++) for (uint32_t x = behind.x; x < behind.x + behind.w; x++) left += ((double)last.y[y * W + x] - good.y[y * W + x]) / (behind.w * behind.h);
    printf("a bar that moves by 20: %.1f dB on it and %.1f behind it before; %.1f and %.1f now, %+.2f brighter behind\n", db(old.y, good.y, on), db(old.y, good.y, behind), db(last.y, good.y, on), db(last.y, good.y, behind), left);
    CHECK(db(last.y, good.y, behind) > db(old.y, good.y, behind) && db(last.y, good.y, on) > db(old.y, good.y, on) && fabs(left) < 0.5, "the bar leaves a trail");
    bar = -1000;
}

struct Format { struct pong_size size; uint32_t w, h, turn; bool fine; };
static const Format kFormats[] = {
    { { 2032, 1536, 2544 }, 1280, 720, 90, true }, { { 3280, 2462, 4100 }, 1920, 1080, 90, true }, { { 4096, 3070, 5120 }, 1920, 1080, 270, true }, { { 4096, 3070, 5120 }, 1280, 720, 90, true },
    { { 4096, 3070, 5120 }, 1920, 1080, 0, true }, { { 2032, 1536, 2544 }, 640, 480, 90, true }, { { 2032, 1536, 2544 }, 640, 480, 180, true }, { { 64, 64, 80 }, 16, 16, 90, true }, { { 64, 64, 80 }, 64, 64, 0, true },
    { { 2032, 1536, 2544 }, 2032, 1536, 90, false }, { { 1024, 768, 1280 }, 500, 332, 0, false }, { { 1024, 768, 1280 }, 332, 504, 90, false } };

static uint64_t sum_of(uint64_t sum, const Bytes &b) { for (uint8_t v : b) sum = (sum ^ v) * 1099511628211; return sum; }

// Every size with the largest contrasts there are, white noise. The sanitizers watch. Without pong_develop_fine() the bytes are those of
// develop.c before there was one, on 30 December 2026.
static void sizes()
{
    uint64_t sum = 14695981039346656037u;
    unsigned n = 0;
    for (const Format &f : kFormats) for (const enum pong_pixels pixels : { PONG_420V, PONG_BGRA }) {
        Bytes data(f.size.stride * f.size.height);
        for (size_t i = 0; i + 4 <= data.size(); i += 4) { const uint32_t v = any(); memcpy(&data[i], &v, 4); }
        struct pong_raw raw = { data.data(), n % 2 == 0, false, 1.9f, 1.6f, 64, pong_cameras[n % 3].matrix, 128 };
        Stream old(f.size, pixels, f.w, f.h, f.turn, false), now(f.size, pixels, f.w, f.h, f.turn, false);
        const Bytes b = old.next(raw);
        sum = sum_of(sum, b), n++;
        CHECK(pong_develop_fine(now.d) == f.fine, "%ux%u, turned by %u", f.w, f.h, f.turn);
        for (int i = 0; i < 2; i++) CHECK((now.next(raw) != b) == f.fine, "%ux%u, turned by %u, picture %d", f.w, f.h, f.turn, i);
        raw.plain = true;               // a test pattern stays as it is
        CHECK(now.next(raw) == old.next(raw), "%ux%u: another test pattern", f.w, f.h);
    }
    printf("%u sizes, sum of the bytes without the new part %016llx\n", n, sum);
    CHECK(sum == 0x1a1f5153d188ec81, "other bytes than before");
}

static void no_memory()
{
    const Bytes data = take(kNear, light_on(kNear));
    Stream old(kNear.size, PONG_420V, W, H, 0, false);
    const Bytes b = old.next(raw_of(kNear, data));
    for (int fail = 1; fail <= 8; fail++) {     // the working memory; two pictures of three parts; nothing
        Stream now(kNear.size, PONG_420V, W, H, 0, false);
        allocations_left = fail;
        const bool fine = pong_develop_fine(now.d), same = now.next(raw_of(kNear, data)) == b;
        allocations_left = -1;
        CHECK(fine == (fail > 1) && same == (fail < 8), "allocation %d fails: %s", fail, same ? "the old picture" : "a new picture");
        CHECK((now.next(raw_of(kNear, data)) == b) == !fine, "after allocation %d has failed", fail);
    }
    puts("without memory the pictures stay as they were");
}

// Seven times the work only pays when there is much noise: on from 4x, off below 3x, and after a pause nothing of the pictures before is mixed in.
static void only_in_poor_light()
{
    const Bytes data = take(kNear, light_on(kNear));
    Sensor s = kNear;
    Stream old(s.size, PONG_420V, W, H, 0, false), now(s.size, PONG_420V, W, H, 0, false), fresh(s.size, PONG_420V, W, H, 0, false);
    CHECK(pong_develop_fine(now.d) && pong_develop_fine(fresh.d), "no memory");
    const Bytes plain = old.next(raw_of(s, data));
    const struct { double gain; bool better; } steps[] = { { 1, false }, { 3.9, false }, { 4, true }, { 3.1, true }, { 2.9, false }, { 3.9, false }, { 4, true } };
    Bytes last;
    for (const auto &step : steps) {
        s.gain = step.gain, last = now.next(raw_of(s, data));
        CHECK((last != plain) == step.better, "gain %.1f", step.gain);
    }
    for (const double gain : { 4., 4., 4., 1. }) s.gain = gain, now.next(raw_of(s, Bytes(data.size())));  // a black room
    s.gain = 4, last = now.next(raw_of(s, data));
    const Bytes want = fresh.next(raw_of(s, data));
    double off = 0;
    for (size_t i = 0; i < want.size(); i++) off += abs(last[i] - want[i]);
    CHECK(off / want.size() < 0.5, "%.2f steps of the room before the pause are left", off / want.size());
}

int main()
{
    sizes(), no_memory(), moving(), still(), only_in_poor_light();
    puts("a room with noise and broken pixels is better in all turns, no trail, any size, no memory, only in poor light; off is as before");
}
