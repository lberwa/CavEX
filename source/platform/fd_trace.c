/*
	Copyright (c) 2026 lberwa

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

/* Handle leak hunting on the Wii (build with FD_TRACE=1). The linker routes
 * every fopen/fclose/fread/fwrite/open/close/socket/accept/opendir/closedir
 * of the whole program (libraries included) through these wrappers. Each
 * open and close is reported with SYS_Report (Dolphin shows it in its log as
 * OSREPORT): what, mode, handle, the calling address (turn it into file and
 * line with addr2line -e boot.elf), the thread, bytes moved and the number
 * of open handles. When an open fails, all open handles are listed with the
 * place that opened them. */

#if defined(PLATFORM_WII) && defined(FD_TRACE)

/* fileno() is POSIX, hidden by -std=c99 */
#define _DEFAULT_SOURCE

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#include <ogc/lwp.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/mutex.h>
#include <ogc/system.h>

FILE* __real_fopen(const char* path, const char* mode);
int __real_fclose(FILE* f);
size_t __real_fread(void* buf, size_t size, size_t n, FILE* f);
size_t __real_fwrite(const void* buf, size_t size, size_t n, FILE* f);
int __real_open(const char* path, int flags, int mode);
int __real_close(int fd);
int __real_socket(int domain, int type, int protocol);
int __real_accept(int fd, struct sockaddr* addr, socklen_t* len);
DIR* __real_opendir(const char* path);
int __real_closedir(DIR* d);

enum kind { K_FILE, K_FD, K_SOCKET, K_DIR };
static const char* kind_name[] = {"file", "fd", "socket", "dir"};

struct entry {
	bool used;
	enum kind kind;
	void* ptr; /* FILE* or DIR* */
	int fd;    /* open/socket/accept */
	void* caller;
	lwp_t thread;
	u64 opened;
	unsigned long read, written;
	char what[72];
};

#define MAX_ENTRIES 160
static struct entry table[MAX_ENTRIES];
static int live[4], peak;
static unsigned long opens, closes, failures;
static mutex_t lock = LWP_MUTEX_NULL;
static volatile int lock_state; /* 0 none, 1 creating, 2 ready */

static void take(void) {
	if(lock_state != 2) {
		/* first use, maybe before main: only one thread creates the lock */
		u32 level = IRQ_Disable();
		bool mine = lock_state == 0;
		if(mine)
			lock_state = 1;
		IRQ_Restore(level);
		if(mine) {
			LWP_MutexInit(&lock, true);
			lock_state = 2;
		}
		while(lock_state != 2)
			LWP_YieldThread();
	}
	LWP_MutexLock(lock);
}

static void give(void) {
	LWP_MutexUnlock(lock);
}

static int total(void) {
	return live[0] + live[1] + live[2] + live[3];
}

static const char* base(const char* p) {
	const char* s = strrchr(p, '/');
	return s ? s + 1 : p;
}

static void dump_open(void) {
	u64 now = gettime();
	SYS_Report("[FD] --- %d open handles (files %d, fds %d, sockets %d, "
			   "dirs %d) ---\n",
			   total(), live[K_FILE], live[K_FD], live[K_SOCKET], live[K_DIR]);
	for(int i = 0; i < MAX_ENTRIES; i++) {
		struct entry* e = table + i;
		if(!e->used)
			continue;
		SYS_Report("[FD]   %-6s fd %3d %-40s by %p thr %08x open %lu ms "
				   "r %lu w %lu\n",
				   kind_name[e->kind], e->fd, e->what, e->caller,
				   (unsigned)e->thread,
				   (unsigned long)diff_msec(e->opened, now), e->read,
				   e->written);
	}
	SYS_Report("[FD] --- end ---\n");
}

static void add(enum kind k, void* ptr, int fd, const char* what,
				void* caller) {
	opens++;
	int i = 0;
	while(i < MAX_ENTRIES && table[i].used)
		i++;
	live[k]++;
	if(total() > peak)
		peak = total();
	if(i < MAX_ENTRIES) {
		struct entry* e = table + i;
		*e = (struct entry) {
			.used = true,
			.kind = k,
			.ptr = ptr,
			.fd = fd,
			.caller = caller,
			.thread = LWP_GetSelf(),
			.opened = gettime(),
		};
		snprintf(e->what, sizeof(e->what), "%s", what);
	}
	SYS_Report("[FD] + %-6s fd %3d %-40s by %p thr %08x | open %d "
			   "(f%d d%d s%d dir%d) peak %d\n",
			   kind_name[k], fd, what, caller, (unsigned)LWP_GetSelf(),
			   total(), live[K_FILE], live[K_FD], live[K_SOCKET], live[K_DIR],
			   peak);
}

static struct entry* find_ptr(void* ptr) {
	for(int i = 0; i < MAX_ENTRIES; i++)
		if(table[i].used && table[i].ptr == ptr)
			return table + i;
	return NULL;
}

static struct entry* find_fd(int fd) {
	for(int i = 0; i < MAX_ENTRIES; i++)
		if(table[i].used && !table[i].ptr && table[i].fd == fd)
			return table + i;
	return NULL;
}

