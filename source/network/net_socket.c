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

/* gethostbyname is only visible with BSD extensions under -std=c99 (newlib
 * and glibc both honour _DEFAULT_SOURCE) */
#define _DEFAULT_SOURCE

/* libogc's netinet/in.h uses an anonymous struct -> -Wpedantic noise that is
 * not ours to fix */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#pragma GCC diagnostic pop
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net_socket.h"

/* PC: a closed peer must not raise SIGPIPE. The Wii has no signals and IOS
 * rejects the (BSD) MSG_NOSIGNAL value libogc defines -> send() would fail
 * with EINVAL on every call, so never pass it there. */
#if defined(PLATFORM_WII) || !defined(MSG_NOSIGNAL)
#define NSOCK_SEND_FLAGS 0
#else
#define NSOCK_SEND_FLAGS MSG_NOSIGNAL
#endif

/* IOS (Wii) has its own flag value for non-blocking sockets and libogc's
 * fcntl() passes it through unchanged (newlib's O_NONBLOCK is 0x4000, IOS
 * expects 0x04). libogc's fcntl() also returns the raw negative IOS error
 * instead of -1/errno, so only "< 0" means failure. */
#ifdef PLATFORM_WII
#define NSOCK_O_NONBLOCK 0x04
#else
#define NSOCK_O_NONBLOCK O_NONBLOCK
#endif

/* description of the last failure, for the UI */
static char last_error[96] = "";

static void nsock_error(const char* what, int code) {
	snprintf(last_error, sizeof(last_error), "%s failed (%d: %s)", what, code,
			 strerror(code));
}

/* record errno of a failed call, close fd, return NSOCK_INVALID */
static int nsock_fail(int fd, const char* what) {
	nsock_error(what, errno);
	if(fd >= 0)
		close(fd);
	return NSOCK_INVALID;
}

const char* nsock_last_error(void) {
	return last_error[0] ? last_error : "no error";
}

static bool nsock_set_nonblocking(int fd) {
	int flags = fcntl(fd, F_GETFL, 0);
	if(flags < 0)
		flags = 0;
	int res = fcntl(fd, F_SETFL, flags | NSOCK_O_NONBLOCK);
	if(res < 0) {
		/* libogc returns the negative error itself, POSIX -1 + errno */
		nsock_error("fcntl(O_NONBLOCK)", res == -1 ? errno : -res);
		return false;
	}
	return true;
}

