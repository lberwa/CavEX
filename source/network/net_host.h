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

#ifndef NET_HOST_H
#define NET_HOST_H

/* Listen server: accepts remote clients on its own thread, performs the
 * handshake, assigns server slots (>= SVOUT_LOCAL_SLOTS), forwards their RPCs
 * into the server inbox and sends server messages to them. Announces the
 * world on the LAN while running. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "client_interface.h"

struct net_tls;

/* start hosting (main thread); false if the port cannot be opened */
bool net_host_start(uint16_t port, const char* world_name);
/* stop hosting and disconnect everyone (main thread) */
void net_host_stop(void);
bool net_host_running(void);
/* number of connected remote players (for the UI) */
int net_host_remote_players(void);
/* name of the hosted world (valid while running) */
const char* net_host_world(void);
/* also open the world to online friends (lobby announcement + relay);
 * any thread, off by default */
void net_host_set_friends(bool open);
bool net_host_friends(void);
/* Take over an already connected socket, e.g. a friend coming in through
 * the lobby relay. tls (may be NULL) is the session on it, taken over too.
 * preamble (may be NULL) is sent before anything else. Any thread. Returns
 * false (and closes fd, frees tls) if not hosting. */
bool net_host_adopt(int fd, struct net_tls* tls, const char* peer,
					const void* preamble, size_t preamble_len);

struct net_host_stats {
	bool active;
	int connections;
	uint32_t queued;       /* server messages not yet handed to a connection */
	uint32_t max_unsent;   /* largest send backlog of a connection (bytes) */
	uint32_t max_rtt_ms;   /* slowest connection's PING round trip */
	/* diagnostics: network thread rounds, accepted connections, LAN
	 * announcements sent / failed, socket handles (negative = none) */
	uint32_t loops, accepted, announce_ok, announce_fail;
	int listen_fd, lan_fd;
	/* chunk frame self-check: decoded fine after encoding / corrupt after
	 * encoding / corrupt after the copy into the send buffer / fine and
	 * corrupt as handed to send() */
	uint32_t chk_ok, chk_bad_encode, chk_bad_copy, chk_sent_ok, chk_bad_sent;
	/* last LAN broadcast errno to 255.255.255.255 / to the subnet broadcast
	 * address (0 = no error), and which one worked last (0 none, 1 global,
	 * 2 subnet) */
	int lan_err, lan_err_subnet, lan_via;
};

/* snapshot for the debug overlay */
void net_host_get_stats(struct net_host_stats* out);

/* Server thread: queue a message for a remote slot or SVOUT_BROADCAST.
 * The message is copied. For CRPC_CHUNK the malloc'd transfer block
 * (payload.chunk.ids, PROTO_CHUNK_MAX_RAW bytes) is taken over and freed by
 * the host - also when false is returned. */
bool net_host_enqueue(uint16_t target, const struct client_rpc* call,
					  bool block);

#endif
