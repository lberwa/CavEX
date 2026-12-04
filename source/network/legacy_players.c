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

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define LEGACY_MKDIR(path) _mkdir(path)
#else
#define LEGACY_MKDIR(path) mkdir(path, 0755)
#endif

#include "legacy_players.h"
#include "level_archive.h"
#include "player_save.h"
#include "server_local.h"

/* in <world>/players: the world is done, or one source is taken over */
#define DONE_MARK ".migrated"
static const char* const taken_mark[LEGACY_SOURCES] = {".legacy_player1",
													   ".legacy_player2"};

static void players_path(const char* world, const char* file, char* out,
						 size_t size) {
	snprintf(out, size, "%s/players/%s", world, file);
}

static bool file_exists(const char* path) {
	FILE* f = fopen(path, "rb");
	if(f)
		fclose(f);
	return f != NULL;
}

static bool mark(const char* world, const char* file) {
	char path[600];
	players_path(world, file, path, sizeof(path));
	FILE* f = fopen(path, "wb");
	if(f)
		fclose(f);
	return f != NULL;
}

static bool marked(const char* world, const char* file) {
	char path[600];
	players_path(world, file, path, sizeof(path));
	return file_exists(path);
}

/* a player without save: full health and food, empty inventory */
static void reset_player(struct server_player* p, struct item_data* items) {
	memset(p, 0, sizeof(*p));
	memset(items, 0, sizeof(struct item_data) * INVENTORY_SIZE);
	p->inventory.items = items;
	p->inventory.capacity = INVENTORY_SIZE;
	p->health = MAX_PLAYER_HEALTH;
	p->food = MAX_PLAYER_FOOD;
	p->saturation = MAX_PLAYER_FOOD;
	p->oxygen = MAX_OXYGEN;
}

/* player 1: position, look, dimension, health, spawn, game mode and
 * inventory from level.dat */
static bool read_player1(const char* world, struct server_player* p) {
	string_t name;
	string_init_set_str(name, world);
	struct level_archive la;
	bool ok = level_archive_create(&la, name);
	vec3 pos;
	vec2 rot;
	enum world_dim dim = WORLD_DIM_OVERWORLD;
	if(ok)
		ok = level_archive_read_player(&la, pos, rot, NULL, &dim);
	if(ok) {
		p->x = pos[0];
		p->y = pos[1];
		p->z = pos[2];
		p->rx = rot[0];
		p->ry = rot[1];
		p->dimension = dim;
		p->has_pos = true;

		short health = MAX_PLAYER_HEALTH;
		if(level_archive_read(&la, LEVEL_PLAYER_HEALTH, &health, 0)
		   && health > 0 && health <= MAX_PLAYER_HEALTH)
			p->health = health;
		p->spawn_x = (int)floorf(pos[0]);
		p->spawn_y = (int)floorf(pos[1]);
		p->spawn_z = (int)floorf(pos[2]);
		level_archive_read(&la, LEVEL_PLAYER_SPAWNX, &p->spawn_x, 0);
		level_archive_read(&la, LEVEL_PLAYER_SPAWNY, &p->spawn_y, 0);
		level_archive_read(&la, LEVEL_PLAYER_SPAWNZ, &p->spawn_z, 0);
		int32_t gm = 0;
		level_archive_read(&la, LEVEL_PLAYER_GAMEMODE, &gm, 0);
		p->creative = gm == 1;
		level_archive_read_inventory(&la, &p->inventory);
	}
	if(la.data)
		level_archive_destroy(&la);
	else
		string_clear(la.file_name);
	string_clear(name);
	return ok;
}

/* player 2: player2.dat, the release's struct dump */
static bool read_player2(const char* world, struct server_player* p) {
	char path[600];
	snprintf(path, sizeof(path), "%s/player2.dat", world);
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	static struct legacy_player2 save;
	bool ok = fread(&save, sizeof(save), 1, f) == 1
		&& save.magic == LEGACY_PLAYER2_MAGIC
		&& save.version == LEGACY_PLAYER2_VERSION && save.has_pos;
	fclose(f);
	if(!ok)
		return false;
	p->x = save.x;
	p->y = save.y;
	p->z = save.z;
	p->rx = save.rx;
	p->ry = save.ry;
	p->dimension = save.dimension == WORLD_DIM_NETHER ? WORLD_DIM_NETHER
													  : WORLD_DIM_OVERWORLD;
	p->has_pos = true;
	p->health = save.health;
	p->oxygen = save.oxygen;
	p->spawn_x = save.spawn_x;
	p->spawn_y = save.spawn_y;
	p->spawn_z = save.spawn_z;
	p->fall_distance = save.fall_distance;
	p->creative = save.creative;
	p->inventory.hotbar_slot = save.hotbar_slot;
	p->inventory.picked_item = save.picked_item;
	memcpy(p->inventory.items, save.items, sizeof(save.items));
	return true;
}

static bool read_source(const char* world, enum legacy_source src,
						struct server_player* p, struct item_data* items) {
	reset_player(p, items);
	return src == LEGACY_PLAYER1 ? read_player1(world, p)
								 : read_player2(world, p);
}

bool legacy_players_pending(const char* world_dir,
							bool present[LEGACY_SOURCES]) {
	static struct server_player p;
	static struct item_data items[INVENTORY_SIZE];
	bool any = false;
	bool done = marked(world_dir, DONE_MARK);
	for(int i = 0; i < LEGACY_SOURCES; i++) {
		present[i] = !done && !marked(world_dir, taken_mark[i])
			&& read_source(world_dir, (enum legacy_source)i, &p, items);
		any = any || present[i];
	}
	return any;
}

bool legacy_players_assign(const char* world_dir,
						   const char* keys[LEGACY_SOURCES]) {
	bool present[LEGACY_SOURCES];
	legacy_players_pending(world_dir, present);

	/* first make sure nothing would be overwritten */
	for(int i = 0; i < LEGACY_SOURCES; i++) {
		if(!present[i] || !keys[i] || !keys[i][0])
			continue;
		char path[600];
		snprintf(path, sizeof(path), "%s.dat", keys[i]);
		char full[700];
		players_path(world_dir, path, full, sizeof(full));
		if(file_exists(full))
			return false;
	}

	static struct server_player p;
	static struct item_data items[INVENTORY_SIZE];
	bool left = false;
	for(int i = 0; i < LEGACY_SOURCES; i++) {
		if(!present[i])
			continue;
		if(!keys[i] || !keys[i][0]) {
			left = true;
			continue;
		}
		if(!read_source(world_dir, (enum legacy_source)i, &p, items)
		   || !player_save_store(world_dir, keys[i], &p)
		   || !mark(world_dir, taken_mark[i]))
			return false;
	}
	if(!left)
		mark(world_dir, DONE_MARK);
	return true;
}

void legacy_players_mark_new(const char* world_dir) {
	char dir[600];
	snprintf(dir, sizeof(dir), "%s/players", world_dir);
	LEGACY_MKDIR(dir); /* fails quietly when it is there already */
	mark(world_dir, DONE_MARK);
}

bool legacy_players_level_dat_free(const char* world_dir) {
	if(marked(world_dir, DONE_MARK)
	   || marked(world_dir, taken_mark[LEGACY_PLAYER1]))
		return true;
	/* no release player 1 in it at all */
	bool present[LEGACY_SOURCES];
	legacy_players_pending(world_dir, present);
	return !present[LEGACY_PLAYER1];
}
