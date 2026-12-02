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

#ifndef NET_CLIENT_H
#define NET_CLIENT_H

/* Connection to a remote server. Runs on its own thread: connect, handshake,
 * then all svin_* calls of the game go to the network and incoming server
 * messages are pushed into the normal client inbox (clin), with server slots
 * mapped back to local split-screen slots. */

#include <stdbool.h>
#include <stdint.h>

enum net_client_state {
	NETC_IDLE,
	NETC_CONNECTING, /* TCP connect + handshake running */
	NETC_PLAYING,    /* welcomed, game messages flowing */
	NETC_FAILED,     /* connect/handshake failed, see net_client_error() */
	NETC_CLOSED,     /* connection lost after it was established */
};

/* start connecting (main thread); num_local = split-screen players */
bool net_client_start(const char* host, uint16_t port, int num_local);
/* same, but through the lobby relay: connects to the lobby at host:port and
 * attaches to relay session `session` before the normal handshake */
bool net_client_start_relay(const char* host, uint16_t port, uint32_t session,
							int num_local);
/* disconnect and go back to the local server (main thread) */
void net_client_stop(void);
enum net_client_state net_client_state(void);
const char* net_client_error(void);
/* true while game messages go to a remote server */
bool net_client_active(void);
struct net_client_stats {
	bool active;
	uint32_t rtt_ms;          /* last PING round trip */
	uint32_t recv_backlog;    /* received bytes not yet decoded */
	uint32_t send_backlog;    /* queued bytes not yet sent */
	uint32_t chunks_received;
	uint32_t chunks_imported;
	uint32_t inbox_full;      /* times the clin inbox was full */
};

/* snapshot for the debug overlay (values written by the network thread) */
void net_client_get_stats(struct net_client_stats* out);

/* main thread: a received chunk was imported (acknowledged to the server
 * for chunk flow control) */
void net_client_chunk_imported(void);
/* local split-screen slot of a server slot (0xFF = another console's) */
uint8_t net_client_local_index(uint16_t slot);

#endif
