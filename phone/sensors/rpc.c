// SPDX-License-Identifier: BSD-2-Clause-Patent
// FastRPC as the Linux driver puts it on the wire (drivers/misc/fastrpc.c), for one client with one call in
// flight. That is all a listener needs: every request from the DSP is the answer to our previous "next" call.
#include "sensord.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SCALARS(method, in, out) ((uint32_t)(method) << 24 | (uint32_t)(in) << 16 | (uint32_t)(out) << 8)
enum {INIT_HANDLE = 1, LISTENER_HANDLE = 3, SENSORS_PD = 2, SESSION = 1};
enum {ATTACH = 0, RELEASE = 1, MMAP = 4};
enum {EFAILED = 1, ENOMEMORY = 2, EBADPARM = 14, EUNSUPPORTED = 20};
#define ADD_PAGES 0x1000u
#define NOTIFY_CTX 0xABCDABCDull       // a domain exit notice, not an answer
#define MAX_ARGS 8
#define IN_ROOM 256u                   // what hexagonrpcd offers, and enough on this phone
#define DATA_ROOM (512u * 1024)

struct arg {const void *in; void *out; uint32_t length;};
static struct {
    bool busy;
    uint64_t ctx;
    unsigned outs;
    struct {void *to; uint32_t at, length;} out[MAX_ARGS];
} call;
enum phase {IDLE, ATTACHING, OPENING, REGISTERING, CLOSING, INITIALISING, SERVING, LENDING, FAILED, STOPPED};
static const char *const names[] = {"idle", "attaching", "opening listener", "registering", "closing", "starting listener",
                                    "serving", "lending memory", "failed", "stopped"};
static enum phase phase;
static uint32_t client, sequence, handle, lent;
static int32_t error_code;
static uint8_t text[256];
static uint32_t first_in[4], first_out[4], prims[2];
static uint8_t requests[IN_ROOM];
static uint8_t *answer;                // packed results of the last request
static uint32_t answer_length, answer_code = 0xffffffffu, answer_ctx;
static uint64_t mapped;
unsigned rpc_calls;

const char *rpc_phase(void)
{
    static char line[64];
    if (phase != FAILED) return names[phase];
    snprintf(line, sizeof line, "failed(0x%x)", (unsigned)error_code);
    return line;
}
bool rpc_failed(void) {return phase == FAILED;}
bool rpc_serving(void) {return phase == SERVING || phase == LENDING;}
static void failed(const char *what, int32_t code)
{
    note("fastrpc: %s while %s, code 0x%x", what, names[phase], (unsigned)code);
    error_code = code;
    phase = FAILED;
}

