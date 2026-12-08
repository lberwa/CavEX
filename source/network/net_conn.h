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

#ifndef NET_CONN_H
#define NET_CONN_H

/* One framed TCP connection with non-blocking input/output buffers. Used by
 * the network thread only (not thread-safe). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_tls.h"
#include "protocol.h"
#include "wire.h"

/* a peer that lets this much unsent data pile up is too slow -> drop it */
#define NET_CONN_MAX_PENDING (8u * 1024u * 1024u)
/* no data at all for this long -> connection is dead (PINGs keep it alive) */
#define NET_CONN_TIMEOUT_MS 15000u
#define NET_CONN_PING_INTERVAL_MS 2000u

struct net_conn {
	int fd;
	struct wire_buf in;  /* received; bytes before in_pos are consumed */
	struct wire_buf out; /* queued; bytes before out_pos are already sent */
	/* read offsets instead of memmove per send/frame: shifting megabytes of
	 * backlog after every partial send is far too slow on the Wii */
	size_t in_pos;
	size_t out_pos;
	size_t peeked_len;   /* size of the frame returned by net_conn_peek */
	uint32_t last_recv_ms;
	uint32_t last_ping_ms;
	bool closed;
	/* false: never inject PING frames (raw relay streams: the bytes belong
	 * to the two game endpoints, which keep the stream alive themselves) */
	bool keepalive;
	/* set: everything goes through this TLS session (owned, freed by
	 * net_conn_close); NULL: plain socket */
	struct net_tls* tls;
	/* diagnostics, may be NULL: called with every slice of out that send()
	 * accepted, exactly as it was handed to the socket */
	void (*on_sent)(void* ctx, const uint8_t* data, size_t len);
	void* on_sent_ctx;
};

void net_conn_init(struct net_conn* c, int fd, uint32_t now_ms);
/* closes the socket and frees the buffers (and the TLS session) */
void net_conn_close(struct net_conn* c);
/* why the TLS session failed, "" if it did not (or there is none) */
const char* net_conn_tls_error(const struct net_conn* c);

/* Reads everything available and sends as much queued data as possible.
 * Also sends a PING when idle. Returns false once the connection is closed
 * (peer gone, timeout, too much pending data, protocol error). */
bool net_conn_pump(struct net_conn* c, uint32_t now_ms);

/* Next complete frame without consuming it: 1 = frame available, 0 = none
 * yet, -1 = malformed stream (the connection is closed). */
int net_conn_peek(struct net_conn* c, uint8_t* type,
				  struct wire_reader* payload);
/* consume the frame returned by the last successful net_conn_peek */
void net_conn_pop(struct net_conn* c);

/* Queue a frame: write the payload into c->out between begin and end. */
size_t net_conn_begin(struct net_conn* c, enum proto_msg type);
void net_conn_end(struct net_conn* c, size_t frame_start);

bool net_conn_want_write(const struct net_conn* c);
/* for nsock_wait: wait until writable (not during a TLS handshake) */
bool net_conn_wait_write(const struct net_conn* c);
/* bytes queued but not yet handed to the socket */
size_t net_conn_pending(const struct net_conn* c);

#endif
