/*
 * Corrections of signed text (bsd/kern/ubc_subr.c: text fixups; osfmk/arm64/machine_routines.c: the clock read without a system call).
 * The kernel changes a page after it was checked and has to accept the same page when it is checked again. The rule tested here: what goes
 * into the hash is the page as it lies in memory, with nothing replaced but exactly the bytes a correction wrote. So
 *   1. a corrected page gives the bytes of the file again, wherever the correction lies in the page and in the 256-byte pieces;
 *   2. every byte of the page goes into the hash once, and any other change of a page changes what is hashed.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

#undef PAGE_SIZE
#undef PAGE_MASK
#define PAGE_SIZE 16384
#define PAGE_MASK (PAGE_SIZE - 1)
typedef uint64_t memory_object_offset_t;
struct vnode { const char *v_name; };
#define NULLVP ((struct vnode *)0)
typedef const struct devicetree *DTEntry;
enum { kSuccess = 0 };
static const char *dt_table; static unsigned dt_size;
static int SecureDTLookupEntry(const void *from, const char *path, DTEntry *entry) { (void)from; (void)path; *entry = 0; return dt_table ? kSuccess : 1; }
static int SecureDTGetProperty(DTEntry e, const char *name, void const **value, unsigned *size) { (void)e; assert(!strcmp(name, "text-fixups")); *value = dt_table; *size = dt_size; return kSuccess; }
#define TUNABLE_STR(name, length, arg, value) char name[length] = value
#define STARTUP(...)
#define os_atomic_inc(p, order) (++*(p))
#define kalloc_data(size, flags) malloc(size)
#define Z_WAITOK 0
void pong_metal_applied(uint64_t offset) { (void)offset; }

union cs_hash_union { int unused; };
struct cs_hash { void (*cs_update)(void *, const void *, size_t); };
static uint8_t fed[PAGE_SIZE]; static size_t fed_length;
static void feed(void *ctx, const void *bytes, size_t length) { (void)ctx; assert(fed_length + length <= sizeof fed); memcpy(fed + fed_length, bytes, length); fed_length += length; }
static const struct cs_hash hash = {feed};

static bool PE_parse_boot_argn(const char *name, void *value, int size) { (void)size; assert(!strcmp(name, "timebase-user")); *(uint32_t *)value = 1; return true; }
uint32_t ml_timebase_scale_num = 5, ml_timebase_scale_den = 4;
#define printf(...) ((void)0)
#include "clock.inc"
#include "signing.inc"
#undef printf

static const uint32_t routine_words[10] = {0xd5033fdf, 0xf9400061, 0xd53be040, 0xf9400062, 0xeb02003f, 0x54ffff81, 0x8b010000, 0xd65f03c0, 0xf9400061, 0xd53be0c0};
static struct vnode file = {"libtest.dylib"}, other = {"other.dylib"};
static uint32_t file_page[PAGE_SIZE / 4], page[PAGE_SIZE / 4];
static long hashed;

/* What goes into the hash for this many bytes from this place of the page. */
static const uint8_t *hash_part(struct vnode *vp, uint64_t page_offset, size_t from, size_t length)
{
	union cs_hash_union ctx;
	fed_length = 0;
	cs_text_fixup_hash(vp, page_offset + from, (uint8_t *)page + from, length, &hash, &ctx);
	assert(fed_length == length);                           /* every byte once, none left out */
	hashed++;
	return fed;
}
static bool same_as_file(struct vnode *vp, uint64_t offset) { return !memcmp(hash_part(vp, offset, 0, PAGE_SIZE), file_page, PAGE_SIZE); }

static void one_table(const char *entry)
{
	cs_text_fixup_count = 0;
	memset(cs_text_fixups, 0, sizeof cs_text_fixups);
	dt_table = entry; dt_size = (unsigned)strlen(entry) + 1;
	cs_text_fixup_init();
}
static void random_page(void) { for (size_t i = 0; i < PAGE_SIZE / 4; i++) file_page[i] = (uint32_t)rand() ^ (uint32_t)rand() << 16; }

static void text(void)
{
	const uint64_t offset = 3 * PAGE_SIZE;
	for (int at = 0; at < PAGE_SIZE - 8; at += at < 1100 || at > PAGE_SIZE - 300 ? 1 : 241) {
		char entry[160];
		snprintf(entry, sizeof entry, "libtest.dylib,%llx,0011223344556677,8899aabbccddeeff", offset + at);
		one_table(entry);
		assert(cs_text_fixup_count == 1);
		random_page();
		memcpy((uint8_t *)file_page + at, "\x00\x11\x22\x33\x44\x55\x66\x77", 8);
		memcpy(page, file_page, sizeof page);
		assert(cs_text_fixup_page(&other, offset, page) == 0 && !memcmp(page, file_page, sizeof page));         /* another file */
		assert(cs_text_fixup_page(&file, offset + PAGE_SIZE, page) == 0 && !memcmp(page, file_page, sizeof page)); /* another page */
		assert(cs_text_fixup_page(&file, offset, page) == 1);
		assert(!memcmp((uint8_t *)page + at, "\x88\x99\xaa\xbb\xcc\xdd\xee\xff", 8));
		assert(same_as_file(&file, offset));
		assert(!same_as_file(&other, offset) && !same_as_file(&file, offset + PAGE_SIZE) && !same_as_file(NULLVP, offset));
		uint8_t *copy = cs_text_fixup_signed_copy(&file, (off_t)offset, page, PAGE_SIZE);
		assert(copy && !memcmp(copy, file_page, PAGE_SIZE)); free(copy);
		/* One wrong bit anywhere in the corrected bytes or beside them must not come out as the file. */
		for (int bit = (at - 8) * 8; bit < (at + 16) * 8; bit++) {
			if (bit < 0 || bit >= PAGE_SIZE * 8) continue;
			((uint8_t *)page)[bit / 8] ^= 1 << bit % 8;
			assert(!same_as_file(&file, offset));
			((uint8_t *)page)[bit / 8] ^= 1 << bit % 8;
		}
		/* A signature with 4 KiB pages: the parts, unless the correction crosses one, where the check has to fail and not to pass. */
		for (int part = 0; part < 4; part++) {
			const bool crossed = at / 4096 != (at + 7) / 4096 && (at / 4096 == part || (at + 7) / 4096 == part);
			assert(!memcmp(hash_part(&file, offset, part * 4096, 4096), (uint8_t *)file_page + part * 4096, 4096) == !crossed);
		}
	}
	one_table("");
}

