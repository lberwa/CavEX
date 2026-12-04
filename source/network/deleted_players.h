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

#ifndef DELETED_PLAYERS_H
#define DELETED_PLAYERS_H

/* Before a world is opened, saves of deleted players are cleaned up: an
 * own player (local to this console or of a linked account) leaves a chest
 * with its items, a foreign one's save is just removed. Players that are
 * merely unknown here (a friend, someone offline) are left alone.
 *
 * Chests are handed to the world server through
 * <world>/players/pending_chests.txt (one save key per line); it places
 * each chest once the area of the player's last position is loaded. */

#include <stdbool.h>

#include "../item/inventory.h"
#include "lobby_proto.h"

#define DELETED_PENDING_FILE "pending_chests.txt"
#define MAX_CHEST_ITEMS 54 /* a double chest */

enum deleted_action {
	DELETED_KEEP,      /* alive, unknown or not deleted: leave it */
	DELETED_CHEST,     /* own deleted player: its items become a chest */
	DELETED_DROP_FILE, /* someone else's deleted player: remove the save */
};

/* ids of the per-player saves (players/p_<id>.dat) of a world */
int deleted_players_scan(const char* world_dir,
						 char ids[][LOBBY_ID_LEN + 1], int max);

/* the decision for one id:
 *   live_here: a player of this console has this id (it wins, always)
 *   local_tombstone: a local player of this console was deleted
 *   lobby_hit: the lobby's tombstone, NULL if it has none (or is offline)
 *   former_account_linked: lobby_hit's account is linked to this console */
enum deleted_action deleted_players_decide(bool live_here,
										   bool local_tombstone,
										   const struct lobby_deleted* lobby_hit,
										   bool former_account_linked);

/* carry out the decisions: chests go to the pending file (once), dropped
 * saves are removed */
bool deleted_players_apply(const char* world_dir, int count,
						   const char ids[][LOBBY_ID_LEN + 1],
						   const enum deleted_action* actions);

/* the stacks for the chest of a deleted player: its inventory (without the
 * crafting output, which is only a preview) and the item on its cursor;
 * returns how many went into out */
int deleted_players_chest_items(const struct item_data inventory[INVENTORY_SIZE],
								struct item_data picked, struct item_data* out,
								int max);

#endif
