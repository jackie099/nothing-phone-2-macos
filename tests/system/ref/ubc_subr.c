/*
 * Copyright (c) 2000-2021 Apple Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 *
 */
/* Changed in December 2026 for the test of the port to the Nothing Phone (2): not the file as Apple published it (XNU 12377.121.6). */
/* Lines 7016 to 7387 of bsd/kern/ubc_subr.c as UniXNU 45d3308 patches it (profiles/os/macos-27.3-26C5035r/patches/xnu-12377/
 * cshash-timebase-fixup-revalidation.patch). The whole file has the SHA-256 160bb2af3b06856f..., which the build pins (sources.json). It calls
 * ml_timebase_user_scaled() of our machine_routines.c. */
#define CS_TEXT_FIXUP_MAX 32
#define CS_TEXT_FIXUP_BYTES 16
struct cs_text_fixup {
	char            name[64];
	uint64_t        offset;
	uint8_t         original[CS_TEXT_FIXUP_BYTES];
	uint8_t         replacement[CS_TEXT_FIXUP_BYTES];
	uint32_t        length;
};
static TUNABLE_STR(cs_text_fixup_arg0, 160, "text-fixup0", "");
static TUNABLE_STR(cs_text_fixup_arg1, 160, "text-fixup1", "");
static TUNABLE_STR(cs_text_fixup_arg2, 160, "text-fixup2", "");
static TUNABLE_STR(cs_text_fixup_arg3, 160, "text-fixup3", "");
static TUNABLE_STR(cs_text_fixup_arg4, 160, "text-fixup4", "");
static TUNABLE_STR(cs_text_fixup_arg5, 160, "text-fixup5", "");
static TUNABLE_STR(cs_text_fixup_arg6, 160, "text-fixup6", "");
static TUNABLE_STR(cs_text_fixup_arg7, 160, "text-fixup7", "");
static struct cs_text_fixup cs_text_fixups[CS_TEXT_FIXUP_MAX];
static uint32_t cs_text_fixup_count;
uint32_t cs_text_fixup_parsed;
uint32_t cs_text_fixup_applied;

