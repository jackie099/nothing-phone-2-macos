// SPDX-License-Identifier: BSD-2-Clause-Patent
// The sensor core. QRTR (net/qrtr) carries QMI service 400, whose one request and two indications wrap protobuf
// messages: a request names a sensor by its 128-bit id, an answer carries events from it.
#include "sensord.h"
#include <stdio.h>
#include <stdlib.h>

enum {DATA = 1, HELLO, BYE, NEW_SERVER, DEL_SERVER, DEL_CLIENT, RESUME_TX};
enum {US = 1, EVERY_NODE = 0xffffffff, CONTROL = 0xfffffffe, SSC_SERVICE = 400};
enum {QMI_CONTROL = 0x20, QMI_SMALL = 0x21, QMI_LARGE = 0x22};
enum {DISABLE = 10, GET_ATTRIBUTES = 1, ATTRIBUTES = 128, ERROR_EVENT = 129, LOOKUP = 512, LOOKUP_ANSWER = 768,
      STREAM = 513, ON_CHANGE = 514, CONFIGURED = 768, PROXIMITY_EVENT = 769, SENSOR_EVENT = 1025};
#define LOOKUP_ID 0xababababababababull

struct uid {uint64_t low, high;};
struct sensor {
    struct uid id;
    char name[24], vendor[20], type[28];
    float rate[8];
    uint8_t rates, available, on_change, known, asked;
};
// The three streams the desktop can use. on: the request the sensor core has acknowledged by answering.
struct stream {
    const char *type;
    unsigned modes;
    float rate;
    struct sample *sample;
    struct sensor s;
    uint8_t found, asked;
    bool wanted, on;
    uint64_t next;
    unsigned tries;
};
struct sample ssc_accel, ssc_light, ssc_near, ssc_colour;
void (*ssc_on_accel)(void);
static struct stream streams[] = {
    {.type = "accel", .modes = MODE_ACCEL | MODE_ROTATE, .rate = 10, .sample = &ssc_accel},
    {.type = "ambient_light", .modes = MODE_LIGHT | MODE_BRIGHT, .rate = 5, .sample = &ssc_light},
    {.type = "proximity", .modes = MODE_NEAR, .rate = 5, .sample = &ssc_near},
    {.type = "rgb", .modes = MODE_LIGHT | MODE_BRIGHT, .rate = 5, .sample = &ssc_colour},
};
#define STREAMS (sizeof streams / sizeof *streams)
#define MAX_SENSORS 192
static struct sensor sensors[MAX_SENSORS];
static unsigned sensor_count, sensor_done;
static bool listed, registry;
static uint32_t our_port, dsp_node = EVERY_NODE, ssc_node, ssc_port, saved_node, saved_port;
static uint64_t started, next_lookup, next_attribute;
static uint16_t transaction;
static unsigned servers, requests, answers, refusals, events, errors;

