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

#ifndef LOBBY_PROTO_H
#define LOBBY_PROTO_H

/* Protocol between the game and the lobby service (cavex_lobby, TCP 25580).
 * Same frame format as the game protocol (u32 length | u8 type | payload),
 * message types >= 64 so they can never be confused with game frames.
 *
 * Control connection: login, name search, friend requests, friend list with
 * presence, host announcements, join requests.
 * Relay: the lobby hands out a session number; host and friend each open a
 * new connection and send LMSG_RELAY_ATTACH. Once both are there the lobby
 * forwards the raw bytes, which are the normal game protocol. */

#include <stdbool.h>
#include <stdint.h>

#include "wire.h"

#define LOBBY_DEFAULT_HOST "cavexplorer.duckdns.org"
#define LOBBY_DEFAULT_PORT 25580
#define LOBBY_PROTO_VERSION 1
#define LOBBY_MAX_LIST 64
#define LOBBY_ID_LEN 16
#define LOBBY_NAME_LEN 16

enum lobby_msg {
	LMSG_LOGIN = 64,      /* c->l */
	LMSG_LOGIN_OK,        /* l->c */
	LMSG_LOGIN_FAIL,      /* l->c: reason */
	LMSG_SET_NAME,        /* c->l */
	LMSG_SEARCH,          /* c->l: query */
	LMSG_SEARCH_RESULT,   /* l->c: players */
	LMSG_FRIEND_REQUEST,  /* c->l: id */
	LMSG_FRIEND_RESPOND,  /* c->l: id + accept */
	LMSG_FRIEND_REMOVE,   /* c->l: id */
	LMSG_FRIENDS,         /* l->c: friends with presence (pushed) */
	LMSG_REQUESTS,        /* l->c: incoming requests (pushed) */
	LMSG_HOST_START,      /* c->l: world name, players, game protocol */
	LMSG_HOST_STOP,       /* c->l */
	LMSG_JOIN,            /* c->l: host id */
	LMSG_JOIN_SESSION,    /* l->c: session for the relay */
	LMSG_JOIN_FAIL,       /* l->c: reason */
	LMSG_RELAY_OPEN,      /* l->host: a friend wants in, attach session */
	LMSG_RELAY_ATTACH,    /* new connection: session + role + credentials */
	LMSG_NOTICE,          /* l->c: text for the user */
};

enum lobby_role {
	LOBBY_ROLE_HOST = 0,
	LOBBY_ROLE_CLIENT = 1,
};

struct lobby_player {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
	bool online;
	bool hosting;
	char world[48];
	uint16_t players;
	uint16_t game_version; /* PROTO_VERSION of the host's game */
};

struct lobby_list {
	uint16_t count;
	struct lobby_player entries[LOBBY_MAX_LIST];
};

/* --- writers: payload only, wrap in proto_frame_begin/end --- */
void lobby_write_login(struct wire_buf* b, const char* id, const char* secret,
					   const char* name);
void lobby_write_text(struct wire_buf* b, const char* text);
void lobby_write_id(struct wire_buf* b, const char* id);
void lobby_write_respond(struct wire_buf* b, const char* id, bool accept);
void lobby_write_list(struct wire_buf* b, const struct lobby_list* list);
void lobby_write_host_start(struct wire_buf* b, const char* world,
							uint16_t players, uint16_t game_version);
void lobby_write_session(struct wire_buf* b, uint32_t session,
						 const char* other_name);
void lobby_write_attach(struct wire_buf* b, uint32_t session,
						enum lobby_role role, const char* id,
						const char* secret);

/* --- readers: false on malformed data --- */
bool lobby_read_login(struct wire_reader* r, uint16_t* version, char* id,
					  char* secret, char* name);
bool lobby_read_text(struct wire_reader* r, char* out, size_t size);
bool lobby_read_id(struct wire_reader* r, char* id);
bool lobby_read_respond(struct wire_reader* r, char* id, bool* accept);
bool lobby_read_list(struct wire_reader* r, struct lobby_list* list);
bool lobby_read_host_start(struct wire_reader* r, char* world, size_t size,
						   uint16_t* players, uint16_t* game_version);
bool lobby_read_session(struct wire_reader* r, uint32_t* session,
						char* other_name, size_t size);
bool lobby_read_attach(struct wire_reader* r, uint32_t* session,
					   enum lobby_role* role, char* id, char* secret);

#endif
