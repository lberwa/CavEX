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

#ifndef PLAYERS_H
#define PLAYERS_H

/* The players of this console, in one list: account players (the accounts
 * linked to this console, as last sent by the lobby) and local players
 * (this console only, kept in the config). Every player has a fixed id;
 * world saves belong to that id ("p_<id>"), not to a slot.
 *
 * Local players are kept in the config key "local_players", ids of deleted
 * local players (their items become chests in the worlds) in
 * "deleted_players". Main thread only. */

#include <stdbool.h>

#include "../parson/parson.h"
#include "lobby_proto.h"

#define PLAYERS_MAX_LOCAL 64
#define PLAYERS_MAX (PLAYERS_MAX_LOCAL + LOBBY_MAX_ACCOUNTS * LOBBY_MAX_PLAYERS)

enum player_kind {
	PLAYER_LOCAL,
	PLAYER_ACCOUNT,
};

struct player_entry {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
	enum player_kind kind;
	char account_id[LOBBY_ID_LEN + 1]; /* "" for a local player */
	char account_name[LOBBY_ACCOUNT_NAME_LEN + 1];
};

/* root: the config's JSON object (local players are read from and written
 * to it); save: called after every change; accounts: the account list the
 * lobby sent last (kept in the config by the lobby client) */
void players_init(JSON_Object* root, void (*save)(void),
				  const struct lobby_accounts* accounts);
/* first start: "Player1" and "Player2" when there are no players at all */
void players_ensure_defaults(void);

/* account players first (in account order), then local players */
int players_count(void);
const struct player_entry* players_get(int index);
const struct player_entry* players_find(const char* id);
int players_local_count(void);

/* 1 to 16 printable ASCII characters */
bool players_name_valid(const char* name);
/* no other local player has this name (any case); except_id may be NULL */
bool players_name_free_local(const char* name, const char* except_id);
bool players_create_local(const char* name, char out_id[LOBBY_ID_LEN + 1]);
/* a fresh id that no player of this console has (for a new account player
 * made on this console) */
void players_new_id(char out_id[LOBBY_ID_LEN + 1]);
bool players_rename_local(const char* id, const char* name);
/* deletes a local player for good and remembers its id (local tombstone) */
bool players_delete_local(const char* id);
bool players_is_deleted_local(const char* id);

/* the lobby sent a new account list. Players of accounts that are no longer
 * linked become local players (same id, their progress stays); players that
 * vanished from a still linked account were deleted or decoupled on another
 * console and are dropped; a local player whose id is now in an account is
 * replaced by the account's version. */
void players_accounts_changed(const struct lobby_accounts* accounts);
/* this console decoupled an account player: keep it as a local one */
bool players_make_local(const char* id);
/* give a local player a new id (its id is taken in the lobby) and rename
 * its saves p_<old>.dat to p_<new>.dat in every world below saves_dir */
bool players_rekey(const char* old_id, char new_id[LOBBY_ID_LEN + 1],
				   const char* saves_dir);

#endif