// --- protobuf, the few shapes needed ---
struct out {uint8_t b[256]; size_t n; bool full;};
static void byte(struct out *o, uint8_t v) {if (o->n < sizeof o->b) o->b[o->n++] = v; else o->full = true;}
static void varint(struct out *o, uint64_t v) {while (v > 127) byte(o, (uint8_t)v | 128), v >>= 7; byte(o, (uint8_t)v);}
static void fixed(struct out *o, unsigned field, const void *p, unsigned size)
{
    byte(o, (uint8_t)(field << 3 | (size == 8 ? 1 : 5)));
    for (unsigned i = 0; i < size; i++) byte(o, ((const uint8_t *)p)[i]);
}
static void number(struct out *o, unsigned field, uint64_t v) {byte(o, (uint8_t)(field << 3)); varint(o, v);}
static void block(struct out *o, unsigned field, const void *p, size_t n)
{
    byte(o, (uint8_t)(field << 3 | 2));
    varint(o, n);
    for (size_t i = 0; i < n; i++) byte(o, ((const uint8_t *)p)[i]);
}
struct in {const uint8_t *p, *end;};
struct item {unsigned field, wire; uint64_t v; struct in sub;};
static bool read_varint(struct in *i, uint64_t *v)
{
    *v = 0;
    for (unsigned shift = 0; i->p < i->end && shift < 64; shift += 7) {
        const uint8_t b = *i->p++;
        *v |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) return true;
    }
    return false;
}
static bool next(struct in *i, struct item *t)
{
    uint64_t key, n;
    if (i->p >= i->end || !read_varint(i, &key) || !(key >> 3)) return false;
    *t = (struct item){.field = (unsigned)(key >> 3), .wire = key & 7};
    const size_t left = (size_t)(i->end - i->p);
    switch (t->wire) {
    case 0: return read_varint(i, &t->v);
    case 1: if (left < 8) return false; t->v = get64(i->p); i->p += 8; return true;
    case 5: if (left < 4) return false; t->v = get32(i->p); i->p += 4; return true;
    case 2:
        if (!read_varint(i, &n) || n > (size_t)(i->end - i->p)) return false;
        t->sub = (struct in){i->p, i->p + n};
        i->p += n;
        return true;
    }
    return false;
}
static float as_float(uint64_t v) {float f; const uint32_t u = (uint32_t)v; memcpy(&f, &u, 4); return f;}
static void copy_text(char *to, size_t size, struct in s)
{
    size_t n = 0;
    for (; s.p < s.end && *s.p && n + 1 < size; s.p++) to[n++] = *s.p > 32 && *s.p < 127 ? (char)*s.p : '_';
    to[n] = 0;
}

