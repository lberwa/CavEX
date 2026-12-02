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

#ifndef LOBBY_CLIENT_H
#define LOBBY_CLIENT_H

/* Connection of the game to the lobby service (friends, presence, relay).
 * A network thread does the blocking connect and the socket work; the game
 * talks to it only from the main thread through the functions below. The
 * lists returned here are owned by the main thread and stay valid until the
 * next lobby_client_update().
 *
 * Server: settings.lobby_server ("host[:port]", empty = offline), or the
 * environment variable CAVEX_LOBBY, which overrides it (tests). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lobby_proto.h"

enum lobby_client_state {
	LOBBYC_OFF,        /* no server configured or no network */
	LOBBYC_CONNECTING, /* connecting / logging in */
	LOBBYC_ONLINE,
	LOBBYC_FAILED,     /* see lobby_client_status(); retried later */
};

/* once per frame from the main loop: starts, restarts and feeds the
 * connection */
void lobby_client_update(void);
/* game exit */
void lobby_client_shutdown(void);

enum lobby_client_state lobby_client_state(void);
/* one line for the UI: "Online as Lew #3F2A", "Connecting ...", error */
const char* lobby_client_status(void);

/* bumped whenever friends, requests or search results change */
uint32_t lobby_client_version(void);
const struct lobby_list* lobby_client_friends(void);
const struct lobby_list* lobby_client_requests(void);
const struct lobby_list* lobby_client_search_results(void);
bool lobby_client_is_friend(const char* id);

/* latest message from the lobby ("Friend request from Bob"); returns false
 * if there is none. Consumes it. */
bool lobby_client_take_notice(char* out, size_t size);

/* actions; ignored while not online */
void lobby_client_search(const char* query);
void lobby_client_request(const char* id);
void lobby_client_respond(const char* id, bool accept);
void lobby_client_remove(const char* id);

/* join a friend's world through the relay: ask the lobby for a session,
 * then poll. lobby_client_join_poll(): 0 = still waiting (or nothing asked),
 * 1 = session ready (text = host name), -1 = failed (text = reason). */
bool lobby_client_join(const char* host_id);
int lobby_client_join_poll(uint32_t* session, char* text, size_t size);
void lobby_client_join_cancel(void);
/* lobby address in use (for net_client_start_relay) */
void lobby_client_endpoint(char* host, size_t size, uint16_t* port);

/* "3F2A" from a console id */
void lobby_tag_of(const char* id, char out[5]);

#endif
