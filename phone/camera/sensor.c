/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "sensor.h"
#include "auto.h"
#include "PongCamera.h"
#include <errno.h>
#include <fcntl.h>
#include <os/log.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef DEVICE  /* the test has its own */
#define DEVICE(call) call
#endif

enum { SENSOR_NS = 33333333 };  /* it always makes 30 a second */
/* While this file is there every start of a camera shows the plain pictures, without the noise reduction. */
#define PAUSE "/private/var/tmp/pong-camera-picture.pause"

struct sensor {
    const struct pong_camera *camera;
    struct pong_frame_source *instead;
    int fd, error;                       /* error: the other source runs, and why */
    enum pong_pixels pixels;
    uint32_t w, h, fps;
    struct pong_develop *develop;        /* made for the first frame: that one says how large they are */
    struct pong_size size;
    struct { struct cam_frame_header head; uint8_t data[RAW_MOST_STRIDE * RAW_MOST_HEIGHT]; } *frame;
    struct pong_auto see;                /* outlives the stream: the next one begins with the right exposure */
    uint64_t last_ns, due, number, offset;
    bool some;
    struct pong_sensor_info info;
};

static os_log_t logger(void)
{
    static os_log_t log;
    return log ? log : (log = os_log_create("org.unixnu.pong.camera", "sensor"));
}

static void leave(struct sensor *s)
{
    if (s->fd >= 0) DEVICE(close(s->fd));   /* the kernel stops the sensor */
    s->fd = -1;
    pong_develop_close(s->develop), s->develop = NULL;
    free(s->frame), s->frame = NULL;
}

/* From here on the pictures of the other source, numbered on. */
static int give_up(struct sensor *s, int error)
{
    leave(s);
    s->offset = s->number + s->some;
    const int e = s->instead->open(s->instead, s->pixels, s->w, s->h, s->fps);
    if (e) return e;
    s->error = s->info.error = error;
    os_log_error(logger(), "no pictures from the sensor: %{darwin.errno}d, %{public}s instead", error, s->instead->name);
    return 0;
}

static bool set(struct sensor *s)
{
    const uint32_t v[2] = { s->see.exposure, s->see.gain };
    return DEVICE(write(s->fd, v, sizeof v)) == sizeof v;
}

static int sensor_open(struct pong_frame_source *source, enum pong_pixels pixels, uint32_t w, uint32_t h, uint32_t fps)
{
    struct sensor *s = source->state;
    s->pixels = pixels, s->w = w, s->h = h, s->fps = fps ? fps : 30;
    s->error = 0, s->number = s->offset = s->last_ns = s->due = 0, s->some = false;
    s->info = (struct pong_sensor_info){ 0 };
    int error = (s->frame = malloc(sizeof *s->frame)) ? 0 : ENOMEM;
    if (!error && (s->fd = DEVICE(open(s->camera->node, O_RDWR | O_CLOEXEC))) < 0) error = errno;
    if (error == EBUSY) {
        leave(s);
        s->info.error = error;
        os_log(logger(), "%{public}s: a camera is in use", s->camera->word);
        return error;
    }
    if (error) return give_up(s, error);
    /* The sensor needs most of a second to start. These get there first, so the first picture has them. */
    pong_auto_start(&s->see, s->camera);
    return set(s) ? 0 : give_up(s, errno);
}

/* A frame that is what its header says, of our camera. The program does not know how large it has to be. */
static bool sound(const struct sensor *s, const struct cam_frame_header *h, ssize_t n)
{
    return n > (ssize_t)sizeof *h && h->magic == CAM_MAGIC && h->bytes == sizeof *h && h->sensor == s->camera->sensor && h->bayer <= 1 && h->height && h->height <= RAW_MOST_HEIGHT &&
        h->stride <= RAW_MOST_STRIDE && h->frame_bytes == h->stride * h->height && (size_t)n == sizeof *h + h->frame_bytes;
}
static int develop_for(struct sensor *s, const struct cam_frame_header *h)
{
    if (s->develop && s->size.width == h->width && s->size.height == h->height && s->size.stride == h->stride) return 0;
    pong_develop_close(s->develop), s->develop = NULL;
    s->size = (struct pong_size){ h->width, h->height, h->stride };
    const int error = pong_develop_open(&s->develop, s->size, s->pixels, s->w, s->h, s->camera->turn);
    if (!error && access(PAUSE, F_OK)) pong_develop_fine(s->develop);
    return error;
}

