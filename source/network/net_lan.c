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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net_lan.h"
#include "net_socket.h"
#include "protocol.h"
#include "wire.h"

#define NET_LAN_MAGIC 0x4341564Cu /* "CAVL" */

/* CAVEX_NO_LAN=1: neither announce nor see LAN worlds (tests online play
 * between two instances on the same machine or network) */
static bool lan_disabled(void) {
	static int disabled = -1;
	if(disabled < 0) {
		const char* env = getenv("CAVEX_NO_LAN");
		disabled = env && *env && strcmp(env, "0") ? 1 : 0;
	}
	return disabled;
}

int net_lan_announce_open(void) {
	return nsock_udp_open(0, true);
}

bool net_lan_announce(int fd, uint16_t game_port, uint16_t players,
					  const char* world_name, const char* host_id) {
	if(fd < 0 || lan_disabled())
		return false;
	struct wire_buf b;
	wire_init(&b);
	wire_u32(&b, NET_LAN_MAGIC);
	wire_u16(&b, PROTO_VERSION);
	wire_u16(&b, game_port);
	wire_u16(&b, players);
	wire_str(&b, world_name);
	wire_str(&b, host_id ? host_id : "");
	bool ok = !b.oom && nsock_udp_broadcast(fd, NET_LAN_PORT, b.data, b.len);
	wire_free(&b);
	return ok;
}

static int browse_fd = NSOCK_INVALID;
static struct net_lan_world worlds[NET_LAN_MAX_WORLDS];
static size_t world_count = 0;

bool net_lan_browse_start(void) {
	if(browse_fd < 0)
		browse_fd = nsock_udp_open(NET_LAN_PORT, false);
	world_count = 0;
	return browse_fd >= 0;
}

void net_lan_browse_stop(void) {
	nsock_close(browse_fd);
	browse_fd = NSOCK_INVALID;
	world_count = 0;
}

static void net_lan_store(const struct net_lan_world* w) {
	for(size_t i = 0; i < world_count; i++) {
		if(!strcmp(worlds[i].address, w->address)
		   && worlds[i].port == w->port) {
			worlds[i] = *w;
			return;
		}
	}
	if(world_count < NET_LAN_MAX_WORLDS)
		worlds[world_count++] = *w;
}

size_t net_lan_browse_poll(struct net_lan_world* out, uint32_t now_ms) {
	if(browse_fd >= 0 && lan_disabled()) {
		uint8_t sink[256];
		char from[32];
		while(nsock_udp_recv(browse_fd, sink, sizeof(sink), from, sizeof(from))
			  > 0)
			;
	} else if(browse_fd >= 0) {
		uint8_t buf[256];
		char from[32];
		int n;
		/* bounded: a flood of datagrams must not stall the UI */
		for(int k = 0;
			k < 32
			&& (n = nsock_udp_recv(browse_fd, buf, sizeof(buf), from,
								   sizeof(from)))
				> 0;
			k++) {
			struct wire_reader r;
			wire_reader_init(&r, buf, (size_t)n);
			if(wire_get_u32(&r) != NET_LAN_MAGIC)
				continue;
			struct net_lan_world w;
			memset(&w, 0, sizeof(w));
			w.version = wire_get_u16(&r);
			w.port = wire_get_u16(&r);
			w.players = wire_get_u16(&r);
			wire_get_str(&r, w.name, sizeof(w.name));
			if(r.err)
				continue;
			/* newer field: hosts of protocol 1 do not send it */
			if(wire_remaining(&r) > 0)
				wire_get_str(&r, w.host_id, sizeof(w.host_id));
			snprintf(w.address, sizeof(w.address), "%s", from);
			w.last_seen_ms = now_ms;
			net_lan_store(&w);
		}
	}

	/* expire hosts that stopped announcing */
	size_t keep = 0;
	for(size_t i = 0; i < world_count; i++)
		if(now_ms - worlds[i].last_seen_ms <= NET_LAN_EXPIRE_MS)
			worlds[keep++] = worlds[i];
	world_count = keep;

	if(out)
		memcpy(out, worlds, sizeof(*out) * world_count);
	return world_count;
}
