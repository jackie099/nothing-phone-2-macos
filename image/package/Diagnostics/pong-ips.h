// SPDX-License-Identifier: BSD-2-Clause-Patent
// Local helpers for pong-health.c. Read only regular WindowServer reports.
// Keep the owner binary libSystem-only. IPS can contain a metadata JSON object
// and a second, multiline JSON object. Walk bounded slices, keeping raw JSON
// escapes and decimal offsets intact. No NUL termination of fields required.
struct json { const char *p; int n; };
#define FIELD(j) (j).n, (j).p
static const struct json missing = { "", 0 };

static const char *space(const char *p, const char *last)
{
	while (p < last && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
	return p;
}

static struct json value(const char *p, const char *last)
{
	p = space(p, last);
	const char *start = p;
	char closer[64];
	int level = 0, quoted = 0;
	while (p < last) {
		char c = *p++;
		if (quoted) {
			if (c == '\\' && p < last) p++;
			else if (c == '"') quoted = 0;
		} else if (c == '"') {
			quoted = 1;
		} else if (c == '[' || c == '{') {
			if (level == (int)sizeof(closer)) return missing;
			closer[level++] = c == '[' ? ']' : '}';
		} else if (c == ']' || c == '}') {
			if (level == 0 || closer[--level] != c) return missing;
		} else if (level == 0) {
			if (c <= ' ' || c == ',' || c == ':') return missing;
			while (p < last && *p > ' ' && *p != ',' && *p != '}' && *p != ']') p++;
		}
		if (!level && !quoted) return (struct json){ start, (int)(p - start) };
	}
	return missing; /* partial write */
}

static struct json item(struct json j, const char *key, int index)
{
	if (j.n < 2 || j.p[0] != (key ? '{' : '[')) return missing;
	const char *p = j.p + 1, *last = j.p + j.n - 1;
	while (p < last) {
		struct json k = missing;
		if (key) {
			k = value(p, last);
			if (k.n < 2 || *k.p != '"') break;
			p = space(k.p + k.n, last);
			if (p == last || *p++ != ':') break;
		}
		struct json v = value(p, last);
		if (!v.n) break;
		if (key ? (k.n == (int)strlen(key) + 2 && !memcmp(k.p + 1, key, k.n - 2)) : index-- == 0) return v;
		p = space(v.p + v.n, last);
		if (p == last || *p++ != ',') break;
	}
	return missing;
}

static struct json get(struct json j, const char *key) { return item(j, key, 0); }

static int index_of_field(struct json j, const char *key)
{
	struct json v = get(j, key);
	if (!v.n || v.n > 6) return -1;
	int index = 0;
	for (int i = 0; i < v.n; i++) {
		if (v.p[i] < '0' || v.p[i] > '9') return -1;
		index = index * 10 + (v.p[i] - '0');
	}
	return index;
}

/* Stream arrays once for sequential access, including when the first thread
 * has a large state object. Missing or torn fields cannot consume the budget. */
static struct json next_entry(const char **cursor, const char *last)
{
	const char *p = *cursor;
	if (p >= last || (*p != '[' && *p != ',')) return missing;
	struct json j = value(p + 1, last);
	if (j.n) *cursor = space(j.p + j.n, last);
	return j;
}

static void field(struct json j, const char *key, int cap)
{
	struct json v = get(j, key);
	if (!v.n) return;
	if (v.n > cap) {
		v.n = cap;
		clipped = 1;
		append("%s=%.*s...\n", key, FIELD(v));
	} else append("%s=%.*s\n", key, FIELD(v));
}

/* Firmlinks, Retired and copied reports can expose one incident under
 * several names and even several inodes. Keep identities only on success. */
struct incident {
	char id[96], capture[96];
	int pid;
};
static struct incident saved[2];
static int reports;

static void identify(struct incident *id, struct json metadata, struct json j)
{
	struct json uuid = get(j, "incident"), time = get(j, "captureTime");
	if (!uuid.n) uuid = get(metadata, "incident_id");
	if (uuid.n > 2 && *uuid.p == '"' && (size_t)uuid.n < sizeof(id->id))
		memcpy(id->id, uuid.p, uuid.n);
	if (time.n > 2 && *time.p == '"' && (size_t)time.n < sizeof(id->capture))
		memcpy(id->capture, time.p, time.n);
	id->pid = index_of_field(j, "pid");
}

static int summarize(const char *buf, size_t size, struct incident *id)
{
	const char *last = buf + size;
	struct json metadata = value(buf, last), j = metadata;
	if (j.n && space(j.p + j.n, last) < last) j = value(j.p + j.n, last);
	if (!j.n || *j.p != '{') return EINVAL;
	identify(id, metadata, j);
	for (int i = 0; i < reports; i++) {
		if (id->id[0] && !strcasecmp(id->id, saved[i].id)) return EALREADY;
		if (id->pid > 0 && id->pid == saved[i].pid && !strcmp(id->capture, saved[i].capture))
			return EALREADY;
	}
	struct json threads = get(j, "threads"), images = get(j, "usedImages");
	int fault = index_of_field(j, "faultingThread");
	struct json thread = missing;
	const char *p = threads.p;
	for (int i = 0; i < 4096; i++) {
		struct json t = next_entry(&p, threads.p + threads.n);
		if (!t.n) break;
		struct json trigger = get(t, "triggered");
		if (i == fault) thread = t;
		if (trigger.n == 4 && !memcmp(trigger.p, "true", 4)) {
			fault = i;
			thread = t;
			break;
		}
	}
	field(j, "procLaunch", 96);
	field(j, "captureTime", 96);
	field(j, "pid", 32);
	/* Read the SkyLight entry independently of the whole object's cap.
	 * An abort alone is not evidence of the text of an annotation. */
	field(get(j, "asi"), "SkyLight", 1536);
	field(get(j, "applicationSpecificInformation"), "SkyLight", 1536);
	field(get(j, "crashReporterAnnotations"), "SkyLight", 1536);
	field(j, "exception", 768);
	field(j, "termination", 1024);
	field(j, "asi", 2048);
	field(j, "asiBacktraces", 512);
	field(j, "applicationSpecificInformation", 512);
	field(j, "abortCause", 256);
	field(j, "faultingThread", 24);
	if (!thread.n) {
		append("no faulting or triggered thread\n");
		field(j, "lastExceptionBacktrace", 2048);
		return ENODATA;
	}
	append("crashed thread %d\n", fault);
	field(thread, "name", 128);
	field(thread, "queue", 128);
	struct json frames = get(thread, "frames");
	p = frames.p;
	int refs[128], count = 0;
	for (int i = 0; used < limit; i++) {
		struct json f = next_entry(&p, frames.p + frames.n);
		if (!f.n) {
			if (i) return 0;
			append("no frames\n");
			return ENODATA;
		}
		if (i == 128) break;
		int idx = index_of_field(f, "imageIndex");
		struct json offset = get(f, "imageOffset"), symbol = get(f, "symbol"), delta = get(f, "symbolLocation");
		int k = 0;
		while (k < count && refs[k] != idx) k++;
		if (idx >= 0 && k == count) {
			refs[count++] = idx;
			struct json img = item(images, NULL, idx);
			append("image[%d] %.*s\n", idx, img.n > 640 ? 640 : img.n, img.p);
			if (img.n > 640) clipped = 1;
		}
		append("#%d [%d]+%.*s", i, idx, FIELD(offset));
		if (symbol.n) {
			append(" %.*s", symbol.n > 256 ? 256 : symbol.n, symbol.p);
			if (symbol.n > 256) clipped = 1;
			if (delta.n) append("+%.*s", FIELD(delta));
		}
		append("\n");
	}
	clipped = 1;
	return 0;
}

static const char *const report_dirs[] = {
	"/Library/Logs/DiagnosticReports",
	"/Library/Logs/DiagnosticReports/Retired",
	"/private/var/db/DiagnosticReports",
	"/private/var/db/DiagnosticReports/Retired",
	"/private/var/root/Library/Logs/DiagnosticReports",
	"/private/var/log/DiagnosticReports",
	"/Library/Logs/CrashReporter",
	"/System/Volumes/Data/Library/Logs/DiagnosticReports",
};
struct candidate {
	char path[PATH_MAX];
	ino_t ino;
	struct timespec mtime;
};
static ino_t seen[2];

static int newer(const struct candidate *a, const struct candidate *b)
{
	if (a->mtime.tv_sec != b->mtime.tv_sec) return a->mtime.tv_sec > b->mtime.tv_sec;
	if (a->mtime.tv_nsec != b->mtime.tv_nsec) return a->mtime.tv_nsec > b->mtime.tv_nsec;
	return strcmp(a->path, b->path) > 0;
}

static int read_ips(const struct candidate *c, struct incident *id)
{
	static char buf[4 * 1024 * KIB];
	int fd = open(c->path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
	if (fd < 0) return errno;
	struct stat st;
	int rc = 0;
	if (fstat(fd, &st)) rc = errno;
	else if (!S_ISREG(st.st_mode) || st.st_ino != c->ino) rc = EINVAL;
	else if (st.st_size > (off_t)sizeof(buf)) rc = EFBIG;
	else {
		size_t len = 0;
		while (len < (size_t)st.st_size) {
			ssize_t n = read(fd, buf + len, st.st_size - len);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) {
				rc = n < 0 ? errno : EIO;
				break;
			}
			len += n;
		}
		if (!rc) rc = summarize(buf, len, id);
	}
	close(fd);
	return rc;
}

/* Select the newest unseen file, falling back past a report still being
 * written. Deduplicate firmlink aliases and moves to Retired by inode on Data.
 * Always scan beyond the bounded directory listing for matches. */
static void scan_reports(int list)
{
	if (reports >= 2 && !list) return;
	struct candidate best[4] = { 0 };
	ino_t dirs[sizeof(report_dirs)/sizeof(*report_dirs)];
	size_t ndirs = 0;
	if (list) begin(1536);
	for (size_t i = 0; i < sizeof(report_dirs)/sizeof(*report_dirs); i++) {
		const char *dir = report_dirs[i];
		DIR *d = opendir(dir);
		if (!d) {
			if (list) append("%s errno=%d\n", dir, errno);
			continue;
		}
		struct stat ds;
		if (fstat(dirfd(d), &ds) == 0) {
			size_t k = 0;
			while (k < ndirs && dirs[k] != ds.st_ino) k++;
			if (k < ndirs) {
				closedir(d);
				continue;
			}
			dirs[ndirs++] = ds.st_ino;
		}
		if (list) append("%s/\n", dir);
		struct dirent *e;
		while ((e = readdir(d))) {
			const char *name = e->d_name;
			if (name[0] == '.') continue;
			if (list) append("  %s\n", name);
			if (strncasecmp(name, "WindowServer", 12) || !strcasestr(name, ".ips")) continue;
			struct stat st;
			if (fstatat(dirfd(d), name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) continue;
			struct candidate c = { .ino = st.st_ino, .mtime = st.st_mtimespec };
			if (snprintf(c.path, sizeof(c.path), "%s/%s", dir, name) >= (int)sizeof(c.path)) continue;
			if (c.ino == seen[0] || c.ino == seen[1]) continue;
			int k = 0;
			while (k < 4 && best[k].ino != c.ino) k++;
			if (k < 4) continue;
			for (k = 0; k < 4; k++) {
				if (!best[k].ino || newer(&c, &best[k])) {
					for (int l = 3; l > k; l--) best[l] = best[l-1];
					best[k] = c;
					break;
				}
			}
		}
		closedir(d);
	}
	if (list) end("reports", 0);
	if (reports >= 2) return;
	begin(16*KIB);
	int rc = ENOENT;
	for (int i = 0; i < 4 && best[i].ino; i++) {
		struct incident id = { 0 };
		used = clipped = 0;
		append("file=%s\n", best[i].path);
		rc = read_ips(&best[i], &id);
		if (!rc) {
			saved[reports] = id;
			seen[reports++] = best[i].ino;
			break;
		}
		if (rc == EALREADY) {
			used = 0;
			rc = ENOENT;
			continue;
		}
		if (used > 448) {
			used = 448;
			clipped = 1;
		}
		append("report error=%d\n", rc);
	}
	if (!rc || list) {
		if (rc && !used) append("no new WindowServer .ips\n");
		end("ips-ws", -rc);
	}
}
