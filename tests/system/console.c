/*
 * The console's copies in RAM (osfmk/console/serial_console.c), read back the way tools/pong-xnu-log.py and PongUsb.cpp do it: 16 rings with
 * a mask each, panic capsules, snapshots for the live reader, the bell that wakes it, watchdog pets and deadlines, and four writers at once.
 * The memory, the clock, the firmware calls (smc is not allowed in a program: the signal handler answers) and the locks are made up here.
 */
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <mach/mach_time.h>
#include <mach/boolean.h>
#include <mach/vm_types.h>

/* ---- the kernel around it ---- */
static _Atomic uint64_t clock_now = 1000000;
#define FREQ 19200000ull
static uint64_t fake_register(const char *name) { return strcmp(name, "CNTFRQ_EL0") ? atomic_fetch_add(&clock_now, 1) : FREQ; }
#define __builtin_arm_rsr64(name) fake_register(name)
#define trunc_page_64(x) ((x) & ~16383ull)
#define round_page_64(x) (((x) + 16383) & ~16383ull)
typedef _Atomic int hw_lock_data_t;
typedef pthread_mutex_t lck_mtx_t;
static int console_lck_grp;
static _Thread_local bool interrupts = true, spinning;
static _Thread_local int preemption;
static boolean_t ml_set_interrupts_enabled(boolean_t on) { boolean_t was = interrupts; interrupts = on; return was; }
static boolean_t ml_get_interrupts_enabled(void) { return interrupts; }
static int get_preemption_level(void) { return preemption; }
static void hw_lock_init(hw_lock_data_t *l) { atomic_store(l, 0); }
static bool hw_lock_try(hw_lock_data_t *l, int *g) { (void)g; assert(!interrupts); return spinning = !atomic_exchange_explicit(l, 1, memory_order_acquire); }
static void hw_lock_unlock(hw_lock_data_t *l) { assert(spinning && !interrupts); spinning = false; atomic_store_explicit(l, 0, memory_order_release); }
static void lck_mtx_lock(lck_mtx_t *m) { assert(!spinning && interrupts); pthread_mutex_lock(m); }
static void lck_mtx_unlock(lck_mtx_t *m) { pthread_mutex_unlock(m); }
static struct { lck_mtx_t flush_lock; } console_ring = {PTHREAD_MUTEX_INITIALIZER};
static unsigned kernel_debugger_entry_count; static bool console_suspended;
static bool is_console_initialized(void) { return true; }
typedef void *timer_call_param_t; typedef int timer_call_data_t;
static int timers;
#define timer_call_setup(call, function, argument) ((void)(call), (void)(function))
#define timer_call_enter(call, when, flags) ((void)(call), (void)(when), timers++)
#define TIMER_CALL_SYS_CRITICAL 0
#define TIMER_CALL_LOCAL 0
#define NSEC_PER_SEC 1000000000ull
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *out) { *out = ns; }
#define STARTUP(...)
unsigned pong_vsync_enabled = 1, pong_metal_mode = 1;
static bool probe_done; bool pong_take_reset_request(void) { return probe_done; }
static struct { const char *name; uint64_t value; } arguments[8];
static bool PE_parse_boot_argn(const char *name, void *value, int size)
{
	for (int i = 0; i < 8; i++) if (arguments[i].name && !strcmp(name, arguments[i].name)) { memcpy(value, &arguments[i].value, (size_t)size); return true; }
	return false;
}
static char lines[64][161]; static unsigned line_count;
void pong_count_console_line(const char *s, uint32_t length) { assert(spinning && length <= 160); char *l = lines[line_count++ % 64]; memcpy(l, s, length); l[length] = 0; }
void pong_count_summary(void (*note)(const char *)) { note("summary\n"); }

/* Four rows of the phone's memory: a page that must stay as it is on each side. */
#define ZONES 0x400000u
static uint8_t memory[ZONES + 2 * 16384] __attribute__((aligned(16384)));
static vm_offset_t ml_io_map(vm_offset_t physical, vm_size_t size) { assert(physical == 0x85200000 && size == ZONES); return (vm_offset_t)(memory + 16384); }

