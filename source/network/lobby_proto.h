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
 * Model: an account (made on the web site) has several players; friendships
 * are between accounts (also made on the site). A device (console id +
 * secret) links accounts with a short code entered on the site, then
 * activates the players its local users picked. Friends of a player = the
 * other players of its own account + all players of befriended accounts.
 *
 * Relay: the lobby hands out a session number; host and friend each open a
 * new connection and send LMSG_RELAY_ATTACH. Once both are there the lobby
 * forwards the raw bytes, which are the normal game protocol. */

#include <stdbool.h>
#include <stdint.h>

#include "wire.h"

#define LOBBY_DEFAULT_HOST "cavexplorer.duckdns.org"
/* web site page that confirms a link code; the QR code on the console
 * points to LOBBY_LINK_URL + code, the text shows LOBBY_LINK_HINT */
#define LOBBY_LINK_URL "https://cavexplorer.duckdns.org/link/"
#define LOBBY_LINK_HINT "cavexplorer.duckdns.org/link"
#define LOBBY_DEFAULT_PORT 25580
#define LOBBY_PROTO_VERSION 4 /* 4: TLS */
#define LOBBY_MAX_LIST 256       /* friends shown to one player */
#define LOBBY_ID_LEN 16          /* console, account and player ids: hex */
#define LOBBY_NAME_LEN 16        /* player name */
#define LOBBY_ACCOUNT_NAME_LEN 24
#define LOBBY_MAX_ACCOUNTS 8     /* linked to one device */
#define LOBBY_MAX_PLAYERS 64     /* per account */
#define LOBBY_MAX_ACTIVE 4       /* local players of one device */
#define LOBBY_CODE_LEN 7         /* "K7Q-4MZ" */
#define LOBBY_MAX_QUERY 64       /* player ids in one DELETED_QUERY */

enum lobby_msg {
	LMSG_LOGIN = 64,     /* c->l: version, device id, secret */
	LMSG_LOGIN_OK,       /* l->c */
	LMSG_LOGIN_FAIL,     /* l->c: reason */
	LMSG_ACCOUNTS,       /* l->c: linked accounts with their players */
	LMSG_LINK_START,     /* c->l: ask for a link code */
	LMSG_LINK_CODE,      /* l->c: code, seconds valid */
	LMSG_UNLINK,         /* c->l: account id */
	LMSG_ACTIVATE,       /* c->l: player ids of the local users */
	LMSG_FRIENDS,        /* l->c: for player id + its friends (pushed) */
	LMSG_HOST_START,     /* c->l: host player, world, players, protocol */
	LMSG_HOST_STOP,      /* c->l */
	LMSG_JOIN,           /* c->l: player ids of the slots, host player id */
	LMSG_JOIN_SESSION,   /* l->c: session for the relay, host name */
	LMSG_JOIN_FAIL,      /* l->c: reason */
	LMSG_RELAY_OPEN,     /* l->host: a friend wants in: session, name */
	LMSG_RELAY_ATTACH,   /* new connection: session + role + credentials */
	LMSG_NOTICE,         /* l->c: text for the user */
	LMSG_DELETED_QUERY,  /* c->l: player ids (which were deleted?) */
	LMSG_DELETED_RESULT, /* l->c: the deleted ones + their former account */
	LMSG_PLAYER_CREATE,  /* c->l: account id, player id, name */
	LMSG_PLAYER_RENAME,  /* c->l: player id, name */
	LMSG_PLAYER_DECOUPLE,/* c->l: player id (leaves the account, not deleted) */
	LMSG_PLAYER_DELETE,  /* c->l: player id (deleted, leaves a tombstone) */
	LMSG_PLAYER_RESULT,  /* l->c: request type, player id, result */
};

/* answer to the LMSG_PLAYER_* requests */
enum lobby_player_result {
	LPR_OK = 0,
	LPR_ID_TAKEN,       /* id in use or malformed: pick a new one */
	LPR_DELETED,        /* this id was deleted and cannot come back */
	LPR_NAME_TAKEN,     /* the account has a player of that name */
	LPR_FULL,           /* the account has LOBBY_MAX_PLAYERS */
	LPR_NOT_LINKED,     /* not an account of this console */
	LPR_BAD_NAME,
	LPR_NO_SUCH_PLAYER,
};

enum lobby_role {
	LOBBY_ROLE_HOST = 0,
	LOBBY_ROLE_CLIENT = 1,
};