static double ms_since(uint64_t ns) { return (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - ns) / 1e6; }

static int sensor_next(struct pong_frame_source *source, struct pong_picture *to, struct pong_stamp *stamp, uint32_t timeout_ms)
{
    struct sensor *s = source->state;
    if (s->error) {
        const int e = s->instead->next(s->instead, to, stamp, timeout_ms);
        stamp->number += s->offset;
        return e;
    }
    /* Waits up to 100 ms in the kernel. It ends with an error when the sensor was stopped for good. */
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const ssize_t n = DEVICE(read(s->fd, s->frame, sizeof *s->frame));
    if (n < 0 && (errno == ETIMEDOUT || errno == EINTR)) return ETIMEDOUT;
    const struct cam_frame_header *h = &s->frame->head;
    int error = n < 0 ? errno : 0;
    if (!error) error = sound(s, h, n) ? develop_for(s, h) : EPROTO;
    if (error) return give_up(s, error) ? error : ETIMEDOUT;

    s->info.read_ms = ms_since(start);
    s->info.exposure = h->exposure, s->info.gain = h->gain;
    const bool plain = h->pattern != 0;
    if (!plain) {
        if (pong_auto_frame(&s->see, s->frame->data, h->stride, h->bayer, pong_develop_crop(s->develop), (uint32_t)h->sequence, h->exposure, h->gain)) set(s);
        s->info.red = s->see.red, s->info.blue = s->see.blue, s->info.ev = s->see.ev;
        if (!s->see.ready) return ETIMEDOUT;    /* nobody has to see how the exposure is found */
    }
    /* Fewer than 30 a second (15 or 10, no format has another rate): leave some out. */
    const uint64_t period = 1000000000 / s->fps;
    if (s->fps < 30) {
        if (h->ns + SENSOR_NS / 2 < s->due) return ETIMEDOUT;
        s->due = (s->due + period > h->ns ? s->due : h->ns) + period;
    }
    const uint64_t begin = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    s->info.fine = pong_develop(s->develop, &(struct pong_raw){ s->frame->data, h->bayer, plain, s->see.red ? s->see.red : 1, s->see.blue ? s->see.blue : 1, s->camera->black, s->camera->matrix, h->gain }, to);
    s->info.develop_ms = ms_since(begin);
    if (s->some) {
        const uint64_t steps = (h->ns - s->last_ns + period / 2) / period;
        s->number += steps ? steps : 1;
    }
    s->some = true, s->last_ns = h->ns;
    *stamp = (struct pong_stamp){ s->number, h->ns };
    return 0;
}

static void sensor_close(struct pong_frame_source *source)
{
    struct sensor *s = source->state;
    if (s->error) s->instead->close(s->instead);
    s->error = 0;
    leave(s);
}

struct pong_frame_source *pong_sensor_source(unsigned camera, struct pong_frame_source *instead)
{
    static struct sensor state[PONG_CAMERAS] = { [PONG_BACK] = { .fd = -1 }, [PONG_FRONT] = { .fd = -1 }, [PONG_MAIN] = { .fd = -1 } };
    static struct pong_frame_source source[PONG_CAMERAS] = { [PONG_BACK] = { "back sensor", &state[PONG_BACK], sensor_open, sensor_next, sensor_close },
                                                             [PONG_FRONT] = { "front sensor", &state[PONG_FRONT], sensor_open, sensor_next, sensor_close },
                                                             [PONG_MAIN] = { "main sensor", &state[PONG_MAIN], sensor_open, sensor_next, sensor_close } };
    state[camera].camera = &pong_cameras[camera];
    state[camera].instead = instead;
    return &source[camera];
}
struct pong_sensor_info pong_sensor_info(const struct pong_frame_source *source) { return ((const struct sensor *)source->state)->info; }
