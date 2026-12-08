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
/* like nsock_recv, but the bytes stay in the socket for the next read */
int nsock_peek(int fd, void* data, size_t len);

/* wait until one of fds is readable (or writable for fds marked in
 * want_write); timeout in ms, returns false on poll error */
bool nsock_wait(const int* fds, const bool* want_write, int count,
				int timeout_ms);

/* UDP socket (non-blocking). bind_port > 0 binds it to that port on all
 * interfaces (with SO_REUSEADDR), broadcast enables sending to
 * 255.255.255.255. NSOCK_INVALID on error. */
int nsock_udp_open(uint16_t bind_port, bool broadcast);
/* send one datagram to host (dotted IPv4 or name) */
bool nsock_udp_send_to(int fd, const char* host, uint16_t port,
					   const void* data, size_t len);
/* send one datagram to the limited broadcast address */
bool nsock_udp_broadcast(int fd, uint16_t port, const void* data, size_t len);
/* diagnostics: last errno of the broadcast to 255.255.255.255 and to the
 * subnet broadcast address (0 = fine, -1 = short send), and which worked
 * last (0 none, 1 global, 2 subnet) */
void nsock_udp_broadcast_info(int* err, int* err_subnet, int* via);
/* > 0 datagram size, NSOCK_WOULD_BLOCK if none; from = dotted IPv4 */
int nsock_udp_recv(int fd, void* data, size_t len, char* from,
				   size_t from_size);

void nsock_close(int fd);

/* what the last failed open/connect call was and why, e.g.
 * "socket() failed (19: No such device)" -- for status lines in the UI */
const char* nsock_last_error(void);

#endif
