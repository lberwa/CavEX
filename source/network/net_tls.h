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

#ifndef NET_TLS_H
#define NET_TLS_H

/* TLS (mbedtls) on top of a non-blocking socket: the connection to the
 * lobby and the relay. A session behaves like the socket under it:
 * net_tls_recv/send return > 0, NSOCK_WOULD_BLOCK or NSOCK_CLOSED, and do
 * the handshake on the way.
 *
 * Clients check the server's certificate against the Let's Encrypt roots
 * built in (plus tls_roots.pem in the working directory, if there is one),
 * its name, and its dates against the time from the internet (net_time),
 * not the device clock.
 *
 * The Wii's mbedtls is built without thread support: every call into it
 * goes through one lock (net_tls_lock), also from other users of mbedtls
 * in the same program (curl in Python scripts).
 *
 * Tests: CAVEX_LOBBY_CA=<pem file> replaces the roots, CAVEX_LOBBY_NAME
 * the expected server name. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* stack for every thread that uses TLS: one handshake alone needs about
 * 8.5 KB (measured on the PC), and libogc's default stack is only 8 KB */
#define NET_THREAD_STACK (64 * 1024)

struct net_tls;
struct net_tls_server;

/* once, before anything else (main thread); false if TLS is unusable */
bool net_tls_init(void);

/* the lock around every use of mbedtls in this program */
void net_tls_lock(void);
void net_tls_unlock(void);

/* client session on a connected socket; hostname: the name the server's
 * certificate must have. NULL on failure (see net_tls_last_error) */
struct net_tls* net_tls_client(int fd, const char* hostname);

/* server side: certificate chain and key from PEM files (Let's Encrypt
 * fullchain.pem and privkey.pem). NULL with err filled on failure. */
struct net_tls_server* net_tls_server_load(const char* cert_file,
										   const char* key_file, char* err,
										   size_t err_size);
/* load the files again if they changed on disk (renewal); sessions already
 * running keep the old certificate. Returns true if it reloaded. */
bool net_tls_server_reload(struct net_tls_server* s, bool force);
void net_tls_server_free(struct net_tls_server* s);
/* server session on an accepted socket */
struct net_tls* net_tls_accept(struct net_tls_server* s, int fd);

/* like nsock_recv / nsock_send */
int net_tls_recv(struct net_tls* t, void* data, size_t len);
int net_tls_send(struct net_tls* t, const void* data, size_t len);
/* the handshake is done */
bool net_tls_ready(const struct net_tls* t);
/* server side: the peer did not speak TLS (an old game in plain text) */
bool net_tls_plaintext(const struct net_tls* t);
/* why the session failed, for the user ("" if it did not) */
const char* net_tls_error(const struct net_tls* t);
/* why the last net_tls_client / net_tls_init failed */
const char* net_tls_last_error(void);
/* frees the session; the socket stays open (the caller closes it) */
void net_tls_free(struct net_tls* t);
/* the socket is about to be closed before the session is freed: never
 * touch it again (its number may soon belong to another socket) */
void net_tls_socket_closed(struct net_tls* t);

/* tests: the clock certificate dates are checked against (default:
 * net_time, then the device clock) */
void net_tls_set_clock(bool (*now)(int64_t* unix_seconds));

#endif