/* smc #0: what was asked, and what the firmware answers */
static struct call { uint64_t x[8]; } calls[4096]; static unsigned call_count, interrupted; static uint64_t dload = 0x10, reset_answer = (uint32_t)-1;
static void firmware(int s, siginfo_t *info, void *context)
{
	(void)info; mcontext_t m = ((ucontext_t *)context)->uc_mcontext;
	if (*(uint32_t *)m->__ss.__pc != 0xd4000003) { signal(s, SIG_DFL); return; }
	uint64_t *x = m->__ss.__x;
	memcpy(calls[call_count++ % 4096].x, x, 64);
	m->__ss.__pc += 4;
	const uint64_t id = x[0] == 1 ? 0xc2000501 : x[0];
	if (interrupted && (id == 0xc2000501 || id == 0xc2000502)) { interrupted--; x[0] = 1; x[1] = 77; x[6] = 0x5e55; return; }
	switch (id) {
	case 0xc2000501: x[0] = 0; x[1] = dload; break;
	case 0xc2000502: assert(x[2] == 0x1fd3000); dload = x[3]; x[0] = 0; break;
	case 0x84000009: case 0xc4000012: x[0] = reset_answer; break;
	default: x[0] = 0;
	}
}
static unsigned asked(uint64_t id) { unsigned n = 0; for (unsigned i = 0; i < call_count; i++) n += calls[i].x[0] == id; return n; }

#include "ring.inc"
#include "puts.inc"

/* ---- the reader, written from the format and not from the code ---- */
#define CAP 262096u
static uint8_t mask(uint32_t ring, uint32_t at)
{
	uint32_t h = at * 0x9e3779b1u + ring * 0x7f4a7c15u + 0x6a09e667u;
	h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;
	return (uint8_t)h;
}
static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint8_t *ring_at(uint32_t i) { return memory + 16384 + (i / 8) * 0x200000 + 12 + (i % 8) * (CAP + 32); }
static size_t read_ring(uint32_t i, char *out)
{
	const uint8_t *r = ring_at(i);
	assert(word(r) == 0x32474e50 && word(r + 4) == i && word(r + 16) == ~0x32474e50u && word(r + 20) == ~i);
	const uint32_t next = word(r + 8), used = word(r + 12);
	assert(word(r + 24) == ~next && word(r + 28) == ~used && next < CAP && used <= CAP);
	for (uint32_t k = 0; k < used; k++) { const uint32_t at = (next + CAP - used + k) % CAP; out[k] = (char)(r[32 + at] ^ mask(i, at)); }
	return used;
}
static char *said, text[CAP + 1]; static size_t said_length;                /* everything written, without '\r' */
static size_t read_text(void) { const size_t n = read_ring(0, text); for (size_t i = 0; i < n; i++) if (!text[i]) text[i] = '0'; text[n] = 0; return n; }
static void remember(const char *s, size_t n) { for (size_t i = 0; i < n; i++) if (s[i] != '\r') said[said_length++] = s[i]; }
static void all_rings_say_it(void)
{
	const size_t want = said_length < CAP ? said_length : CAP;
	for (uint32_t i = 0; i < 16; i++) assert(read_ring(i, text) == want && !memcmp(text, said + said_length - want, want));
	volatile const uint8_t *data; uint64_t written;
	for (uint32_t i = 0; i < 8; i++) assert(pong_ramlog_snapshot(i, CAP, &data, &written) == 1 && written == said_length && data == ring_at(i) + 32);
}

static void start(void)
{
	memset(memory, 0xa5, sizeof memory);
	arguments[0].name = "pong-ramoops"; arguments[0].value = 0x85200000;
	arguments[1].name = "pong-wdt"; arguments[1].value = 100;
	arguments[2].name = "pong-dload-off"; arguments[2].value = 1;
	interrupted = 2;
	pong_ramlog_puts("lost\n", 5);                          /* before the start: nothing, and no crash */
	pong_ramlog_init();
	assert(asked(0x86000008) == 1 && calls[0].x[1] == 30000 && calls[0].x[2] == 32000 && asked(0x86000005) == 1 && calls[1].x[1] == 3);
	assert(calls[3].x[0] == 1 && calls[3].x[6] == 0x5e55 && calls[3].x[2] == 0x1fd3000);    /* an interrupted call goes on with its session */
	assert(dload == 0 && asked(0xc2000502) == 1);
	for (int z = 0; z < 2; z++) { const uint8_t *p = memory + 16384 + z * 0x200000; assert(word(p) == 0x43474244 && word(p + 4) == 0 && word(p + 8) == 0x200000 - 12); }
	said_length = read_ring(0, said);                       /* the notes of the start */
	assert(said_length > 100 && strstr(said, "ramoops 16 rings of 262096 bytes"));
	all_rings_say_it();
}

static void writing(void)
{
	static char piece[3000];
	for (int round = 0; said_length < 5u * CAP / 2; round++) {
		const int n = rand() % (round % 7 ? 200 : 3000);
		for (int i = 0; i < n; i++) piece[i] = rand() % 40 ? (char)(rand() % 256) : rand() % 2 ? '\r' : '\n';
		if (round % 11) pong_ramlog_puts(piece, n);
		else for (int i = 0; i < n && i < 50; i++) pong_ramlog_putc(piece[i]);
		remember(piece, round % 11 || n < 50 ? (size_t)n : 50);
		if (round % 60 == 0) all_rings_say_it();
	}
	all_rings_say_it();
	const unsigned before = line_count;
	pong_ramlog_puts("\nfirst line\nsecond\n", 19); remember("\nfirst line\nsecond\n", 19);
	assert(line_count == before + 3 && !strcmp(lines[(line_count - 2) % 64], "first line") && !strcmp(lines[(line_count - 1) % 64], "second"));
	assert(pong_ramlog_drops() == 0);
}