// One message: a table of arguments, their page list and the arguments themselves, all in the arena.
static bool invoke(uint32_t to, uint32_t scalars, const struct arg *args)
{
    const unsigned in = scalars >> 16 & 255, out = scalars >> 8 & 255, n = in + out;
    if (call.busy || n > MAX_ARGS) return false;
    const uint32_t meta = 40 * n + 16 * 8 + 64 * 4 + 4;
    uint32_t end = (meta + 127) & ~127u, at[MAX_ARGS] = {0};
    for (unsigned i = 0; i < n; i++) {
        if (!args[i].length) continue;
        at[i] = end;
        end = (end + args[i].length + 127) & ~127u;
    }
    if (end > ARENA_CALL - 4096) return false;
    uint8_t *m = calloc(1, end);
    if (!m) return false;
    for (unsigned i = 0; i < n; i++) {
        const uint32_t length = args[i].length;
        put64(m + 16 * i, length ? ARENA_IOVA + at[i] : 0);
        put64(m + 16 * i + 8, length);
        put32(m + 16 * n + 8 * i, length ? 1 : 0);
        put32(m + 16 * n + 8 * i + 4, i);
        if (!length) continue;
        const uint32_t first = at[i] & ~4095u, last = (at[i] + length - 1) & ~4095u;
        put64(m + 24 * n + 16 * i, (ARENA_IOVA + first) | (uint64_t)SESSION << 32);
        put64(m + 24 * n + 16 * i + 8, last - first + 4096);
        if (i < in) memcpy(m + at[i], args[i].in, length);
        else call.out[i - in].to = args[i].out, call.out[i - in].at = at[i], call.out[i - in].length = length;
    }
    for (unsigned i = in; i < n; i++) if (!args[i].length) call.out[i - in].length = 0;
    call.outs = out;
    const bool stored = arena_write(0, m, end);
    free(m);
    if (!stored) return false;
    // The low four bits of the context name the protection domain; the eight above are ours.
    sequence = sequence % 255 + 1;
    call.ctx = (uint64_t)sequence << 4 | SENSORS_PD;
    uint8_t message[40];
    put32(message, to == INIT_HANDLE ? 0 : client);
    put32(message + 4, client);
    put64(message + 8, call.ctx);
    put32(message + 16, to);
    put32(message + 20, scalars);
    put64(message + 24, ARENA_IOVA | (uint64_t)SESSION << 32);
    put64(message + 32, (end + 4095) & ~4095u);
    if (!send_packet(RPC, message, sizeof message)) return false;
    call.busy = true;
    rpc_calls++;
    return true;
}
static void next_request(void)
{
    first_in[0] = answer_ctx;
    first_in[1] = answer_code;
    first_in[2] = answer_length;
    first_in[3] = IN_ROOM;
    const struct arg args[] = {{first_in, NULL, 16}, {answer, NULL, answer_length}, {NULL, first_out, 16}, {NULL, requests, IN_ROOM}};
    phase = SERVING;
    if (!invoke(LISTENER_HANDLE, SCALARS(4, 2, 2), args)) failed("could not ask for the next request", -1);
}
// Results travel as {u32 size, padding to 8, bytes} per buffer.
static bool pack(const struct reply *r, bool head)
{
    const uint32_t count = r->head_length + r->data_length + 32;
    free(answer);
    answer_length = 0;
    if (!(answer = calloc(1, count))) return false;
    uint32_t at = 0;
    if (head) {
        put32(answer, r->head_length);
        memcpy(answer + 8, r->head, r->head_length);
        at = 8 + r->head_length;
    }
    if (r->has_data) {
        put32(answer + at, r->data_length);
        at = (at + 4 + 7) & ~7u;
        memcpy(answer + at, r->data, r->data_length);
        at += r->data_length;
    }
    answer_length = at;
    return true;
}
static uint32_t remotectl(unsigned method, unsigned count, const uint8_t *const in[], const uint32_t length[], struct reply *r)
{
    uint32_t room;
    if (method == 0) {
        if (count != 2 || length[0] < 8 || !length[1] || in[1][length[1] - 1]) return EBADPARM;
        const char *name = (const char *)in[1];
        const int found = !strcmp(name, "apps_std") ? 1 : !strcmp(name, "apps_mem") ? 2 : !strcmp(name, "remotectl") ? 0 : -1;
        room = get32(in[0] + 4);
        put32(r->head, found < 0 ? 0 : (uint32_t)found);
        put32(r->head + 4, found < 0 ? (uint32_t)-5 : 0);
        r->head_length = 8;
        note("dsp: opens interface %s%s", name, found < 0 ? " (not offered)" : "");
        if (room > 4096) return EBADPARM;
        r->has_data = true;
        r->data = calloc(1, room + 1);
        r->data_length = r->data ? room : 0;
        return found < 0 ? (uint32_t)-5 : 0;
    }
    if (method == 1) {
        if (!count || length[0] < 8 || (room = get32(in[0] + 4)) > 4096) return EBADPARM;
        r->head_length = 4;
        r->has_data = true;
        r->data = calloc(1, room + 1);
        r->data_length = r->data ? room : 0;
        return 0;
    }
    return EUNSUPPORTED;
}
// The DSP asks for more heap: lend it pages of the arena, with a call of our own before we can answer.
static bool lend(const uint8_t *in, uint32_t length)
{
    static uint8_t ask[24];
    static uint64_t pages[2];
    if (length < 32) return false;
    const uint32_t flags = get32(in + 8);
    const uint64_t want = (get64(in + 24) + 4095) & ~4095ull;
    if (!(flags & ADD_PAGES) || !want || want > ARENA_BYTES - ARENA_CALL - lent) {
        note("dsp: refused a memory request, flags 0x%x, %llu bytes, %u lent", flags, (unsigned long long)want, lent);
        return false;
    }
    memset(ask, 0, sizeof ask);
    put32(ask, client);
    put32(ask + 4, ADD_PAGES);
    put32(ask + 16, 16);
    pages[0] = (ARENA_IOVA + ARENA_CALL + lent) | (uint64_t)SESSION << 32;
    pages[1] = want;
    mapped = 0;
    const struct arg args[] = {{ask, NULL, 24}, {pages, NULL, 16}, {NULL, &mapped, 8}};
    if (!invoke(INIT_HANDLE, SCALARS(MMAP, 2, 1), args)) return false;
    lent += (uint32_t)want;
    note("dsp: lending %llu bytes", (unsigned long long)want);
    phase = LENDING;
    return true;
}
static void serve(void)
{
    const uint32_t interface = first_out[1], scalars = first_out[2], total = first_out[3];
    const unsigned count = scalars >> 16 & 255, results = scalars >> 8 & 255;
    unsigned method = scalars >> 24 & 31;
    const uint8_t *in[16] = {0};
    uint32_t length[16] = {0}, at = 0;
    struct reply r = {0};
    answer_ctx = first_out[0];
    answer_code = EBADPARM;
    bool fits = total <= IN_ROOM && count <= 16 && !(scalars & 255);
    for (unsigned i = 0; fits && i < count; i++) {
        if (at + 4 > total) {fits = false; break;}
        length[i] = get32(requests + at);
        at += 4;
        if (length[i]) at = (at + 7) & ~7u;
        if (at > total || length[i] > total - at) {fits = false; break;}
        in[i] = requests + at;
        at += length[i];
    }
    if (fits && method == 31) {
        if (count && length[0] >= 4) method = get32(in[0]);
        else fits = false;
    }
    detail("dsp: interface %u method %u in=%u out=%u bytes=%u", interface, method, count, results, total);
    if (!fits) note("dsp: malformed or too large request, scalars 0x%08x, %u bytes", scalars, total);
    else if (interface == 0) answer_code = remotectl(method, count, in, length, &r);
    else if (interface == 1) answer_code = files_call(method, count, in, length, &r, DATA_ROOM);
    else if (interface == 2 && method == 2 && count == 1) {
        if (lend(in[0], length[0])) return;
        answer_code = phase == FAILED ? EFAILED : EUNSUPPORTED;
    } else {
        note("dsp: unknown interface %u method %u", interface, method);
        answer_code = EUNSUPPORTED;
    }
    // The result count is the DSP's. Send all of them or, when the call never got that far, none.
    const bool head = r.head_length != 0, whole = (unsigned)head + (unsigned)r.has_data == results;
    if (!whole) {
        if (!answer_code) {
            note("dsp: interface %u method %u wants %u results, we have %u", interface, method, results, head + r.has_data);
            answer_code = EFAILED;
        }
        answer_length = 0;
    } else if (!pack(&r, head)) answer_code = ENOMEMORY;
    free(r.data);
    next_request();
}
void rpc_start(uint32_t id)
{
    static uint32_t who;
    client = who = id;
    if (!sequence) sequence = id % 200;
    phase = ATTACHING;
    const struct arg args[] = {{&who, NULL, 4}};
    if (!invoke(INIT_HANDLE, SCALARS(ATTACH, 1, 0), args)) failed("could not send", -1);
}
void rpc_receive(const uint8_t *data, size_t length)
{
    if (length < 12) {note("fastrpc: short message, %zu bytes", length); return;}
    const uint64_t ctx = get64(data);
    const int32_t code = (int32_t)get32(data + 8);
    if (ctx == NOTIFY_CTX) {note("fastrpc: domain notice, code %d", code); return;}
    if (!call.busy || ctx != call.ctx) {note("fastrpc: stale answer 0x%llx", (unsigned long long)ctx); return;}
    call.busy = false;
    if (phase == FAILED || phase == STOPPED) return;
    if (code && phase != LENDING) {failed("the DSP returned an error", code); return;}
    for (unsigned i = 0; !code && i < call.outs; i++)
        if (call.out[i].length && !arena_read(call.out[i].at, call.out[i].to, call.out[i].length)) {failed("lost the arena", -1); return;}
    static const char listener[] = "adsp_default_listener";
    switch (phase) {
    case ATTACHING: {
        note("fastrpc: attached to the sensors domain");
        phase = OPENING;
        first_in[0] = sizeof listener;
        first_in[1] = sizeof text;
        const struct arg args[] = {{first_in, NULL, 8}, {listener, NULL, sizeof listener}, {NULL, prims, 8}, {NULL, text, sizeof text}};
        if (!invoke(0, SCALARS(0, 2, 2), args)) failed("could not send", -1);
        break;
    }
    case OPENING:
        if (prims[1]) {note("fastrpc: open says %.*s", (int)sizeof text, text); failed("listener not found", (int32_t)prims[1]); break;}
        handle = prims[0];
        phase = REGISTERING;
        if (!invoke(handle, SCALARS(0, 0, 0), NULL)) failed("could not send", -1);
        break;
    case REGISTERING: {
        phase = CLOSING;
        first_in[0] = handle;
        first_in[1] = sizeof text;
        const struct arg args[] = {{first_in, NULL, 8}, {NULL, prims, 4}, {NULL, text, sizeof text}};
        if (!invoke(0, SCALARS(1, 1, 2), args)) failed("could not send", -1);
        break;
    }
    case CLOSING:
        phase = INITIALISING;
        if (!invoke(LISTENER_HANDLE, SCALARS(3, 0, 0), NULL)) failed("could not send", -1);
        break;
    case INITIALISING:
        note("fastrpc: listener running, serving files");
        answer_ctx = 0;
        answer_length = 0;
        answer_code = 0xffffffffu;
        next_request();
        break;
    case SERVING:
        serve();
        break;
    case LENDING: {
        struct reply r = {.head_length = 16};
        put64(r.head + 8, mapped & 0xffffffffu);
        answer_code = code ? EFAILED : 0;
        note("dsp: memory lent, code %d, address 0x%llx", code, (unsigned long long)mapped);
        if (!pack(&r, true)) answer_code = ENOMEMORY;
        next_request();
        break;
    }
    default:
        break;
    }
}
// Tell the DSP a client is gone, as the Linux driver does when its file is closed. The answer is not waited
// for. An open "next" call may still own the start of the arena, so this message sits at the end of the call area.
void rpc_release(uint32_t who)
{
    const uint32_t base = ARENA_CALL - 4096, meta = 40 + 16 * 8 + 64 * 4 + 4, at = (meta + 127) & ~127u;
    uint8_t m[1024] = {0}, message[40];
    put64(m, ARENA_IOVA + base + at);
    put64(m + 8, 4);
    put32(m + 16, 1);
    put64(m + 24, (ARENA_IOVA + base) | (uint64_t)SESSION << 32);
    put64(m + 32, 4096);
    put32(m + at, who);
    if (!arena_write(base, m, sizeof m)) return;
    sequence = sequence % 255 + 1;
    put32(message, 0);
    put32(message + 4, who + 1);
    put64(message + 8, (uint64_t)sequence << 4 | SENSORS_PD);
    put32(message + 16, INIT_HANDLE);
    put32(message + 20, SCALARS(RELEASE, 1, 0));
    put64(message + 24, (ARENA_IOVA + base) | (uint64_t)SESSION << 32);
    put64(message + 32, 4096);
    send_packet(RPC, message, sizeof message);
}
void rpc_stop(void)
{
    if (phase == IDLE || phase == STOPPED) return;
    phase = STOPPED;
    call.busy = false;
    rpc_release(client);
}
