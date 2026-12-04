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

#ifndef LEGACY_PLAYERS_H
#define LEGACY_PLAYERS_H

/* Player data of worlds from the releases (0.3.3_f3, a0.3.2_f3): player 1
 * in level.dat ("Player"), player 2 in player2.dat. They are taken over once
 * into per-player saves (<world>/players/p_<id>.dat); afterwards the world
 * is marked with players/.migrated. */

#include <stdbool.h>
#include <stdint.h>

#include "../item/inventory.h"

enum legacy_source {
	LEGACY_PLAYER1 = 0, /* level.dat */
	LEGACY_PLAYER2 = 1, /* player2.dat */
	LEGACY_SOURCES = 2,
};

/* player2.dat of the releases: this struct written as it is in memory */
#define LEGACY_PLAYER2_MAGIC 0x32564346U
#define LEGACY_PLAYER2_VERSION 2
struct legacy_player2 {
	uint32_t magic;
	uint32_t version;
	double x, y, z;
	float rx, ry;
	int dimension;
	short health;
	int oxygen;
	int spawn_x, spawn_y, spawn_z;
	float vel_y, old_vel_y, fall_distance;
	bool creative;
	bool has_pos;
	int hotbar_slot;
	struct item_data picked_item;
	struct item_data items[INVENTORY_SIZE];
};

/* which old sources a world still has (false for all once migrated);
 * returns true if at least one is present */
bool legacy_players_pending(const char* world_dir,
							bool present[LEGACY_SOURCES]);
/* write players/<keys[i]>.dat from each present source with a key ("" =
 * leave it unassigned). Marks the world migrated when no present source is
 * left unassigned. Never overwrites an existing save: returns false (and
 * changes nothing) if one of the targets exists already. */
bool legacy_players_assign(const char* world_dir,
						   const char* keys[LEGACY_SOURCES]);
/* a world made by this version: never a release world (its level.dat has
 * a Player too) */
void legacy_players_mark_new(const char* world_dir);
/* may the world server write the level.dat Player? Not while a release's
 * player 1 there is still waiting to be taken over. */
bool legacy_players_level_dat_free(const char* world_dir);

#endif
