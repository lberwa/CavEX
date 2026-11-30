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

#ifndef NET_SOCKET_H
#define NET_SOCKET_H

/* Thin POSIX socket layer, identical on PC and Wii (libogc provides BSD
 * sockets once net_init() has run). Prefix nsock_ because libogc already
 * defines net_send/net_recv/net_close/... in network.h.
 *
 * All sockets returned here are non-blocking, except that nsock_connect()
 * performs a blocking connect first (call it from the network thread, never
 * from the game loop). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NSOCK_INVALID (-1)

/* outcome of a non-blocking transfer */
#define NSOCK_WOULD_BLOCK 0
#define NSOCK_CLOSED (-1)

/* TCP server socket on all interfaces; NSOCK_INVALID on error */
int nsock_listen(uint16_t port);
/* accepted client socket, or NSOCK_INVALID if none is pending */
int nsock_accept(int listen_fd, char* peer, size_t peer_size);
/* resolve host (dotted IPv4 or name) and connect; NSOCK_INVALID on error */
int nsock_connect(const char* host, uint16_t port);

/* > 0 bytes transferred, NSOCK_WOULD_BLOCK, or NSOCK_CLOSED (peer gone or
 * hard error) */
int nsock_send(int fd, const void* data, size_t len);
int nsock_recv(int fd, void* data, size_t len);

/* wait until one of fds is readable (or writable for fds marked in
 * want_write); timeout in ms, returns false on poll error */
bool nsock_wait(const int* fds, const bool* want_write, int count,
				int timeout_ms);

void nsock_close(int fd);

#endif