/* a friend player as seen by one of our players */
struct lobby_player {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
	char account[LOBBY_ACCOUNT_NAME_LEN + 1];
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

struct lobby_profile {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
};

struct lobby_account {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_ACCOUNT_NAME_LEN + 1];
	uint8_t player_count;
	struct lobby_profile players[LOBBY_MAX_PLAYERS];
};

struct lobby_accounts {
	uint8_t count;
	struct lobby_account entries[LOBBY_MAX_ACCOUNTS];
};

/* a deleted player: its id and the account it belonged to */
struct lobby_deleted {
	char id[LOBBY_ID_LEN + 1];
	char account[LOBBY_ID_LEN + 1];
};

/* --- writers: payload only, wrap in proto_frame_begin/end --- */
void lobby_write_login(struct wire_buf* b, const char* device_id,
					   const char* secret);
void lobby_write_text(struct wire_buf* b, const char* text);
void lobby_write_id(struct wire_buf* b, const char* id);
void lobby_write_accounts(struct wire_buf* b, const struct lobby_accounts* a);
void lobby_write_link_code(struct wire_buf* b, const char* code,
						   uint16_t seconds);
void lobby_write_activate(struct wire_buf* b, int count,
						  const char ids[][LOBBY_ID_LEN + 1]);
void lobby_write_friends(struct wire_buf* b, const char* for_player,
						 const struct lobby_list* list);
void lobby_write_host_start(struct wire_buf* b, const char* host_player,
							const char* world, uint16_t players,
							uint16_t game_version);
/* the players of the local slots (players[0] asks), 1..LOBBY_MAX_ACTIVE */
void lobby_write_join(struct wire_buf* b, int count,
					  const char players[][LOBBY_ID_LEN + 1],
					  const char* host_player);
void lobby_write_session(struct wire_buf* b, uint32_t session,
						 const char* other_name);
void lobby_write_attach(struct wire_buf* b, uint32_t session,
						enum lobby_role role, const char* device_id,
						const char* secret);
/* a list of ids (count <= LOBBY_MAX_QUERY) */
void lobby_write_ids(struct wire_buf* b, int count,
					 const char ids[][LOBBY_ID_LEN + 1]);
void lobby_write_deleted(struct wire_buf* b, int count,
						 const struct lobby_deleted* deleted);
void lobby_write_player_create(struct wire_buf* b, const char* account,
							   const char* id, const char* name);
void lobby_write_player_rename(struct wire_buf* b, const char* id,
							   const char* name);
void lobby_write_player_result(struct wire_buf* b, uint8_t request,
							   const char* id, uint8_t result);

/* --- readers: false on malformed data --- */
bool lobby_read_login(struct wire_reader* r, uint16_t* version,
					  char* device_id, char* secret);
bool lobby_read_text(struct wire_reader* r, char* out, size_t size);
bool lobby_read_id(struct wire_reader* r, char* id);
bool lobby_read_accounts(struct wire_reader* r, struct lobby_accounts* a);
bool lobby_read_link_code(struct wire_reader* r, char* code, size_t size,
						  uint16_t* seconds);
bool lobby_read_activate(struct wire_reader* r, int* count,
						 char ids[][LOBBY_ID_LEN + 1]);
bool lobby_read_friends(struct wire_reader* r, char* for_player,
						struct lobby_list* list);
bool lobby_read_host_start(struct wire_reader* r, char* host_player,
						   char* world, size_t size, uint16_t* players,
						   uint16_t* game_version);
bool lobby_read_join(struct wire_reader* r, int* count,
					 char players[][LOBBY_ID_LEN + 1], char* host_player);
bool lobby_read_session(struct wire_reader* r, uint32_t* session,
						char* other_name, size_t size);
bool lobby_read_attach(struct wire_reader* r, uint32_t* session,
					   enum lobby_role* role, char* device_id, char* secret);
/* max: room in ids / deleted; more entries than that are malformed */
bool lobby_read_ids(struct wire_reader* r, int* count,
					char ids[][LOBBY_ID_LEN + 1], int max);
bool lobby_read_deleted(struct wire_reader* r, int* count,
						struct lobby_deleted* deleted, int max);
bool lobby_read_player_create(struct wire_reader* r, char* account, char* id,
							  char* name);
bool lobby_read_player_rename(struct wire_reader* r, char* id, char* name);
bool lobby_read_player_result(struct wire_reader* r, uint8_t* request,
							  char* id, uint8_t* result);

#endif