static void clock_read(void)
{
	assert(ml_timebase_user_scaled());
	for (size_t at = 0; at + 10 <= PAGE_SIZE / 4; at += at < 200 || at > PAGE_SIZE / 4 - 90 ? 1 : 61) {
		random_page();
		memcpy(file_page + at, routine_words, sizeof routine_words);
		memcpy(page, file_page, sizeof page);
		assert(ml_timebase_user_fixup(page) == 1 && memcmp(page, file_page, sizeof page));
		assert(same_as_file(&file, 0) && same_as_file(NULLVP, 5 * PAGE_SIZE));
		uint8_t *copy = cs_text_fixup_signed_copy(NULLVP, 0, page, PAGE_SIZE);
		assert(copy && !memcmp(copy, file_page, PAGE_SIZE)); free(copy);
		for (size_t bit = at * 32; bit < (at + 10) * 32; bit++) {
			page[bit / 32] ^= 1u << bit % 32;
			assert(!same_as_file(&file, 0));
			page[bit / 32] ^= 1u << bit % 32;
		}
	}
	/* Two routines behind each other, and one that ends outside the page: that one is never touched. */
	random_page();
	memcpy(file_page + 60, routine_words, sizeof routine_words); memcpy(file_page + 70, routine_words, sizeof routine_words);
	memcpy(file_page + PAGE_SIZE / 4 - 9, routine_words, sizeof routine_words - 4);
	memcpy(page, file_page, sizeof page);
	assert(ml_timebase_user_fixup(page) == 2 && same_as_file(&file, 0));
	assert(!memcmp(page + PAGE_SIZE / 4 - 9, routine_words, sizeof routine_words - 4));
}

/* Any byte of a page with both corrections: changing it changes what is hashed at that place and nowhere else. */
static void every_byte(void)
{
	one_table("libtest.dylib,40fe,0011223344556677,8899aabbccddeeff");
	random_page();
	memcpy((uint8_t *)file_page + 0xfe, "\x00\x11\x22\x33\x44\x55\x66\x77", 8);
	memcpy(file_page + 500, routine_words, sizeof routine_words);
	memcpy(page, file_page, sizeof page);
	assert(cs_text_fixup_page(&file, PAGE_SIZE, page) == 1 && ml_timebase_user_fixup(page) == 1);
	assert(same_as_file(&file, PAGE_SIZE));
	for (size_t i = 0; i < PAGE_SIZE; i++) {
		((uint8_t *)page)[i] ^= 0x40;
		assert(!same_as_file(&file, PAGE_SIZE));
		const bool text = i >= 0xfe && i < 0x106, routine = i >= 2000 && i < 2040;
		if (!text && !routine) {
			fed[i] ^= 0x40;
			assert(!memcmp(fed, file_page, PAGE_SIZE));
		}
		((uint8_t *)page)[i] ^= 0x40;
	}
}

static void tables(void)
{
	static const char *const bad[] = {"libtest.dylib", ",10,00,11", "a,10,0,11", "a,10,00,1122", "a,10,0011,22", "a,10,,", "a,xy,00,11", "a,10,00,11,22", "a,10,0g,11",
	    "a,3fff,0011,2233", "a,10,0011223344556677889900112233445566,0011223344556677889900112233445566",
	    "0123456789012345678901234567890123456789012345678901234567890123,10,00,11"};
	for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) { one_table(bad[i]); assert(cs_text_fixup_count == 0); }
	one_table("012345678901234567890123456789012345678901234567890123456789012,3ffe,0aB1,1122");
	assert(cs_text_fixup_count == 1 && cs_text_fixups[0].offset == 0x3ffe && cs_text_fixups[0].length == 2 && cs_text_fixups[0].original[1] == 0xb1);
	char many[40 * 11];                                     /* 32 fit, the rest is left out */
	for (int i = 0; i < 40; i++) memcpy(many + i * 11, "a,10,00,11", 11);
	cs_text_fixup_count = 0; dt_table = many; dt_size = sizeof many; cs_text_fixup_init();
	assert(cs_text_fixup_count == CS_TEXT_FIXUP_MAX);
	one_table("");
}

int main(void)
{
	srand(1);
	tables(); text(); clock_read(); every_byte();
	printf("%ld pages hashed: a corrected page is the file again, every other change is seen\n", hashed);
}
