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

#include <assert.h>

#include "net_conn.h"
#include "net_socket.h"

#define NET_CONN_READ_CHUNK (16u * 1024u)
/* stop reading while this much unconsumed input is buffered */
#define NET_CONN_MAX_INPUT (2u * (PROTO_MAX_FRAME + PROTO_FRAME_HEADER))

void net_conn_init(struct net_conn* c, int fd, uint32_t now_ms) {
	assert(c);
	c->fd = fd;
	wire_init(&c->in);
	wire_init(&c->out);
	c->in_pos = 0;
	c->out_pos = 0;
	c->peeked_len = 0;
	c->last_recv_ms = now_ms;
	c->last_ping_ms = now_ms;
	c->closed = fd < 0;
	c->keepalive = true;
	c->tls = NULL;
	c->on_sent = NULL;
	c->on_sent_ctx = NULL;
}

void net_conn_close(struct net_conn* c) {
	assert(c);
	net_tls_free(c->tls);
	c->tls = NULL;
	if(c->fd >= 0)
		nsock_close(c->fd);
	c->fd = NSOCK_INVALID;
	wire_free(&c->in);
	wire_free(&c->out);
	c->in_pos = 0;
	c->out_pos = 0;
	c->peeked_len = 0;
	c->closed = true;
}

/* drop consumed bytes at the front, but only once in a while */
#define NET_CONN_COMPACT (256u * 1024u)

static void net_conn_compact(struct wire_buf* b, size_t* pos) {
	if(*pos == b->len) {
		b->len = 0;
		*pos = 0;
	} else if(*pos >= NET_CONN_COMPACT) {
		wire_consume(b, *pos);
		*pos = 0;
	}
}

const char* net_conn_tls_error(const struct net_conn* c) {
	return c->tls ? net_tls_error(c->tls) : "";
}

/* the socket, or the TLS session on it */
static int conn_recv(struct net_conn* c, void* data, size_t len) {
	return c->tls ? net_tls_recv(c->tls, data, len)
				  : nsock_recv(c->fd, data, len);
}

static int conn_send(struct net_conn* c, const void* data, size_t len) {
	return c->tls ? net_tls_send(c->tls, data, len)
				  : nsock_send(c->fd, data, len);
}

static void net_conn_fail(struct net_conn* c) {
	net_tls_socket_closed(c->tls); /* freed later, with its error text */
	if(c->fd >= 0)
		nsock_close(c->fd);
	c->fd = NSOCK_INVALID;
	c->closed = true;
}

bool net_conn_pump(struct net_conn* c, uint32_t now_ms) {
	assert(c);
	if(c->closed)
		return false;

	/* receive */
	net_conn_compact(&c->in, &c->in_pos);
	while(c->in.len - c->in_pos < NET_CONN_MAX_INPUT) {
		uint8_t* dst = wire_reserve(&c->in, NET_CONN_READ_CHUNK);
		if(!dst) {
			net_conn_fail(c);
			return false;
		}
		int n = conn_recv(c, dst, NET_CONN_READ_CHUNK);
		c->in.len -= NET_CONN_READ_CHUNK - (n > 0 ? (size_t)n : 0);
		if(n == NSOCK_CLOSED) {
			net_conn_fail(c);
			return false;
		}
		if(n == NSOCK_WOULD_BLOCK)
			break;
		c->last_recv_ms = now_ms;
	}

	/* keep-alive */
	if(c->keepalive && now_ms - c->last_ping_ms >= NET_CONN_PING_INTERVAL_MS) {
		size_t f = net_conn_begin(c, PMSG_PING);
		wire_u32(&c->out, now_ms);
		net_conn_end(c, f);
		c->last_ping_ms = now_ms;
	}

	/* send */
	while(c->out_pos < c->out.len) {
		int n = conn_send(c, c->out.data + c->out_pos,
						  c->out.len - c->out_pos);
		if(n == NSOCK_CLOSED) {
			net_conn_fail(c);
			return false;
		}
		if(n == NSOCK_WOULD_BLOCK)
			break;
		if(c->on_sent)
			c->on_sent(c->on_sent_ctx, c->out.data + c->out_pos, (size_t)n);
		c->out_pos += (size_t)n;
	}
	net_conn_compact(&c->out, &c->out_pos);

	if(c->out.oom || c->out.len - c->out_pos > NET_CONN_MAX_PENDING
	   || now_ms - c->last_recv_ms > NET_CONN_TIMEOUT_MS) {
		net_conn_fail(c);
		return false;
	}

	return true;
}

int net_conn_peek(struct net_conn* c, uint8_t* type,
				  struct wire_reader* payload) {
	assert(c && type && payload);
	const uint8_t* data;
	size_t data_len;
	int res = proto_frame_peek(c->in.data + c->in_pos, c->in.len - c->in_pos,
							   type, &data, &data_len,
							   &c->peeked_len);
	if(res < 0) {
		net_conn_fail(c);
		return -1;
	}
	if(res == 0) {
		c->peeked_len = 0;
		return 0;
	}
	wire_reader_init(payload, data, data_len);
	return 1;
}

void net_conn_pop(struct net_conn* c) {
	assert(c && c->in_pos + c->peeked_len <= c->in.len);
	c->in_pos += c->peeked_len;
	c->peeked_len = 0;
}

size_t net_conn_begin(struct net_conn* c, enum proto_msg type) {
	return proto_frame_begin(&c->out, type);
}

void net_conn_end(struct net_conn* c, size_t frame_start) {
	proto_frame_end(&c->out, frame_start);
}

bool net_conn_want_write(const struct net_conn* c) {
	return !c->closed && c->out.len > c->out_pos;
}

bool net_conn_wait_write(const struct net_conn* c) {
	/* during the TLS handshake the queued data cannot go out yet: waiting
	 * for "writable" would return at once and spin the thread (on the Wii
	 * that starves every thread of the same priority, e.g. the world
	 * server); the handshake moves on when the other side answers */
	if(c->tls && !net_tls_ready(c->tls))
		return false;
	return net_conn_want_write(c);
}

size_t net_conn_pending(const struct net_conn* c) {
	return c->closed ? 0 : c->out.len - c->out_pos;
}
