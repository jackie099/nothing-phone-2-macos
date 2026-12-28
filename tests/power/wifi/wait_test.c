// SPDX-License-Identifier: BSD-2-Clause-Patent
/* The dispatcher as built (lx_rt.c after build-pong-ath11k.py): a wait for an answer of the firmware while received frames pour in.
 * And the message limit and the search for the firmware's words, cut out of PongAth11k.c by station.py and in Words.inc. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "PongCompat.h"
#include "lx_plat.h"
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)
static u64 ms = 1000; static char said[4000]; static int lines, sweeps;
static u64 p_now(void) { return ms; } static void p_sleep(unsigned n) { ms += n; } static void p_poll(void) {}
static void p_log(int l, const char *s) { lines++; strlcat(said, s, sizeof said); strlcat(said, "\n", sizeof said); }
static void p_halt(void) { printf("halt\n"); abort(); }
static void *p_alloc(size_t n) { return malloc(n); } static void p_free(void *p) { free(p); }
static const struct lx_platform plat = { .now_ms = p_now, .sleep_ms = p_sleep, .poll = p_poll, .log = p_log, .halt = p_halt, .alloc = p_alloc, .free = p_free };
unsigned nw_wifi_fix, nw_wifi_own_round, nw_wifi_full_waits, nw_wifi_sweeps, nw_wifi_vector_pumps;
static unsigned vectors; static unsigned coming(void); unsigned PongWifiVectors(void) { static int rounds; if (!(++rounds % 20)) ms++; unsigned v = vectors | coming(); vectors = 0; return v; } unsigned PongWifiPollMs(void) { return 300; }
int lx_pump(void);
#include "limit.inc"
#include "Words.inc"

/* The radio: a ring that gets a frame each 60 us, taken 64 at a time as by NAPI, and an answer 3 ms after the command, found by the tasklet
 * of its interrupt. The receive queue is emptied by the outer loop only, 128 at a time, as nw_wifi_receive_pending(). */
static unsigned ring, queue, dropped; static u64 filled = 1000, answer_at; static int done, answers_seen; static struct work_struct napi, answer;
unsigned nw_rx_backlog(void) { return queue; }
static void fill(void) { while (filled < ms) { filled++; ring += 17; } if (ring > 2048) ring = 2048; }
static unsigned coming(void) { fill(); return ring ? 1u << 14 : 0; }
static void napi_poll(struct work_struct *w) { fill(); unsigned n = ring < 64 ? ring : 64; ring -= n; for (unsigned i = 0; i < n; i++) if (queue < 512) queue++; else dropped++; if (n == 64) schedule_work(w); }
static void take_answer(struct work_struct *w) { if (answer_at && ms >= answer_at) { answer_at = 0; done = 1; answers_seen++; } }
static irqreturn_t on_data(int irq, void *p) { schedule_work(&napi); return IRQ_HANDLED; } static irqreturn_t on_answer(int irq, void *p) { sweeps++; schedule_work(&answer); return IRQ_HANDLED; }
static void round_of_dispatcher(void) { nw_wifi_own_round = 1; lx_pump(); nw_wifi_own_round = 0; queue -= queue < 128 ? queue : 128; }
static int command(int interrupt) { done = 0; answer_at = ms + 3; u64 from = ms; if (interrupt) vectors = 1u << 3; long left = wait_event_timeout(0, ({ if (interrupt && ms >= from + 3) vectors |= 1u << 3; done; }), 1000); return left ? (int)(ms - from) : -ETIMEDOUT; }

static void waits(void) {
  INIT_WORK(&napi, napi_poll); INIT_WORK(&answer, take_answer); lx_request_irq(814, on_data, 0, 0, "dp", &napi); lx_request_irq(803, on_answer, 0, 0, "ce", &answer);
  /* no load: both ways get their answer */
  for (nw_wifi_fix = 0; nw_wifi_fix < 2; nw_wifi_fix++) { filled = ~0ull; queue = 0; int r = command(1); CHECK(r >= 3 && r < 10, "without load: %d ms", r); }
  /* load, and the frames of some rounds still queued: the old way waits for nothing, for every command */
  nw_wifi_fix = 0; filled = ms; ring = 300; queue = 200; for (int i = 0; i < 4; i++) CHECK(command(1) == -ETIMEDOUT, "the old way got an answer"); CHECK(queue >= 256 && answers_seen == 2 && !nw_wifi_full_waits, "stuck at %u", queue);
  nw_wifi_fix = 1; answers_seen = 0; for (int i = 0; i < 50; i++) { int r = command(1); CHECK(r >= 3 && r < 10, "under load: %d ms", r); } CHECK(answers_seen == 50 && nw_wifi_full_waits, "%d answers", answers_seen);
  /* no interrupt told: a wait looks by itself each millisecond, not after the 300 ms of a quiet link */
  int r = command(0); CHECK(r >= 3 && r < 10, "without an interrupt: %d ms", r); nw_wifi_fix = 0; queue = 0; filled = ~0ull; r = command(0); CHECK(r > 50, "the old way: %d ms", r); nw_wifi_fix = 1;
  /* the dispatcher's own round still stops at 256, so that the queue does not overflow, and loses nothing under load */
  filled = ms; ring = 2000; queue = dropped = 0; sweeps = 0; nw_wifi_own_round = 1; lx_pump(); nw_wifi_own_round = 0; CHECK(queue >= 256 && queue < 320 && !dropped, "own round: %u", queue);
  for (int i = 0; i < 4000; i++) { round_of_dispatcher(); if (i % 4 == 3) ms++; } CHECK(!dropped && queue < 320 && ring < 100, "steady: %u lost, %u queued, %u in the ring", dropped, queue, ring); CHECK(sweeps < 20, "%d looks at everything", sweeps); }