static void nsock_set_nodelay(int fd) {
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

static bool nsock_would_block(void) {
	return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

int nsock_listen(uint16_t port) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if(fd < 0)
		return nsock_fail(NSOCK_INVALID, "socket()");

	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_ANY);

	if(bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
		return nsock_fail(fd, "bind()");
	if(listen(fd, 8) < 0)
		return nsock_fail(fd, "listen()");
	if(!nsock_set_nonblocking(fd)) {
		close(fd);
		return NSOCK_INVALID;
	}
	return fd;
}

#ifdef PLATFORM_WII
#include <stdint.h>
#include <sys/iosupport.h>

int32_t net_accept(int32_t s, struct sockaddr* addr, socklen_t* addrlen);
int32_t net_close(int32_t s);

/* libogc's accept() takes a handle-table slot before asking IOS and does not
 * give it back when IOS has nothing to accept. Polled on a non-blocking
 * socket that loses a slot each time until no file or socket can be opened
 * any more. Same steps, but the slot is only taken for a real connection. */
static int wii_accept(int listen_fd, struct sockaddr* addr, socklen_t* len) {
	__handle* h = __get_handle(listen_fd);
	if(!h || !h->fileStruct) {
		errno = EBADF;
		return -1;
	}
	int32_t s = net_accept(*(int32_t*)h->fileStruct, addr, len);
	if(s < 0) {
		errno = -s;
		return -1;
	}
	int fd = __alloc_handle(h->device);
	__handle* nh = fd >= 0 ? __get_handle(fd) : NULL;
	if(!nh) {
		net_close(s);
		errno = ENFILE;
		return -1;
	}
	/* like libogc's socket(): the socket number lives right after the
	 * handle */
	nh->device = h->device;
	nh->fileStruct = ((char*)nh) + sizeof(__handle);
	*(int32_t*)nh->fileStruct = s;
	return fd;
}
#define accept wii_accept
#endif

int nsock_accept(int listen_fd, char* peer, size_t peer_size) {
	struct sockaddr_in addr;
	socklen_t addr_len = sizeof(addr);
	int fd = accept(listen_fd, (struct sockaddr*)&addr, &addr_len);
	if(fd < 0)
		return NSOCK_INVALID;

	if(!nsock_set_nonblocking(fd)) {
		close(fd);
		return NSOCK_INVALID;
	}
	nsock_set_nodelay(fd);

	if(peer && peer_size > 0) {
		uint32_t ip = ntohl(addr.sin_addr.s_addr);
		snprintf(peer, peer_size, "%u.%u.%u.%u:%u", (ip >> 24) & 0xFF,
				 (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF,
				 ntohs(addr.sin_port));
	}
	return fd;
}

/* host (dotted IPv4 or name) and port -> address; false if unknown */
static bool nsock_resolve(const char* host, uint16_t port,
						  struct sockaddr_in* addr) {
	memset(addr, 0, sizeof(*addr));
	addr->sin_family = AF_INET;
	addr->sin_port = htons(port);

	/* getaddrinfo is not implemented in libogc -> inet_pton / gethostbyname */
	if(inet_pton(AF_INET, host, &addr->sin_addr) != 1) {
		struct hostent* he = gethostbyname(host);
		if(!he || he->h_addrtype != AF_INET || !he->h_addr_list[0]) {
			snprintf(last_error, sizeof(last_error), "unknown host '%.40s'",
					 host);
			return false;
		}
		memcpy(&addr->sin_addr, he->h_addr_list[0], sizeof(addr->sin_addr));
	}
	return true;
}

int nsock_connect(const char* host, uint16_t port) {
	struct sockaddr_in addr;
	if(!nsock_resolve(host, port, &addr))
		return NSOCK_INVALID;

	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if(fd < 0)
		return nsock_fail(NSOCK_INVALID, "socket()");

	if(connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
		return nsock_fail(fd, "connect()");
	if(!nsock_set_nonblocking(fd)) {
		close(fd);
		return NSOCK_INVALID;
	}
	nsock_set_nodelay(fd);
	return fd;
}

int nsock_send(int fd, const void* data, size_t len) {
	if(len == 0)
		return NSOCK_WOULD_BLOCK;
	ssize_t n = send(fd, data, len, NSOCK_SEND_FLAGS);
	if(n > 0)
		return (int)n;
	if(n < 0 && nsock_would_block())
		return NSOCK_WOULD_BLOCK;
	if(n < 0)
		nsock_error("send()", errno);
	else
		snprintf(last_error, sizeof(last_error), "send() returned 0");
	return NSOCK_CLOSED;
}

static int nsock_recv_flags(int fd, void* data, size_t len, int flags) {
	if(len == 0)
		return NSOCK_WOULD_BLOCK;
	ssize_t n = recv(fd, data, len, flags);
	if(n > 0)
		return (int)n;
	if(n < 0 && nsock_would_block())
		return NSOCK_WOULD_BLOCK;
	if(n < 0)
		nsock_error("recv()", errno);
	else /* 0 = orderly shutdown by the peer */
		snprintf(last_error, sizeof(last_error), "closed by the other side");
	return NSOCK_CLOSED;
}

int nsock_recv(int fd, void* data, size_t len) {
	return nsock_recv_flags(fd, data, len, 0);
}

int nsock_peek(int fd, void* data, size_t len) {
	return nsock_recv_flags(fd, data, len, MSG_PEEK);
}

bool nsock_wait(const int* fds, const bool* want_write, int count,
				int timeout_ms) {
	struct pollfd stack_pfd[16];
	struct pollfd* pfd = stack_pfd;
	if(count > 16) {
		pfd = malloc(sizeof(*pfd) * (size_t)count);
		if(!pfd)
			return false;
	}
	for(int i = 0; i < count; i++) {
		pfd[i].fd = fds[i];
		pfd[i].events = POLLIN;
		if(want_write && want_write[i])
			pfd[i].events |= POLLOUT;
		pfd[i].revents = 0;
	}
	bool ok = poll(pfd, (nfds_t)count, timeout_ms) >= 0 || errno == EINTR;
	if(pfd != stack_pfd)
		free(pfd);
	return ok;
}

int nsock_udp_open(uint16_t bind_port, bool broadcast) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if(fd < 0)
		return nsock_fail(NSOCK_INVALID, "socket(UDP)");

	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if(broadcast)
		setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));

	if(bind_port > 0) {
		struct sockaddr_in addr;
		memset(&addr, 0, sizeof(addr));
		addr.sin_family = AF_INET;
		addr.sin_port = htons(bind_port);
		addr.sin_addr.s_addr = htonl(INADDR_ANY);
		if(bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
			return nsock_fail(fd, "bind(UDP)");
	}

	if(!nsock_set_nonblocking(fd)) {
		close(fd);
		return NSOCK_INVALID;
	}
	return fd;
}

bool nsock_udp_broadcast(int fd, uint16_t port, const void* data, size_t len) {
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	return sendto(fd, data, len, 0, (struct sockaddr*)&addr, sizeof(addr))
		== (ssize_t)len;
}

bool nsock_udp_send_to(int fd, const char* host, uint16_t port,
					   const void* data, size_t len) {
	struct sockaddr_in addr;
	if(!nsock_resolve(host, port, &addr))
		return false;
	return sendto(fd, data, len, 0, (struct sockaddr*)&addr, sizeof(addr))
		== (ssize_t)len;
}

int nsock_udp_recv(int fd, void* data, size_t len, char* from,
				   size_t from_size) {
	struct sockaddr_in addr;
	socklen_t addr_len = sizeof(addr);
	ssize_t n = recvfrom(fd, data, len, 0, (struct sockaddr*)&addr, &addr_len);
	if(n <= 0)
		return NSOCK_WOULD_BLOCK;
	if(from && from_size > 0) {
		uint32_t ip = ntohl(addr.sin_addr.s_addr);
		snprintf(from, from_size, "%u.%u.%u.%u", (ip >> 24) & 0xFF,
				 (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
	}
	return (int)n;
}

void nsock_close(int fd) {
	if(fd >= 0) {
		shutdown(fd, SHUT_RDWR);
		close(fd);
	}
}
