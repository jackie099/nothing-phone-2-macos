// SPDX-License-Identifier: BSD-2-Clause-Patent
// One serial worker alongside the normal v5 probes. Only USB can fill
// kern.pong_run. No terminal, stdin or inherited probe descriptors.
#include <pthread.h>

struct pong_run {
	uint32_t id, seconds;
	char line[512];
};
_Static_assert(sizeof(struct pong_run) == 520, "kern.pong_run ABI");
enum { RUN_CAP = 32768, RUN_CHUNK = 224 };

static int run_write(int fd, const char *buf, size_t size, uint64_t until)
{
	while (size && uptime_ms() < until) {
		ssize_t n = write(fd, buf, size);
		if (n > 0) {
			buf += n;
			size -= n;
		} else if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
			usleep(5000);
		} else return 0;
	}
	return !size;
}

/* One printable record per read. Escape controls and backslashes so even
 * binary data cannot inject a command boundary into the console stream. */
static int run_chunk(int fd, uint32_t id, const unsigned char *data, size_t len, uint64_t until)
{
	static const char hex[] = "0123456789abcdef";
	char line[4 * RUN_CHUNK + 64];
	size_t at = snprintf(line, sizeof(line), "pong-run: out %u ", id);
	for (size_t i = 0; i < len; ++i) {
		unsigned char c = data[i];
		if (c >= 32 && c <= 126 && c != '\\') {
			line[at++] = c;
			continue;
		}
		line[at++] = '\\';
		if (c == '\n') line[at++] = 'n';
		else if (c == '\t') line[at++] = 't';
		else if (c == '\\') line[at++] = '\\';
		else {
			line[at++] = 'x';
			line[at++] = hex[c >> 4];
			line[at++] = hex[c & 15];
		}
	}
	line[at++] = '\n';
	return run_write(fd, line, at, until);
}

static int run_spawn(pid_t *pid, int *reader, char *cmd)
{
	int p[2];
	if (pipe(p)) return errno;
	posix_spawn_file_actions_t fa;
	posix_spawnattr_t attr;
	int rc = posix_spawn_file_actions_init(&fa);
	if (!rc) {
		rc = posix_spawnattr_init(&attr);
		if (!rc) {
			if (fcntl(p[0], F_SETFL, O_NONBLOCK) < 0) rc = errno;
			if (!rc) rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT);
			if (!rc) rc = posix_spawnattr_setpgroup(&attr, 0);
			if (!rc) rc = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
			if (!rc) rc = posix_spawn_file_actions_adddup2(&fa, p[1], 1);
			if (!rc) rc = posix_spawn_file_actions_adddup2(&fa, p[1], 2);
			if (!rc) rc = posix_spawn_file_actions_addclose(&fa, p[1]);
			char *argv[] = { "/bin/sh", "-c", cmd, NULL };
			char *env[] = { "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "HOME=/var/root", "LC_ALL=C", NULL };
			if (!rc) rc = posix_spawn(pid, argv[0], &fa, &attr, argv, env);
			posix_spawnattr_destroy(&attr);
		}
		posix_spawn_file_actions_destroy(&fa);
	}
	close(p[1]);
	if (rc) close(p[0]);
	else *reader = p[0];
	return rc;
}

/* Do not reap the leader until pipe EOF. A pipeline may outlive it.
 * At timeout the unreaped pid still pins the process group number. */
static int run_capture(int fd, struct pong_run *job, uint64_t until, size_t *used, int *clipped)
{
	pid_t pid;
	int reader;
	int rc = run_spawn(&pid, &reader, job->line);
	if (rc) return -rc;
	int eof = 0;
	rc = 124;
	while (uptime_ms() < until) {
		if (eof) {
			int status;
			pid_t result = waitpid(pid, &status, WNOHANG);
			if (result == pid) {
				close(reader);
				return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
			}
			if (result < 0 && errno != EINTR) {
				rc = -errno;
				close(reader);
				return rc;
			}
			usleep(10000);
			continue;
		}
		unsigned char buf[RUN_CHUNK];
		ssize_t n = read(reader, buf, sizeof(buf));
		if (!n) {
			eof = 1;
		} else if (n < 0) {
			if (errno == EINTR) continue;
			if (errno != EAGAIN) { rc = -errno; break; }
			struct pollfd p = { .fd = reader, .events = POLLIN };
			(void)poll(&p, 1, 25);
		} else {
			size_t size = (size_t)n;
			if (size > RUN_CAP - *used) {
				size = RUN_CAP - *used;
				*clipped = 1;
			}
			if (size && !run_chunk(fd, job->id, buf, size, until)) {
				rc = uptime_ms() >= until ? 124 : -EIO;
				break;
			}
			*used += size;
			if (*clipped) { rc = 125; break; }
		}
	}
	(void)kill(-pid, SIGKILL);
	(void)kill(pid, SIGKILL);
	close(reader);
	uint64_t grace = uptime_ms() + 1000;
	while (uptime_ms() < grace) {
		pid_t result = waitpid(pid, NULL, WNOHANG);
		if (result == pid || (result < 0 && errno != EINTR)) break;
		usleep(10000);
	}
	return rc;
}

static void run_one(int fd, struct pong_run *job)
{
	char line[160];
	uint64_t start = uptime_ms(), until = start + job->seconds * 1000ULL;
	size_t bytes = 0;
	int clipped = 0;
	int n = snprintf(line, sizeof(line), "\npong-run: begin %u\n", job->id);
	if (!run_write(fd, line, n, until)) return;
	int rc = run_capture(fd, job, until, &bytes, &clipped);
	n = snprintf(line, sizeof(line), "\npong-run: end %u rc=%d bytes=%zu truncated=%d dt=%llums\n",
	    job->id, rc, bytes, clipped, uptime_ms() - start);
	(void)run_write(fd, line, n, uptime_ms() + 1000);
}

static void *run_loop(void *arg)
{
	(void)arg;
	int fd = -1, ready = 0;
	for (;;) {
		if (fd < 0) fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
		struct pong_run job;
		size_t size = sizeof(job);
		if (fd < 0 || sysctlbyname("kern.pong_run", &job, &size, NULL, 0)) {
			if (fd >= 0) close(fd);
			fd = -1;
			ready = 0;
			usleep(500000);
			continue;
		}
		if (!ready) {
			const char line[] = "\npong-run: ready poll=150ms cap=32768\n";
			ready = run_write(fd, line, sizeof(line) - 1, uptime_ms() + 500);
		}
		if (size == sizeof(job) && job.id && job.seconds && job.seconds <= 300 &&
		    job.line[0] && memchr(job.line, 0, sizeof(job.line))) {
			run_one(fd, &job);
		} else usleep(150000);
	}
}