static void snapshots(void)
{
	volatile const uint8_t *data; uint64_t written; uint8_t keep[32], *r = ring_at(3);
	assert(pong_ramlog_snapshot(8, CAP, &data, &written) == -1 && pong_ramlog_snapshot(0, CAP - 1, &data, &written) == -1);
	memcpy(keep, r, 32);
	r[8] ^= 1; assert(pong_ramlog_snapshot(3, CAP, &data, &written) == 0); r[8] ^= 1;       /* a torn cursor: another copy may do */
	assert(pong_ramlog_snapshot(3, CAP, &data, &written) == 1);
	ring_at(0)[1] ^= 1; for (uint32_t i = 0; i < 8; i++) assert(pong_ramlog_snapshot(i, CAP, &data, &written) == -1); ring_at(0)[1] ^= 1;
	memory[16384] ^= 1; assert(pong_ramlog_snapshot(3, CAP, &data, &written) == -1); memory[16384] ^= 1;
	atomic_store(&pong_log_lock, 1); assert(pong_ramlog_snapshot(3, CAP, &data, &written) == 0);
	pong_ramlog_puts("123456789\n", 10); assert(pong_ramlog_drops() == 10);                 /* the lock stays taken: counted, not waited for */
	atomic_store(&pong_log_lock, 0);
	assert(!memcmp(keep, r, 32));
}

static _Atomic unsigned bells; static void bell(void) { assert(!spinning && interrupts); bells++; }
static void waking(void)
{
	pong_ramlog_want(); pong_ramlog_puts("a\n", 2); remember("a\n", 2); assert(bells == 0);         /* nobody listens yet */
	pong_ramlog_listen(bell);
	pong_ramlog_puts("a\n", 2); remember("a\n", 2); assert(bells == 1);
	pong_ramlog_puts("a\n", 2); remember("a\n", 2); assert(bells == 1);                             /* once per wish */
	pong_ramlog_want(); preemption = 1; pong_ramlog_puts("a\n", 2); remember("a\n", 2); preemption = 0; assert(bells == 1);
	interrupts = false; pong_ramlog_puts("a\n", 2); remember("a\n", 2); interrupts = true; assert(bells == 1);
	pong_smp_line("a\n"); remember("a\n", 2); assert(bells == 2);
	pong_ramlog_listen(NULL);
}

static void *writer(void *argument)
{
	const int me = (int)(intptr_t)argument; char line[80];
	for (int i = 0; i < 1500; i++) {
		int n = snprintf(line, sizeof line, "<w%d %d %.*s>\n", me, i, i % 40, "........................................");
		if (me == 0) { if (!pong_run_record(line, (size_t)n)) i--; } else { while (me == 2 && i % 50 == 0 && rand() % 8) usleep(1); pong_ramlog_puts(line, n); }
		if (i % 100 == 0) { volatile const uint8_t *data; uint64_t written; assert(pong_ramlog_snapshot(0, CAP, &data, &written) >= 0); }
	}
	return NULL;
}
static void together(void)
{
	const uint32_t dropped = pong_ramlog_drops(); pthread_t t[4];
	for (intptr_t i = 0; i < 4; i++) pthread_create(&t[i], NULL, writer, (void *)i);
	for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
	const size_t used = read_ring(0, text); assert(used == CAP);
	for (uint32_t i = 1; i < 16; i++) { static char again[CAP + 1]; assert(read_ring(i, again) == used && !memcmp(again, text, used)); }
	read_text();
	int next[4] = {0}, whole = 0;                           /* every line in one piece and in its writer's order */
	for (char *line = strstr(text, "<w"); line; line = strstr(line + 1, "<w")) {
		int me, i, end = 0; assert(sscanf(line, "<w%d %d %*[.]%n", &me, &i, &end) == 2);
		char want[80]; int n = snprintf(want, sizeof want, "<w%d %d %.*s>\n", me, i, i % 40, "........................................");
		assert(!strncmp(line, want, (size_t)n) && i >= next[me]); next[me] = i + 1; whole++;
	}
	assert(whole + (int)(pong_ramlog_drops() - dropped) / 8 >= 4 * 1500 && (whole == 6000 || pong_ramlog_drops() != dropped));
	said_length = pong_log_bytes;
}