// --- QRTR and QMI ---
static bool route(uint32_t type, uint32_t from, uint32_t node, uint32_t port, const void *data, size_t n)
{
    uint8_t p[32 + 512] = {0};
    if (n > 512) return false;
    const uint32_t head[8] = {1, type, US, from, 0, (uint32_t)n, node, port};
    memcpy(p, head, 32);
    memcpy(p + 32, data, n);
    return send_packet(ROUTER, p, 32 + ((n + 3) & ~(size_t)3));
}
static bool control(uint32_t type, uint32_t from, uint32_t node, uint32_t port, uint32_t a, uint32_t b)
{
    const uint32_t body[5] = {type, a, b, 0, 0};
    return route(type, from, node, port, body, sizeof body);
}
static bool request(struct uid to, uint32_t message, const struct out *payload)
{
    struct out id = {0}, config = {0}, body = {0}, all = {0};
    uint8_t q[7 + 3 + 2 + 256 + 4];
    fixed(&id, 1, &to.low, 8);
    fixed(&id, 2, &to.high, 8);
    number(&config, 1, 1);             // for the application processor
    number(&config, 2, 0);             // deliver even if it sleeps
    if (payload) block(&body, 2, payload->b, payload->n);
    block(&all, 1, id.b, id.n);
    fixed(&all, 2, &message, 4);
    block(&all, 3, config.b, config.n);
    block(&all, 4, body.b, body.n);
    if (!ssc_port || all.full || body.full) return false;
    if (!++transaction) transaction = 1;
    const uint16_t n = (uint16_t)all.n;
    q[0] = 0;
    put16(q + 1, transaction);
    put16(q + 3, QMI_CONTROL);
    put16(q + 5, (uint16_t)(3 + 2 + n + 4));
    q[7] = 1;
    put16(q + 8, (uint16_t)(2 + n));
    put16(q + 10, n);
    memcpy(q + 12, all.b, n);
    q[12 + n] = 0x10;                  // one large report per event, as libssc asks
    put16(q + 13 + n, 1);
    q[15 + n] = 1;
    requests++;
    return route(DATA, our_port, ssc_node, ssc_port, q, 16u + n);
}
static bool lookup(const char *type, bool only_default)
{
    struct out o = {0};
    block(&o, 1, type, strlen(type));
    number(&o, 2, 0);
    number(&o, 3, only_default);
    return request((struct uid){LOOKUP_ID, LOOKUP_ID}, LOOKUP, &o);
}
static bool ask_attributes(struct uid id)
{
    struct out o = {0};
    number(&o, 2, 0);
    return request(id, GET_ATTRIBUTES, &o);
}
static bool same(struct uid a, struct uid b) {return a.low == b.low && a.high == b.high;}
static struct uid read_uid(struct in i)
{
    struct uid u = {0};
    struct item t;
    while (next(&i, &t)) if (t.wire == 1 && t.field <= 2) *(t.field == 1 ? &u.low : &u.high) = t.v;
    return u;
}
static void read_attributes(struct sensor *s, struct in i)
{
    struct item attr, part, value, v;
    while (next(&i, &attr)) {
        if (attr.field != 1 || attr.wire != 2) continue;
        uint64_t id = ~0ull;
        struct in values = {0};
        while (next(&attr.sub, &part)) {
            if (part.field == 1 && !part.wire) id = part.v;
            if (part.field == 2 && part.wire == 2) values = part.sub;
        }
        while (next(&values, &value)) {
            if (value.field != 1 || value.wire != 2) continue;
            while (next(&value.sub, &v)) {
                if (v.field == 2 && v.wire == 2) {
                    if (id == 0) copy_text(s->name, sizeof s->name, v.sub);
                    if (id == 1) copy_text(s->vendor, sizeof s->vendor, v.sub);
                    if (id == 2) copy_text(s->type, sizeof s->type, v.sub);
                } else if (v.field == 5 && id == 3) s->available = v.v != 0;
                else if (v.field == 3 && id == 6 && s->rates < 8) s->rate[s->rates++] = as_float(v.v);
                else if (v.field == 4 && id == 16) s->on_change = v.v == 1;
            }
        }
    }
    s->known = 1;
}
static void read_sample(struct stream *st, uint32_t message, struct in i)
{
    struct sample s = {.at = now_ms()};
    struct item t;
    while (next(&i, &t)) {
        if (message == PROXIMITY_EVENT && !t.wire && t.field <= 2) {
            s.v[t.field - 1] = (float)t.v;
            if (s.count < t.field) s.count = t.field;
        } else if (message == PROXIMITY_EVENT && !t.wire && t.field == 3) s.accuracy = (unsigned)t.v;
        else if (t.field == 1 && t.wire == 5 && s.count < VALUES) s.v[s.count++] = as_float(t.v);
        else if (t.field == 1 && t.wire == 2)
            for (; t.sub.end - t.sub.p >= 4 && s.count < VALUES; t.sub.p += 4) s.v[s.count++] = as_float(get32(t.sub.p));
        else if (t.field == 2 && !t.wire) s.accuracy = (unsigned)t.v;
    }
    if (!s.count) return;
    *st->sample = s;
    st->on = true;
    if (st->sample == &ssc_accel && s.count == 3 && ssc_on_accel) ssc_on_accel();
}
static void looked_up(struct in i)
{
    char type[32] = "";
    static struct uid found[MAX_SENSORS];
    unsigned n = 0;
    struct item t;
    while (next(&i, &t)) {
        if (t.field == 1 && t.wire == 2) copy_text(type, sizeof type, t.sub);
        if (t.field == 2 && t.wire == 2 && n < MAX_SENSORS) found[n++] = read_uid(t.sub);
    }
    if (!*type) {
        if (n <= sensor_count) return;
        sensor_count = n;
        sensor_done = 0;
        memset(sensors, 0, sizeof sensors);
        for (unsigned k = 0; k < n; k++) sensors[k].id = found[k];
        listed = false;
        note("ssc: %u sensors offered", n);
        return;
    }
    if (!n) {detail("ssc: no %s yet", type); return;}
    if (!strcmp(type, "registry") && !registry) {
        registry = true;
        next_lookup = 0;
        note("ssc: registry is up after %llu ms", (unsigned long long)(now_ms() - started));
    }
    for (unsigned k = 0; k < STREAMS; k++) {
        if (strcmp(type, streams[k].type) || streams[k].found) continue;
        streams[k].s = (struct sensor){.id = found[0]};
        streams[k].found = 1;
        streams[k].next = 0;
        streams[k].tries = 0;
        note("ssc: %s is %016llx%016llx", type, (unsigned long long)found[0].high, (unsigned long long)found[0].low);
    }
}
static void event(struct uid from, uint32_t message, struct in body)
{
    events++;
    if (from.low == LOOKUP_ID && from.high == LOOKUP_ID) {
        if (message == LOOKUP_ANSWER) looked_up(body);
        return;
    }
    struct item t;
    if (message == ERROR_EVENT) {
        errors++;
        const uint64_t code = next(&body, &t) ? t.v : 0;
        note("ssc: sensor %016llx%016llx reports error %llu", (unsigned long long)from.high, (unsigned long long)from.low,
             (unsigned long long)code);
        return;
    }
    if (message == ATTRIBUTES) {
        for (unsigned k = 0; k < sensor_count; k++)
            if (same(sensors[k].id, from) && !sensors[k].known) {
                read_attributes(&sensors[k], body);
                sensor_done++;
                next_attribute = 0;
            }
        for (unsigned k = 0; k < STREAMS; k++)
            if (streams[k].found && !streams[k].s.known && same(streams[k].s.id, from)) {
                struct sensor *s = &streams[k].s;
                read_attributes(s, body);
                streams[k].next = 0;
                streams[k].tries = 0;
                note("ssc: %s = %s by %s, %s, %s, first rate %.1f Hz", streams[k].type, s->name, s->vendor,
                     s->available ? "available" : "NOT available", s->on_change ? "on change" : "streaming", s->rates ? (double)s->rate[0] : 0.);
            }
        return;
    }
    for (unsigned k = 0; k < STREAMS; k++) {
        if (!streams[k].found || !same(streams[k].s.id, from)) continue;
        if (message == SENSOR_EVENT || message == PROXIMITY_EVENT) {
            if (streams[k].wanted) read_sample(&streams[k], message, body);
        } else if (message == CONFIGURED) {
            if (!streams[k].on && streams[k].wanted) note("ssc: %s configured", streams[k].type);
            streams[k].on = streams[k].wanted;
        } else detail("ssc: %s sends message %u", streams[k].type, message);
    }
}
static void report(struct in i)
{
    struct uid from = {0};
    struct item t, part;
    struct in copy = i;
    while (next(&copy, &t)) if (t.field == 1 && t.wire == 2) from = read_uid(t.sub);
    while (next(&i, &t)) {
        if (t.field != 2 || t.wire != 2) continue;
        uint32_t message = 0;
        struct in body = {0};
        while (next(&t.sub, &part)) {
            if (part.field == 1 && part.wire == 5) message = (uint32_t)part.v;
            if (part.field == 3 && part.wire == 2) body = part.sub;
        }
        if (message) event(from, message, body);
    }
}
static void qmi(const uint8_t *p, size_t n)
{
    if (n < 7 || get16(p + 5) != n - 7) {detail("qmi: %zu odd bytes", n); return;}
    const unsigned type = p[0], message = get16(p + 3);
    for (size_t at = 7; at + 3 <= n;) {
        const unsigned tlv = p[at], length = get16(p + at + 1);
        const uint8_t *v = p + at + 3;
        if (length > n - at - 3) return;
        if (type == 2 && message == QMI_CONTROL && tlv == 2 && length >= 4) {
            answers++;
            if (get16(v)) {
                refusals++;
                note("qmi: request %u refused, error %u", get16(p + 1), get16(v + 2));
            }
        }
        if (type == 4 && (message == QMI_SMALL || message == QMI_LARGE) && tlv == 2 && length >= 2 && get16(v) <= length - 2)
            report((struct in){v + 2, v + 2 + get16(v)});
        at += 3 + length;
    }
}
static void forget(void)
{
    ssc_port = 0;
    registry = false;
    for (unsigned k = 0; k < STREAMS; k++) streams[k].found = streams[k].asked = 0, streams[k].on = false, streams[k].next = 0;
}
void ssc_receive(const uint8_t *p, size_t n)
{
    uint32_t type, node, port, confirm, size, to_node, to_port;
    size_t head;
    if (n >= 32 && p[0] == 1) {
        type = get32(p + 4), node = get32(p + 8), port = get32(p + 12), confirm = get32(p + 16);
        size = get32(p + 20), to_node = get32(p + 24), to_port = get32(p + 28);
        head = 32;
    } else if (n >= 16 && p[0] == 3) {
        type = p[1], confirm = p[2] & 1, head = 16u + p[3], size = get32(p + 4);
        node = get16(p + 8), port = get16(p + 10), to_node = get16(p + 12), to_port = get16(p + 14);
        if (port == 0xfffe) port = CONTROL;
        if (to_port == 0xfffe) to_port = CONTROL;
    } else {detail("qrtr: %zu odd bytes", n); return;}
    if (head > n || size > n - head) {detail("qrtr: truncated packet"); return;}
    const uint8_t *body = p + head;
    if (type != DATA) {
        if (type == HELLO || dsp_node == EVERY_NODE) {
            if (dsp_node != node) note("qrtr: the sensor DSP is node %u", node);
            dsp_node = node;
        }
        if (type == NEW_SERVER && size >= 20) {
            const uint32_t service = get32(body + 4), instance = get32(body + 8), at = get32(body + 12), its_port = get32(body + 16);
            if (!service) return;      // end of the list
            servers++;
            note("qrtr: service %u instance %u at %u:%u", service, instance, at, its_port);
            if (service == SSC_SERVICE) {
                if (ssc_port && (ssc_node != at || ssc_port != its_port)) forget();
                ssc_node = at;
                ssc_port = its_port;
            }
        } else if (type == DEL_SERVER && size >= 20 && get32(body + 4) == SSC_SERVICE) {
            note("qrtr: the sensor service went away");
            forget();
        } else if (type == BYE) {
            note("qrtr: the DSP said goodbye");
            forget();
        }
        return;
    }
    if (confirm) control(RESUME_TX, to_port, node, port, to_node, to_port);
    if (to_port == our_port && node == ssc_node && port == ssc_port) qmi(body, size);
}

