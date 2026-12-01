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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define PLAYER_SAVE_MKDIR(path) _mkdir(path)
#else
#define PLAYER_SAVE_MKDIR(path) mkdir(path, 0755)
#endif

#include "player_save.h"
#include "server_interface.h"
#include "server_local.h"
#include "wire.h"

#define PLAYER_SAVE_MAGIC 0x43565850u /* "CVXP" */
#define PLAYER_SAVE_VERSION 1
#define PLAYER_SAVE_MAX (64u * 1024u)

/* file name from a player name: only [A-Za-z0-9_-], never empty */
static void player_save_path(const char* world_dir, const char* name,
							 char* out, size_t size, bool create_dir) {
	char safe[24];
	size_t n = 0;
	for(const char* c = name; *c && n < sizeof(safe) - 1; c++) {
		bool ok = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')
			|| (*c >= '0' && *c <= '9') || *c == '_' || *c == '-';
		safe[n++] = ok ? *c : '_';
	}
	if(n == 0)
		safe[n++] = '_';
	safe[n] = 0;

	char dir[600];
	snprintf(dir, sizeof(dir), "%s/players", world_dir);
	if(create_dir)
		PLAYER_SAVE_MKDIR(dir);
	snprintf(out, size, "%s/%s.dat", dir, safe);
}

static void w_item(struct wire_buf* b, const struct item_data* it) {
	wire_u16(b, it->id);
	wire_u8(b, it->durability);
	wire_u8(b, it->count);
}

static void r_item(struct wire_reader* r, struct item_data* it) {
	it->id = wire_get_u16(r);
	it->durability = wire_get_u8(r);
	it->count = wire_get_u8(r);
}

bool player_save_store(const char* world_dir, const char* name,
					   const struct server_player* p) {
	if(!world_dir || !world_dir[0] || !name || !p)
		return false;

	struct wire_buf b;
	wire_init(&b);
	wire_u32(&b, PLAYER_SAVE_MAGIC);
	wire_u16(&b, PLAYER_SAVE_VERSION);
	wire_f64(&b, p->x);
	wire_f64(&b, p->y);
	wire_f64(&b, p->z);
	wire_f32(&b, p->rx);
	wire_f32(&b, p->ry);
	wire_i8(&b, (int8_t)p->dimension);
	wire_i16(&b, p->health);
	wire_u8(&b, p->food);
	wire_f32(&b, p->saturation);
	wire_i32(&b, p->oxygen);
	wire_i32(&b, p->spawn_x);
	wire_i32(&b, p->spawn_y);
	wire_i32(&b, p->spawn_z);
	wire_f32(&b, p->fall_distance);
	wire_bool(&b, p->creative);
	wire_u16(&b, (uint16_t)p->inventory.hotbar_slot);
	wire_u16(&b, INVENTORY_SIZE);
	for(size_t i = 0; i < INVENTORY_SIZE; i++)
		w_item(&b, &p->inventory.items[i]);
	wire_u16(&b, CHEST_SIZE_STORAGE);
	for(size_t i = 0; i < CHEST_SIZE_STORAGE; i++)
		w_item(&b, &p->ender_chest_items[i]);

	bool ok = false;
	if(!b.oom) {
		char path[700];
		player_save_path(world_dir, name, path, sizeof(path), true);
		FILE* f = fopen(path, "wb");
		if(f) {
			ok = fwrite(b.data, 1, b.len, f) == b.len;
			fclose(f);
		}
	}
	wire_free(&b);
	return ok;
}

bool player_save_load(const char* world_dir, const char* name,
					  struct server_player* p) {
	if(!world_dir || !world_dir[0] || !name || !p)
		return false;

	char path[700];
	player_save_path(world_dir, name, path, sizeof(path), false);
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	uint8_t* data = malloc(PLAYER_SAVE_MAX);
	size_t len = data ? fread(data, 1, PLAYER_SAVE_MAX, f) : 0;
	fclose(f);
	if(!data)
		return false;

	struct wire_reader r;
	wire_reader_init(&r, data, len);
	bool ok = wire_get_u32(&r) == PLAYER_SAVE_MAGIC
		&& wire_get_u16(&r) == PLAYER_SAVE_VERSION;
	if(ok) {
		/* read into copies first: a truncated file must not leave the
		 * player half overwritten (inventory.items is a pointer, so it
		 * gets its own buffer) */
		struct server_player t = *p;
		struct item_data items[INVENTORY_SIZE];
		memcpy(items, p->inventory.items, sizeof(items));
		t.x = wire_get_f64(&r);
		t.y = wire_get_f64(&r);
		t.z = wire_get_f64(&r);
		t.rx = wire_get_f32(&r);
		t.ry = wire_get_f32(&r);
		t.dimension = wire_get_i8(&r) == WORLD_DIM_NETHER ? WORLD_DIM_NETHER
														   : WORLD_DIM_OVERWORLD;
		t.health = wire_get_i16(&r);
		t.food = wire_get_u8(&r);
		t.saturation = wire_get_f32(&r);
		t.oxygen = wire_get_i32(&r);
		t.spawn_x = wire_get_i32(&r);
		t.spawn_y = wire_get_i32(&r);
		t.spawn_z = wire_get_i32(&r);
		t.fall_distance = wire_get_f32(&r);
		t.creative = wire_get_bool(&r);
		uint16_t hotbar = wire_get_u16(&r);
		uint16_t inv_count = wire_get_u16(&r);
		for(size_t i = 0; i < inv_count; i++) {
			struct item_data it;
			r_item(&r, &it);
			if(i < INVENTORY_SIZE)
				items[i] = it;
		}
		uint16_t ender_count = wire_get_u16(&r);
		for(size_t i = 0; i < ender_count; i++) {
			struct item_data it;
			r_item(&r, &it);
			if(i < CHEST_SIZE_STORAGE)
				t.ender_chest_items[i] = it;
		}
		ok = !r.err;
		if(ok) {
			if(hotbar < INVENTORY_SIZE_HOTBAR)
				t.inventory.hotbar_slot = hotbar;
			if(t.health <= 0 || t.health > MAX_PLAYER_HEALTH)
				t.health = MAX_PLAYER_HEALTH;
			*p = t;
			memcpy(p->inventory.items, items, sizeof(items));
		}
	}
	free(data);
	return ok;
}
