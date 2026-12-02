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

#ifndef NET_LAN_H
#define NET_LAN_H

/* LAN discovery: a host broadcasts a small UDP announcement once per second,
 * the network world list collects them. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_LAN_PORT 25567
#define NET_LAN_MAX_WORLDS 16
#define NET_LAN_EXPIRE_MS 4000u

struct net_lan_world {
	char address[32]; /* host IPv4 */
	uint16_t port;    /* TCP game port */
	uint16_t players;
	uint16_t version; /* protocol version */
	char name[48];    /* world name */
	char host_id[17]; /* console id of the host (LAN preference for friends) */
	uint32_t last_seen_ms;
};

/* --- host side (called from the network host thread) --- */
int net_lan_announce_open(void);
void net_lan_announce(int fd, uint16_t game_port, uint16_t players,
					  const char* world_name, const char* host_id);

/* --- browser side (called from the UI, never blocks) --- */
bool net_lan_browse_start(void);
void net_lan_browse_stop(void);
/* reads pending announcements and drops expired ones; returns the number of
 * worlds currently known (filled into out, max NET_LAN_MAX_WORLDS) */
size_t net_lan_browse_poll(struct net_lan_world* out, uint32_t now_ms);

#endif
