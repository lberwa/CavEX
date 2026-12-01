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

#ifndef PLAYER_SAVE_H
#define PLAYER_SAVE_H

/* Per-name save files of remote players: <world>/players/<name>.dat in the
 * endian-independent wire format, so a world can move between Wii and PC. */

#include <stdbool.h>

struct server_player;

/* writes position, look, dimension, vitals, spawn point, gamemode,
 * inventory and ender chest of p */
bool player_save_store(const char* world_dir, const char* name,
					   const struct server_player* p);
/* fills the same fields; false if there is no (valid) file for name */
bool player_save_load(const char* world_dir, const char* name,
					  struct server_player* p);

#endif