static int
cs_text_fixup_hex(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

/* Hex bytes up to the next ',' or the end; returns the count or 0 on a malformed field. */
static uint32_t
cs_text_fixup_bytes(const char **cursor, uint8_t *out)
{
	const char *s = *cursor;
	uint32_t n = 0;
	while (*s && *s != ',') {
		int hi = cs_text_fixup_hex(s[0]), lo = s[1] ? cs_text_fixup_hex(s[1]) : -1;
		if (hi < 0 || lo < 0 || n == CS_TEXT_FIXUP_BYTES) {
			return 0;
		}
		out[n++] = (uint8_t)(hi << 4 | lo);
		s += 2;
	}
	*cursor = *s ? s + 1 : s;
	return n;
}

static bool
cs_text_fixup_parse(const char *arg, struct cs_text_fixup *f)
{
	const char *comma = strchr(arg, ',');
	if (comma == NULL || comma == arg || (size_t)(comma - arg) >= sizeof(f->name)) {
		return false;
	}
	strlcpy(f->name, arg, (size_t)(comma - arg) + 1);
	const char *s = comma + 1;
	f->offset = 0;
	for (; *s && *s != ','; s++) {
		int v = cs_text_fixup_hex(*s);
		if (v < 0) {
			return false;
		}
		f->offset = f->offset << 4 | (uint64_t)v;
	}
	if (*s++ != ',') {
		return false;
	}
	uint32_t n = cs_text_fixup_bytes(&s, f->original);
	if (n == 0 || cs_text_fixup_bytes(&s, f->replacement) != n || *s) {
		return false;
	}
	/* One page holds the whole fixup, so a single validated page carries it. */
	if ((f->offset & PAGE_MASK) + n > PAGE_SIZE) {
		return false;
	}
	f->length = n;
	return true;
}

static void
cs_text_fixup_init(void)
{
	DTEntry chosen;
	void const *table;
	unsigned int size;
	if (SecureDTLookupEntry(NULL, "/chosen", &chosen) == kSuccess &&
	    SecureDTGetProperty(chosen, "text-fixups", &table, &size) == kSuccess) {
		const char *s = table, *end = s + size;
		for (int i = 0; s < end && *s; i++) {
			char entry[160];
			size_t length = strnlen(s, (size_t)(end - s));
			if (length < sizeof(entry) && cs_text_fixup_count < CS_TEXT_FIXUP_MAX) {
				strlcpy(entry, s, length + 1);
				if (cs_text_fixup_parse(entry, &cs_text_fixups[cs_text_fixup_count])) {
					cs_text_fixup_count++;
				} else {
					printf("text-fixups[%d]: malformed, ignored\n", i);
				}
			} else {
				printf("text-fixups[%d]: too long or table full, ignored\n", i);
			}
			s += length + 1;
		}
	}
	const char *args[] = {
		cs_text_fixup_arg0, cs_text_fixup_arg1, cs_text_fixup_arg2, cs_text_fixup_arg3,
		cs_text_fixup_arg4, cs_text_fixup_arg5, cs_text_fixup_arg6, cs_text_fixup_arg7,
	};
	for (int i = 0; i < (int)(sizeof(args) / sizeof(args[0])); i++) {
		if (args[i][0] == '\0' || cs_text_fixup_count == CS_TEXT_FIXUP_MAX) {
			continue;
		}
		if (cs_text_fixup_parse(args[i], &cs_text_fixups[cs_text_fixup_count])) {
			cs_text_fixup_count++;
		} else {
			printf("text-fixup%d: malformed, ignored\n", i);
		}
	}
	cs_text_fixup_parsed = cs_text_fixup_count;
}
STARTUP(EARLY_BOOT, STARTUP_RANK_MIDDLE, cs_text_fixup_init);

/*
 * Match and restore the exact 10-word sequence written in place by ml_timebase_user_fixup()
 * (osfmk/arm64/machine_routines.c) when timebase-user=1 with a 5/4 scaled timebase.
 */
static bool
cs_timebase_fixup_match_at(memory_object_offset_t offset, const uint8_t *source,
    size_t length, size_t at)
{
#if defined(__arm64__) || defined(CS_TIMEBASE_FIXUP_HOST_TEST)
	static const uint32_t patched[10] = {
		0xd5033fdf, 0xf9400061, 0xd53be040, 0xf9400062, 0xeb02003f,
		0x54ffff81, 0x8b400800, 0x8b010000, 0xd65f03c0, 0xd53be0c0,
	};
	if (at > length || length - at < sizeof(patched)) {
		return false;
	}
	/* ml_timebase_user_fixup only rewrites whole 10-word routines inside one PAGE_SIZE page. */
	if (((uint64_t)(offset + at) & (uint64_t)PAGE_MASK) + sizeof(patched) > PAGE_SIZE) {
		return false;
	}
	uint32_t first_word = 0;
	memcpy(&first_word, source + at, sizeof(first_word));
	if (first_word != patched[0]) {
		return false;
	}
	return memcmp(source + at, patched, sizeof(patched)) == 0;
#else
	(void)offset;
	(void)source;
	(void)length;
	(void)at;
	return false;
#endif
}

static bool
cs_timebase_fixup_present(memory_object_offset_t offset, const uint8_t *source, size_t length)
{
#if defined(__arm64__) || defined(CS_TIMEBASE_FIXUP_HOST_TEST)
	extern bool ml_timebase_user_scaled(void);
	const size_t routine_bytes = 10 * sizeof(uint32_t);
	if (!ml_timebase_user_scaled() || length < routine_bytes) {
		return false;
	}
	const size_t rem = (size_t)(offset & 3ULL);
	const size_t first_at = rem == 0 ? 0 : 4 - rem;
	for (size_t at = first_at; at <= length - routine_bytes; at += sizeof(uint32_t)) {
		if (cs_timebase_fixup_match_at(offset, source, length, at)) {
			return true;
		}
	}
#else
	(void)offset;
	(void)source;
	(void)length;
#endif
	return false;
}

static void
cs_timebase_fixup_restore_window(memory_object_offset_t offset, const uint8_t *source,
    size_t length, size_t start, size_t part, uint8_t *snapshot)
{
#if defined(__arm64__) || defined(CS_TIMEBASE_FIXUP_HOST_TEST)
	static const uint32_t original_tail[3] = {
		0x8b010000, 0xd65f03c0, 0xf9400061,
	};
	const size_t routine_bytes = 10 * sizeof(uint32_t);
	const size_t tail_off = 6 * sizeof(uint32_t);
	const size_t tail_bytes = sizeof(original_tail);
	const size_t tail_end_off = tail_off + tail_bytes;
	if (length < routine_bytes) {
		return;
	}
	size_t scan_start = start > tail_end_off ? start - tail_end_off : 0;
	const size_t rem = (size_t)((offset + scan_start) & 3ULL);
	if (rem != 0) {
		scan_start += 4 - rem;
	}
	const size_t max_at = length - routine_bytes;
	const uint8_t *orig_tail = (const uint8_t *)original_tail;
	for (size_t at = scan_start;
	    at <= max_at && at + tail_off < start + part;
	    at += sizeof(uint32_t)) {
		if (at + tail_end_off <= start ||
		    !cs_timebase_fixup_match_at(offset, source, length, at)) {
			continue;
		}
		const size_t mod_start = at + tail_off;
		const size_t mod_end = at + tail_end_off;
		const size_t first = MAX(mod_start, start);
		const size_t last = MIN(mod_end, start + part);
		memcpy(snapshot + (first - start), orig_tail + (first - mod_start), last - first);
	}
#else
	(void)offset;
	(void)source;
	(void)length;
	(void)start;
	(void)part;
	(void)snapshot;
#endif
}

/*
 * Hash the signed bytes of a resident page without undoing its executable fixups. The same vnode pages can be
 * fetched again for a 16 KiB authentication or a 4 KiB revalidation. Only exact, configured replacement bytes
 * are substituted; every other byte still has to match the original signature. No allocation or vnode I/O is
 * permitted here: page validation holds VM object locks. The small snapshot also bounds kernel stack use.
 */
static void
cs_text_fixup_hash(struct vnode *vp, memory_object_offset_t offset, const void *data,
    size_t length, const struct cs_hash *md, union cs_hash_union *ctx)
{
	const uint8_t *source = data;
	uint8_t snapshot[256];
	bool affected = false;

	for (uint32_t i = 0; i < cs_text_fixup_count; i++) {
		const struct cs_text_fixup *f = &cs_text_fixups[i];
		if (vp == NULLVP || vp->v_name == NULL || strcmp(vp->v_name, f->name) != 0 ||
		    f->offset < offset || f->offset - offset > length ||
		    f->length > length - (f->offset - offset)) {
			continue;
		}
		if (memcmp(source + (f->offset - offset), f->replacement, f->length) == 0) {
			affected = true;
			break;
		}
	}
	const bool has_timebase_fixup = cs_timebase_fixup_present(offset, source, length);
	if (has_timebase_fixup) {
		affected = true;
	}
	if (!affected) {
		md->cs_update(ctx, source, length);
		return;
	}
	for (size_t start = 0; start < length;) {
		const size_t part = MIN(sizeof(snapshot), length - start);
		memcpy(snapshot, source + start, part);
		for (uint32_t i = 0; i < cs_text_fixup_count; i++) {
			const struct cs_text_fixup *f = &cs_text_fixups[i];
			if (vp == NULLVP || vp->v_name == NULL || strcmp(vp->v_name, f->name) != 0 ||
			    f->offset < offset || f->offset - offset > length ||
			    f->length > length - (f->offset - offset)) {
				continue;
			}
			const size_t at = (size_t)(f->offset - offset);
			if (at >= start + part || at + f->length <= start ||
			    memcmp(source + at, f->replacement, f->length) != 0) {
				continue;
			}
			const size_t first = MAX(at, start), last = MIN(at + f->length, start + part);
			memcpy(snapshot + (first - start), f->original + (first - at), last - first);
		}
		if (has_timebase_fixup) {
			cs_timebase_fixup_restore_window(offset, source, length, start, part, snapshot);
		}
		md->cs_update(ctx, snapshot, part);
		start += part;
	}
}

/* Return signed bytes for filesystem verification while resident text remains executable. */
void *
cs_text_fixup_signed_copy(struct vnode *vp, off_t offset, const void *data, size_t length)
{
	if (offset < 0) {
		return NULL;
	}
	uint8_t *snapshot = NULL;
	if (vp != NULLVP && vp->v_name != NULL) {
		for (uint32_t i = 0; i < cs_text_fixup_count; i++) {
			const struct cs_text_fixup *f = &cs_text_fixups[i];
			if (strcmp(vp->v_name, f->name) != 0 || f->offset < (uint64_t)offset ||
			    f->offset - (uint64_t)offset > length ||
			    f->length > length - (f->offset - (uint64_t)offset)) {
				continue;
			}
			const size_t at = (size_t)(f->offset - (uint64_t)offset);
			const uint8_t *source = snapshot ? snapshot : data;
			if (memcmp(source + at, f->replacement, f->length) != 0) {
				continue;
			}
			if (snapshot == NULL) {
				snapshot = kalloc_data(length, Z_WAITOK);
				if (snapshot == NULL) {
					return NULL;
				}
				memcpy(snapshot, data, length);
			}
			memcpy(snapshot + at, f->original, f->length);
		}
	}
	const uint8_t *tb_source = snapshot ? snapshot : (const uint8_t *)data;
	if (cs_timebase_fixup_present((memory_object_offset_t)offset, tb_source, length)) {
		if (snapshot == NULL) {
			snapshot = kalloc_data(length, Z_WAITOK);
			if (snapshot == NULL) {
				return NULL;
			}
			memcpy(snapshot, data, length);
			tb_source = snapshot;
		}
		cs_timebase_fixup_restore_window((memory_object_offset_t)offset, tb_source, length,
		    0, length, snapshot);
	}
	return snapshot;
}

/*
 * Applies the fixups that fall in this validated page of vp. kva is a writable kernel address of the page. Returns the
 * number of fixups written, so the caller makes the instruction cache coherent.
 */
uint32_t
cs_text_fixup_page(struct vnode *vp, memory_object_offset_t page_offset, void *kva)
{
	uint32_t written = 0;
	for (uint32_t i = 0; i < cs_text_fixup_count; i++) {
		const struct cs_text_fixup *f = &cs_text_fixups[i];
		if (f->offset < page_offset || f->offset + f->length > page_offset + PAGE_SIZE) {
			continue;
		}
		if (vp == NULLVP || vp->v_name == NULL || strcmp(vp->v_name, f->name) != 0) {
			continue;
		}
		uint8_t *at = (uint8_t *)kva + (f->offset - page_offset);
		if (memcmp(at, f->original, f->length) != 0) {
			continue;
		}
		memcpy(at, f->replacement, f->length);
		written++;
		extern void pong_metal_applied(uint64_t);
		pong_metal_applied(f->offset);
		if (os_atomic_inc(&cs_text_fixup_applied, relaxed) <= 16) {
			printf("text-fixup: %s+0x%llx (%u bytes) applied\n", f->name, f->offset, f->length);
		}
	}
	return written;
}

boolean_t