// --- what to ask next ---
static void stop_stream(struct stream *s)
{
    if (s->asked && s->found) request(s->s.id, DISABLE, NULL);
    s->asked = 0;
    s->on = false;
    s->next = 0;
    s->sample->at = 0;                 // the next start reports afresh
    note("ssc: %s stopped", s->type);
}
static void drive(struct stream *s, uint64_t now)
{
    if (s->on && !s->s.on_change && s->sample->at && now - s->sample->at > 5000) {
        note("ssc: %s went quiet, asking again", s->type);
        s->on = false;
        s->next = 0;
        s->sample->at = 0;
    }
    if (!s->found) {
        if (now < s->next) return;
        lookup(s->type, true);
        s->next = now + 2000;
        if (++s->tries == 15) note("ssc: still no %s", s->type);
    } else if (!s->s.known) {
        if (now < s->next) return;
        ask_attributes(s->s.id);
        s->next = now + 2000;
    } else if (!s->on && now >= s->next && s->s.available) {
        struct out o = {0};
        float rate = s->rate;
        if (!s->s.on_change) fixed(&o, 1, &rate, 4);
        s->asked = 1;
        request(s->s.id, s->s.on_change ? ON_CHANGE : STREAM, s->s.on_change ? NULL : &o);
        s->next = now + 5000;
    }
}
void ssc_tick(unsigned mode)
{
    const uint64_t now = now_ms();
    if (!ssc_port && saved_port && now - started > 2000) {
        // A restarted daemon. The DSP announces its services once per boot, so use what the last one heard.
        note("qrtr: no announcement, using the saved service %u:%u", saved_node, saved_port);
        ssc_node = saved_node;
        ssc_port = saved_port;
        saved_port = 0;
    }
    for (unsigned k = 0; k < STREAMS; k++) {
        const bool wanted = mode & streams[k].modes;
        if (streams[k].wanted && !wanted) stop_stream(&streams[k]);
        streams[k].wanted = wanted;
    }
    if (!ssc_port || !mode) return;
    if (!registry) {
        if (now >= next_lookup) lookup("registry", true), next_lookup = now + 1000;
        return;
    }
    for (unsigned k = 0; k < STREAMS; k++) if (streams[k].wanted) drive(&streams[k], now);
    if (!(mode & MODE_LIST)) return;
    // The core publishes sensors over several seconds. Ask again until the count has settled.
    if (now >= next_lookup) lookup("", false), next_lookup = now + (sensor_count ? 15000 : 2000);
    if (now < next_attribute) return;
    for (unsigned k = 0; k < sensor_count; k++) {
        if (sensors[k].known || sensors[k].asked >= 3) continue;
        sensors[k].asked++;
        ask_attributes(sensors[k].id);
        next_attribute = now + 500;
        return;
    }
    if (sensor_count && !listed) {
        listed = true;
        note("ssc: attributes of %u of %u sensors read", sensor_done, sensor_count);
    }
}
void ssc_start(uint32_t port, uint32_t old_port, uint32_t node_before, uint32_t port_before)
{
    our_port = port;
    saved_node = node_before;
    saved_port = port_before;
    started = now_ms();
    control(HELLO, CONTROL, dsp_node, CONTROL, 0, 0);
    if (old_port) control(DEL_CLIENT, old_port, EVERY_NODE, CONTROL, US, old_port);
}
void ssc_stop(void)
{
    for (unsigned k = 0; k < STREAMS; k++) if (streams[k].asked) stop_stream(&streams[k]);
    if (our_port) control(DEL_CLIENT, our_port, dsp_node, CONTROL, US, our_port);
}
bool ssc_service(uint32_t *node, uint32_t *port)
{
    *node = ssc_node;
    *port = ssc_port;
    return ssc_port != 0;
}
void ssc_status(char *out, size_t size)
{
    const char *where = !ssc_port ? "no service 400" : !registry ? "waiting for the registry" : "ready";
    int n = snprintf(out, size, "ssc=\"%s\" servers=%u req=%u/%u refused=%u events=%u errors=%u sensors=%u/%u", where, servers,
                     answers, requests, refusals, events, errors, sensor_done, sensor_count);
    for (unsigned k = 0; k < STREAMS && n > 0 && (size_t)n < size; k++) {
        const struct stream *s = &streams[k];
        n += snprintf(out + n, size - (size_t)n, " %s=%s", s->type, s->on ? s->s.name : !s->wanted ? "off" : !s->found ? "searching" :
                      !s->s.known ? "asking" : !s->s.available ? "unavailable" : "starting");
    }
    for (unsigned k = 0; k < sensor_count && n > 0 && (size_t)n < size; k++)
        if (sensors[k].known) n += snprintf(out + n, size - (size_t)n, "%s%s", k ? "," : " types=", sensors[k].type);
}
size_t ssc_list(char *out, size_t size)
{
    size_t n = 0;
    for (unsigned k = 0; k < sensor_count && n < size; k++) {
        const struct sensor *s = &sensors[k];
        const int w = snprintf(out + n, size - n, "%016llx%016llx %-22s %-22s %-16s %s %s %.1f\n", (unsigned long long)s->id.high,
                               (unsigned long long)s->id.low, s->known ? s->type : "?", s->name, s->vendor,
                               s->available ? "available" : "unavailable", s->on_change ? "on-change" : "stream", s->rates ? (double)s->rate[0] : 0.);
        if (w < 0 || (size_t)w >= size - n) break;
        n += (size_t)w;
    }
    return n;
}