static void limit(void) {
  static const char *a = "a", *b = "b"; int n = 0; for (int i = 0; i < 1000; i++) n += nw_wifi_may_say(a); CHECK(n == 10, "%d", n); CHECK(nw_wifi_may_say(b), "each kind for itself");
  ms += 5001; lines = 0; said[0] = 0; CHECK(nw_wifi_may_say(a) && lines == 1 && strstr(said, " 990 "), "%s", said); ms += 5001; CHECK(nw_wifi_may_say(a) && lines == 1, "nothing left out, nothing said");
  static char many[100]; n = 0; for (int r = 0; r < 20; r++) for (int i = 0; i < 100; i++) n += nw_wifi_may_say(many + i); CHECK(n == 1850, "more kinds than places: said rather than lost, %d", n); n = 0; for (int i = 0; i < 5000; i++) { n += nw_wifi_may_say(a); if (!(i % 10)) ms++; } CHECK(n <= 20, "%d", n); }

static unsigned scan(const char *text, size_t len, size_t starts, unsigned before) { u8 *p = malloc(len ? len : 1); memcpy(p, text, len); unsigned r = firmware_words(p, len, starts, before); free(p); return r; }
static void words(void) {
#define SAYS(t, n) do { said[0] = 0; unsigned r = scan(t, sizeof t - 1, 4096, 0); CHECK(r == n, "%u sentences in %s: %s", r, #t, said); } while (0)
  SAYS("\1\2Asserted in:0x1:0x2, line#77\0secret", 1); CHECK(!strcmp(said, "firmware says: Asserted in:0x1:0x2, line#77\n"), "%s", said);
  SAYS("Asserted in:0x%x:0x%x, line#%d\0Assertion failed: %s, function\0", 0); SAYS("Asserted in a.c:1:x\0Asserted in a.c:1:x\0Asserted in b.c:1:x", 2); SAYS("Assertion failed: x, file y.c, line 5.\0PHY M3 Assert for PHY: 1: error_message:z", 2);
  SAYS("Asserted", 0); SAYS("Assertion x > 0 failed", 0); SAYS("my secret name\0Password is Asserted", 0); SAYS("", 0); SAYS("AsAsAsserted in here it is", 1);
  char many[4000] = { 0 }; for (int i = 0; i < 100; i++) snprintf(many + i * 40, 40, "Asserted in %d", i); CHECK(scan(many, sizeof many, sizeof many, 0) == 8, "at most eight");
  char lng[400]; memset(lng, 'x', sizeof lng); memcpy(lng, "Asserted in", 11); said[0] = 0; CHECK(scan(lng, sizeof lng, 400, 0) == 1 && strlen(said) == 15 + 119 + 1, "cut");
  /* a sentence over the end of a piece: once, whole */
  static u8 mem[3 * 4096]; memset(mem, 0xff, sizeof mem); memcpy(mem + 4090, "Asserted in q.c:1", 18); memcpy(mem + 8192, "Asserted in r.c:2", 18); said[0] = 0; unsigned n = 0; for (size_t at = 0; at < sizeof mem; at += 4096) n = scan((char *)mem + at, sizeof mem - at < 4224 ? sizeof mem - at : 4224, 4096, n); CHECK(n == 2 && strstr(said, "q.c:1\n") && strstr(said, "r.c:2\n"), "%u %s", n, said);
  for (int i = 0; i < 20000; i++) { char x[64]; unsigned l = arc4random_uniform(sizeof x); for (unsigned k = 0; k < l; k++) x[k] = "AsertdinPHY :\0%"[arc4random_uniform(15)]; memcpy(x, "Asserted in", l < 11 ? l : 11); scan(x, l, l, arc4random_uniform(9)); } }
int main(void) { lx_plat = &plat; lx_root_init(); waits(); printf("PASS waits\n"); limit(); printf("PASS limit\n"); words(); printf("PASS words\n"); return 0; }