static void drop(struct entry* e, int result, void* caller, const char* how,
				 int fd) {
	closes++;
	if(!e) {
		SYS_Report("[FD] - %s fd %d NOT TRACKED -> %d by %p thr %08x\n", how,
				   fd, result, caller, (unsigned)LWP_GetSelf());
		return;
	}
	live[e->kind]--;
	SYS_Report("[FD] - %-6s fd %3d %-40s by %p (opened by %p) %lu ms r %lu "
			   "w %lu -> %d | open %d\n",
			   kind_name[e->kind], e->fd, e->what, caller, e->caller,
			   (unsigned long)diff_msec(e->opened, gettime()), e->read,
			   e->written, result, total());
	e->used = false;
}

static void failed(const char* what, const char* detail, void* caller) {
	failures++;
	SYS_Report("[FD] ! %s %s FAILED errno %d (%s) by %p thr %08x | open %d, "
			   "%lu opens %lu closes %lu failures\n",
			   what, detail, errno, strerror(errno), caller,
			   (unsigned)LWP_GetSelf(), total(), opens, closes, failures);
	/* list the holders, but not on every failure of a long streak */
	if(failures <= 3 || failures % 50 == 0)
		dump_open();
}

FILE* __wrap_fopen(const char* path, const char* mode) {
	void* caller = __builtin_return_address(0);
	FILE* f = __real_fopen(path, mode);
	int err = errno;
	take();
	char what[72];
	snprintf(what, sizeof(what), "%s [%s]", path ? base(path) : "?",
			 mode ? mode : "?");
	if(f)
		add(K_FILE, f, fileno(f), what, caller);
	else {
		errno = err;
		failed("fopen", path ? path : "?", caller);
	}
	give();
	errno = err;
	return f;
}

int __wrap_fclose(FILE* f) {
	void* caller = __builtin_return_address(0);
	take();
	struct entry* e = find_ptr(f);
	int fd = f ? fileno(f) : -1;
	give();
	int r = __real_fclose(f);
	int err = errno;
	take();
	if(e && e->used && e->ptr == f)
		drop(e, r, caller, "fclose", fd);
	else
		drop(NULL, r, caller, "fclose", fd);
	give();
	errno = err;
	return r;
}

size_t __wrap_fread(void* buf, size_t size, size_t n, FILE* f) {
	size_t r = __real_fread(buf, size, n, f);
	take();
	struct entry* e = find_ptr(f);
	if(e)
		e->read += (unsigned long)(r * size);
	give();
	return r;
}

size_t __wrap_fwrite(const void* buf, size_t size, size_t n, FILE* f) {
	size_t r = __real_fwrite(buf, size, n, f);
	take();
	struct entry* e = find_ptr(f);
	if(e)
		e->written += (unsigned long)(r * size);
	give();
	return r;
}

int __wrap_open(const char* path, int flags, int mode) {
	void* caller = __builtin_return_address(0);
	int fd = __real_open(path, flags, mode);
	int err = errno;
	take();
	char what[72];
	snprintf(what, sizeof(what), "%s [flags %x]", path ? base(path) : "?",
			 flags);
	if(fd >= 0)
		add(K_FD, NULL, fd, what, caller);
	else {
		errno = err;
		failed("open", path ? path : "?", caller);
	}
	give();
	errno = err;
	return fd;
}

int __wrap_close(int fd) {
	void* caller = __builtin_return_address(0);
	int r = __real_close(fd);
	int err = errno;
	take();
	drop(find_fd(fd), r, caller, "close", fd);
	give();
	errno = err;
	return r;
}

int __wrap_socket(int domain, int type, int protocol) {
	void* caller = __builtin_return_address(0);
	int fd = __real_socket(domain, type, protocol);
	int err = errno;
	take();
	char what[72];
	snprintf(what, sizeof(what), "socket %s",
			 type == SOCK_DGRAM ? "udp" : "tcp");
	if(fd >= 0)
		add(K_SOCKET, NULL, fd, what, caller);
	else {
		errno = err;
		failed("socket", type == SOCK_DGRAM ? "udp" : "tcp", caller);
	}
	give();
	errno = err;
	return fd;
}

int __wrap_accept(int fd, struct sockaddr* addr, socklen_t* len) {
	void* caller = __builtin_return_address(0);
	int r = __real_accept(fd, addr, len);
	int err = errno;
	take();
	if(r >= 0) {
		char what[72];
		snprintf(what, sizeof(what), "accepted on fd %d", fd);
		add(K_SOCKET, NULL, r, what, caller);
	} else if(err != EAGAIN && err != EWOULDBLOCK) {
		errno = err;
		failed("accept", "", caller);
	}
	give();
	errno = err;
	return r;
}

DIR* __wrap_opendir(const char* path) {
	void* caller = __builtin_return_address(0);
	DIR* d = __real_opendir(path);
	int err = errno;
	take();
	char what[72];
	snprintf(what, sizeof(what), "dir %s", path ? path : "?");
	if(d)
		add(K_DIR, d, -1, what, caller);
	else {
		errno = err;
		failed("opendir", path ? path : "?", caller);
	}
	give();
	errno = err;
	return d;
}

int __wrap_closedir(DIR* d) {
	void* caller = __builtin_return_address(0);
	take();
	struct entry* e = find_ptr(d);
	give();
	int r = __real_closedir(d);
	int err = errno;
	take();
	drop(e && e->used && e->ptr == d ? e : NULL, r, caller, "closedir", -1);
	give();
	errno = err;
	return r;
}

#endif
