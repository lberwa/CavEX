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

/* Connection of the game to the lobby service (accounts, friends, presence,
 * relay). A network thread does the blocking connect and the socket work;
 * the game talks to it only from the main thread through the functions
 * below. Returned lists are owned by the main thread and stay valid until
 * the next lobby_client_update().
 *
 * The device logs in with its console id; accounts are linked with a code
 * entered on the web site. The account players picked for the local slots
 * (settings.profile_id) are announced as online; local players stay
 * offline (LAN only). Every new account list from the lobby is handed to
 * players_accounts_changed().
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
/* one line for the UI: "Online", "Connecting ...", error */
const char* lobby_client_status(void);

/* bumped whenever accounts or friends change */
uint32_t lobby_client_version(void);
/* accounts linked to this device (last known list while offline) */
const struct lobby_accounts* lobby_client_accounts(void);
/* friends of the account player in local slot (empty for a local player) */
const struct lobby_list* lobby_client_friends_of(int slot);
/* friends of all local account players together, without duplicates */
const struct lobby_list* lobby_client_friends(void);
/* true if at least one local slot plays as an account player */
bool lobby_client_has_player(void);

/* latest message from the lobby ("Account Lew linked"); returns false if
 * there is none. Consumes it. */
bool lobby_client_take_notice(char* out, size_t size);

/* linking: ask for a code, show it until it is confirmed on the site */
void lobby_client_link_start(void);
/* the code to show, "" if none (or expired); seconds_left may be NULL */
const char* lobby_client_link_code(int* seconds_left);
/* stop showing the code (it simply expires in the lobby) */
void lobby_client_link_cancel(void);
void lobby_client_unlink(const char* account_id);

/* join a friend's world through the relay: ask the lobby for a session,
 * then poll. lobby_client_join_poll(): 0 = still waiting (or nothing asked),
 * 1 = session ready (text = host name), -1 = failed (text = reason). */
bool lobby_client_join(const char* host_player_id);
int lobby_client_join_poll(uint32_t* session, char* text, size_t size);
void lobby_client_join_cancel(void);
/* account player actions (false when offline). The lobby's answer arrives
 * through lobby_client_player_poll(); a decoupled player becomes a local one
 * of this console by itself. */
bool lobby_client_player_create(const char* account_id, const char* id,
								const char* name);
bool lobby_client_player_rename(const char* id, const char* name);
bool lobby_client_player_decouple(const char* id);
bool lobby_client_player_delete(const char* id);
/* 1 = an answer (request: LMSG_PLAYER_*, result: enum lobby_player_result),
 * 0 = none waiting */
int lobby_client_player_poll(uint8_t* request, char id[LOBBY_ID_LEN + 1],
							 uint8_t* result);
/* which of these players were deleted? Start, then poll:
 * 1 = answered (out/count), 0 = waiting, -1 = offline or failed */
bool lobby_client_deleted_query(int count,
								const char ids[][LOBBY_ID_LEN + 1]);
int lobby_client_deleted_poll(int* count, struct lobby_deleted* out, int max);

/* lobby address in use (for net_client_start_relay) */
void lobby_client_endpoint(char* host, size_t size, uint16_t* port);

/* "3F2A" from an id */
void lobby_tag_of(const char* id, char out[5]);

#endif