static uint32_t crc(const uint8_t *p, size_t n) { uint32_t c = ~0u; while (n--) { c ^= *p++; for (int b = 0; b < 8; b++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); } return ~c; }
static void panic_record(void)
{
	static uint8_t before[sizeof memory], covered[CAP];
	char words[400]; memset(words, 'x', sizeof words); memcpy(words, "panic: test", 11);
	memcpy(before, memory, sizeof memory);
	pong_panic_record(5, 0x1234567890, words, sizeof words);
	for (uint32_t i = 0; i < 16; i++) for (uint32_t k = 0; k < 16; k++) {
		const uint8_t *slot = ring_at(i) + 32 + (i % 8) * 16384 + 64 + k * 983; uint8_t c[384];
		for (uint32_t j = 0; j < 384; j++) c[j] = slot[j] ^ mask(64 + i * 16 + k, j);
		assert(word(c) == 0x34434e50 && word(c + 4) == 5 && word(c + 32) == 344 && !memcmp(c + 36, words, 344) && word(c + 380) == crc(c, 380));
	}
	size_t changed = 0;                                     /* no place of the text is lost in two copies of a zone, and nothing else is touched */
	for (uint32_t i = 0; i < 16; i++) {
		if (i == 8) memset(covered, 0, sizeof covered);
		for (uint32_t at = 0; at < CAP; at++) if (ring_at(i)[32 + at] != before[ring_at(i) + 32 + at - memory]) { assert(!covered[at]++); changed++; }
	}
	assert(changed > 16 * 16 * 370);
	for (size_t i = 0; i < sizeof memory; i++) changed -= memory[i] != before[i];
	assert(changed == 0);
	memcpy(memory, before, sizeof memory);
}

static void watchdog(void)
{
	const uint64_t pet = 0x86000007;
	call_count = 0; clock_now += 2 * FREQ;
	pong_ramlog_puts("a", 1); pong_ramlog_puts("a", 1); assert(asked(pet) == 1);            /* once per second at most */
	pong_tick_start(); assert(timers == 1);
	for (int i = 0; i < 5; i++) { clock_now += FREQ; pong_tick(NULL, NULL); }
	assert(asked(pet) == 6 && timers == 6 && asked(0x84000009) == 0);
	clock_now = pong_wdt_armed + 50 * FREQ; pong_tick(NULL, NULL); assert(pong_report_pending == 1);
	clock_now = pong_wdt_armed + 91 * FREQ; pong_tick(NULL, NULL); assert(pong_report_pending == 3);
	pong_report_work(); assert(pong_report_pending == 0);
	clock_now = pong_wdt_armed + 99 * FREQ; pong_usb_contact(true);                         /* somebody at the cable: the end waits */
	clock_now = pong_wdt_armed + 101 * FREQ; pong_tick(NULL, NULL); assert(asked(0x84000009) == 0 && pong_wdt_on);
	pong_usb_contact(false); call_count = 0; pong_tick(NULL, NULL);
	assert(asked(pet) == 0 && asked(0xc4000012) == 1 && asked(0x84000009) == 1 && !pong_wdt_on);
	assert(calls[1].x[0] == 0xc4000012 && calls[2].x[0] == 0x84000009);                     /* the warm way first */
	pong_usb_contact(true); assert(pong_usb_active()); clock_now += 119 * FREQ; assert(pong_usb_active());
	clock_now += 2 * FREQ; assert(!pong_usb_active());                                      /* an image for tests: two minutes */
	const uint64_t span = pong_wdt_span; pong_wdt_span = 31536000ull * FREQ; pong_wdt_on = true; call_count = 0;
	assert(pong_usb_active());                                                              /* a desktop: the cable may be out */
	for (int i = 0; i < 300; i++) { clock_now += FREQ; pong_tick(NULL, NULL); }
	assert(pong_usb_active() && asked(pet) == 300 && asked(0x84000009) == 0 && asked(0xc4000012) == 0 && pong_wdt_on);
	pong_wdt_span = span; pong_wdt_on = false; assert(!pong_usb_active());
	arguments[5].name = "pong-panic-reset"; arguments[5].value = 2; call_count = 0;
	/* The clock of this test moves by one tick per look, so give the wait a small second. */
	pong_freq = 1000; pong_panic_reset(); pong_panic_reset(); assert(asked(0x84000009) == 1);
	pong_smp_line("late\n"); read_text(); assert(!strstr(text, "late"));
}

int main(void)
{
	struct sigaction a = {.sa_sigaction = firmware, .sa_flags = SA_SIGINFO}; sigaction(SIGILL, &a, NULL);
	said = calloc(4 * CAP, 1); srand(1);
	start(); writing(); snapshots(); waking(); together(); panic_record(); watchdog();
	for (size_t i = 0; i < 16384; i++) assert(memory[i] == 0xa5 && memory[sizeof memory - 1 - i] == 0xa5);
	printf("16 rings, %llu characters, 256 panic capsules, watchdog and reader: as written\n", pong_log_bytes);
}
