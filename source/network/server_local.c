/*
	Copyright (c) 2022 ByteBit/xtreme8000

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

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <stdio.h>


#define PRESSURE_PLATE_DEBUG 0

#if 0
#define CAVEX_DEBUG_PRINTF(...) printf(__VA_ARGS__)
#else
#define CAVEX_DEBUG_PRINTF(...) ((void)0)
#endif

#include "../cglm/cglm.h"

#include "../item/window_container.h"
#include "../sound/sound.h"
#include "../particle.h"
#include "../platform/thread.h"
#include "../daytime.h"
#ifdef SPLITSCREEN
#include "../game/game_state.h"
#endif
#include "client_interface.h"
#include "server_out.h"
#include "net_host.h"
#include "deleted_players.h"
#include "legacy_players.h"
#include "player_save.h"
#include "../block/block_chest.h"
#include "protocol.h"
#include "inventory_logic.h"
#include "server_interface.h"
#include "server_local.h"

#ifdef BLOCK_LAT_DEBUG
#define BLOCK_LAT_PRINTF(...) printf(__VA_ARGS__)
#else
#define BLOCK_LAT_PRINTF(...)
#endif
#ifdef CAVEX_DEBUG_BLOCK_PLACEMENT
#define BLOCK_PLACE_SERVER_PRINTF(...) printf(__VA_ARGS__)
#else
#define BLOCK_PLACE_SERVER_PRINTF(...) ((void)0)
#endif
#include "server_world.h"
#include "complex_block_archive.h"
#include "../parson/parson.h"
#include "../entity/entity_monster.h"
#ifdef PLATFORM_WII
#include <malloc.h>
#include <ogc/system.h>
#endif

#ifdef PLATFORM_PC
// #define PORTAL_DEBUG
#endif

volatile int g_effective_view_distance = MAX_VIEW_DISTANCE;

/* Adaptive Chunk-Obergrenze: startet beim festen Schätzwert und justiert sich
 * per malloc-NULL-Rückmeldung auf die REAL erreichbare Zahl. Scheitert ein Laden
 * schon UNTERHALB dieser Grenze, ist die echte Grenze niedriger -> senken.
 * Wird bei stabiler Lage langsam wieder angehoben. So passt sich das Spiel an
 * die tatsächlich verfügbare (welt-/situationsabhängige) MEM2-Menge an, statt
 * sich auf einen fest verdrahteten Wert zu verlassen. */
static int g_chunk_cap = SERVER_CHUNK_HARD_CAP;

/* ---- CHUNK DEBUG ---- Auf 1 setzen, nur diese Datei neu kompilieren ---- */
#define CHUNK_MESHER_DEBUG 0
/* ----------------------------------------------------------------------- */
#define WORLD_GENERATOR_DEBUG 0
#if WORLD_GENERATOR_DEBUG && defined(PLATFORM_PC)
#define WORLD_GEN_LOG(...) fprintf(stderr, __VA_ARGS__)
#else
#define WORLD_GEN_LOG(...) ((void)0)
#endif
#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
#include <stdio.h>
#include <stdarg.h>
#include "../network/server_comunication.h"
/* Ring-Buffer: Server-Thread schreibt, Main-Thread liest+sendet.
 * Auf Single-Core PPC reichen volatile Indices ohne Mutex. */
#define _DBG_N   32
#define _DBG_LEN 192
static char _dbg_ring[_DBG_N][_DBG_LEN];
static volatile int _dbg_w = 0;
static volatile int _dbg_r = 0;

static void _cdbg(const char* fmt, ...) {
	int next = (_dbg_w + 1) % _DBG_N;
	if(next == _dbg_r) return;
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(_dbg_ring[_dbg_w], _DBG_LEN, fmt, ap);
	va_end(ap);
	_dbg_w = next;
}
void cdbg_flush(void) {
	while(_dbg_r != _dbg_w) {
		debug_send(_dbg_ring[_dbg_r]);
		_dbg_r = (_dbg_r + 1) % _DBG_N;
	}
}
#define CDBG(...) _cdbg(__VA_ARGS__)
#else
#define CDBG(...) ((void)0)
void cdbg_flush(void) {}
#endif

#define CHUNK_DIST2(x1, x2, z1, z2)                                            \
	(((x1) - (x2)) * ((x1) - (x2)) + ((z1) - (z2)) * ((z1) - (z2)))

#define ANIMAL_SPAWN_INTERVAL_TICKS 200
#define ANIMAL_NEARBY_LIMIT 2
#define ANIMAL_NEARBY_RADIUS 24
#define ANIMAL_SPAWN_MIN_DIST 8
#define ANIMAL_SPAWN_MAX_DIST 18
#define MONSTER_MAX_TORCH_LIGHT 0
#define MONSTER_MAX_DAY_SKY_LIGHT 0

static int64_t server_local_hash_seed_from_name(const char* name) {
	uint64_t hash = 1469598103934665603ULL;
	for(const unsigned char* p = (const unsigned char*)name; p && *p; p++) {
		hash ^= *p;
		hash *= 1099511628211ULL;
	}
	return (int64_t)hash;
}

static int64_t server_local_last_played(void) {
	static int64_t previous;
	int64_t current = (int64_t)time(NULL) * 1000;
	if(current <= previous)
		current = previous + 1;
	previous = current;
	return current;
}

/* the local players of this console, each under its own save key; a slot
 * that has not finished loading keeps its file (its state is no save) */
static void server_local_save_local_players(struct server_local* s) {
	const char* level_dir = string_get_cstr(s->level_name);
	for(int i = 0; i < s->num_players && i < SVOUT_LOCAL_SLOTS; i++) {
		const struct server_player* p = s->players[i];
		if(s->local_keys[i][0] && p->finished_loading)
			player_save_store(level_dir, s->local_keys[i], p);
	}
}

/* ------------------------------------------- chests of deleted players */

static void pending_chests_path(const struct server_local* s, char* out,
								size_t size) {
	snprintf(out, size, "%s/players/%s", string_get_cstr(s->level_name),
			 DELETED_PENDING_FILE);
}

/* the pending file lists the chests that are still to be placed */
static void pending_chests_store(const struct server_local* s) {
	char path[600];
	pending_chests_path(s, path, sizeof(path));
	if(s->pending_chest_count == 0) {
		remove(path);
		return;
	}
	FILE* f = fopen(path, "wb");
	if(!f)
		return;
	for(int i = 0; i < s->pending_chest_count; i++)
		fprintf(f, "%s\n", s->pending_chests[i].key);
	fclose(f);
}

/* done with a deleted player: its save goes, so does its line */
static void pending_chest_finish(struct server_local* s, int index) {
	char save[700];
	snprintf(save, sizeof(save), "%s/players/%s.dat",
			 string_get_cstr(s->level_name), s->pending_chests[index].key);
	remove(save);
	s->pending_chests[index] = s->pending_chests[--s->pending_chest_count];
	pending_chests_store(s);
}

/* world load: read the chests the menu queued, with the player's last
 * position and items from its save */
static void server_local_load_pending_chests(struct server_local* s) {
	s->pending_chest_count = 0;
	char path[600];
	pending_chests_path(s, path, sizeof(path));
	FILE* f = fopen(path, "rb");
	if(!f)
		return;

	static struct server_player p;
	static struct item_data items[INVENTORY_SIZE];
	char line[64];
	bool dropped = false;
	while(fgets(line, sizeof(line), f)
		  && s->pending_chest_count < MAX_PENDING_CHESTS) {
		line[strcspn(line, "\r\n")] = 0;
		if(!line[0])
			continue;
		memset(&p, 0, sizeof(p));
		memset(items, 0, sizeof(items));
		p.inventory.items = items;
		p.inventory.capacity = INVENTORY_SIZE;
		if(!player_save_load(string_get_cstr(s->level_name), line, &p)) {
			dropped = true; /* no save (any more): nothing to place */
			continue;
		}
		struct pending_chest* c = s->pending_chests + s->pending_chest_count++;
		snprintf(c->key, sizeof(c->key), "%s", line);
		c->dimension = p.dimension;
		/* player y is the eye position, about 1.62 above the feet */
		c->x = (int)floor(p.x);
		c->y = (int)floor(p.y - 1.62 + 0.01);
		c->z = (int)floor(p.z);
		c->placed = false;
		c->item_count = deleted_players_chest_items(
			items, p.inventory.picked_item, c->items, MAX_CHEST_SLOTS);
	}
	fclose(f);
	if(dropped)
		pending_chests_store(s);
}

static bool block_is_air(struct server_world* w, int x, int y, int z) {
	struct block_data b;
	return y > 0 && y < WORLD_HEIGHT && server_world_get_block(w, x, y, z, &b)
		&& b.type == BLOCK_AIR;
}

static bool block_is_ground(struct server_world* w, int x, int y, int z) {
	struct block_data b;
	return server_world_get_block(w, x, y, z, &b) && b.type != BLOCK_AIR;
}

/* a free spot for a chest near (x, y, z): air for the chest (and its right
 * half at x-1 for a double chest), preferably on the ground. False if none
 * is within reach. */
static bool find_chest_spot(struct server_world* w, int x, int y, int z,
							bool twin, int* out_x, int* out_y, int* out_z) {
	static const int dys[] = {0, 1, -1, 2, -2, 3, -3};
	for(int pass = 0; pass < 2; pass++) { /* 0: on the ground, 1: anywhere */
		for(int r = 0; r <= 8; r++) {
			for(int dx = -r; dx <= r; dx++) {
				for(int dz = -r; dz <= r; dz++) {
					if(abs(dx) != r && abs(dz) != r)
						continue; /* only the ring of radius r */
					for(size_t k = 0; k < sizeof(dys) / sizeof(dys[0]); k++) {
						int cx = x + dx, cy = y + dys[k], cz = z + dz;
						if(!block_is_air(w, cx, cy, cz)
						   || (twin && !block_is_air(w, cx - 1, cy, cz)))
							continue;
						if(pass == 0
						   && (!block_is_ground(w, cx, cy - 1, cz)
							   || (twin && !block_is_ground(w, cx - 1, cy - 1, cz))))
							continue;
						*out_x = cx;
						*out_y = cy;
						*out_z = cz;
						return true;
					}
				}
			}
		}
	}
	return false;
}

/* the world was saved with the placed chests: only now their players'
 * saves and lines go (a crash before that places them again) */
static void server_local_finish_placed_chests(struct server_local* s) {
	for(int i = 0; i < s->pending_chest_count; i++)
		if(s->pending_chests[i].placed)
			pending_chest_finish(s, i--);
}

/* place the chests whose area is loaded now */
static void server_local_place_pending_chests(struct server_local* s) {
	for(int i = 0; i < s->pending_chest_count; i++) {
		struct pending_chest* c = s->pending_chests + i;
		if(c->placed)
			continue;
		if(c->item_count == 0) {
			pending_chest_finish(s, i--); /* nothing to keep */
			continue;
		}
		struct server_world* w = &s->worlds[WDIM_IDX(c->dimension)];
		struct block_data probe;
		if(!w->initialized
		   || !server_world_get_block(w, c->x, c->y, c->z, &probe))
			continue; /* not loaded yet */

		int storage = -1;
		for(int k = 0; k < MAX_CHESTS && storage < 0; k++)
			if(s->chest_pos[k].y < 0)
				storage = k;
		bool twin = c->item_count > CHEST_SIZE_STORAGE;
		int x, y, z;
		if(storage < 0 || !find_chest_spot(w, c->x, c->y, c->z, twin, &x, &y, &z))
			continue; /* no room (yet): try again later */

		s->chest_pos[storage] = (struct complex_block_pos) {x, y, z};
		memset(s->chest_items[storage], 0, sizeof(s->chest_items[storage]));
		memcpy(s->chest_items[storage], c->items,
			   sizeof(c->items[0]) * (size_t)c->item_count);
		/* facing 0: the right half of a double chest is at x - 1 */
		server_world_set_block_in(s, w, x, y, z,
								  (struct block_data) {
									  .type = BLOCK_CHEST,
									  .metadata = twin ? CHEST_DOUBLE_LEFT : 0,
								  });
		if(twin)
			server_world_set_block_in(s, w, x - 1, y, z,
									  (struct block_data) {
										  .type = BLOCK_CHEST,
										  .metadata = CHEST_DOUBLE_RIGHT,
									  });
		c->placed = true;
	}
}

static const int server_local_spawn_animals[] = {
	ANIMAIL_PIG,
	ANIMAIL_SHEEP,
};

/* Natural server-side Creeper spawning.  Spawn eggs and spawners are
 * independent of this switch. */
#define SERVER_LOCAL_NATURAL_CREEPER_SPAWN 1

static const int server_local_spawn_dark_monsters[] = {
#if SERVER_LOCAL_NATURAL_CREEPER_SPAWN
	MONSTER_CREEPER,
#else
	-1,
#endif
};

static bool server_local_is_spawn_animal(int monster_id) {
	for(size_t i = 0; i < sizeof(server_local_spawn_animals)
						 / sizeof(server_local_spawn_animals[0]);
		i++) {
		if(server_local_spawn_animals[i] == monster_id)
			return true;
	}

	return false;
}

static bool server_local_is_spawn_dark_monster(int monster_id) {
	for(size_t i = 0; i < sizeof(server_local_spawn_dark_monsters)
						 / sizeof(server_local_spawn_dark_monsters[0]);
		i++) {
		if(server_local_spawn_dark_monsters[i] == monster_id)
			return true;
	}

	return false;
}

static bool server_local_is_daytime(const struct server_local* s) {
	assert(s);

	float time = fmodf((float)s->world_time, (float)DAY_LENGTH_TICKS);
	/* Day is tick 0 to 13000, night is 13000 until the day wraps to 0. */
	return time >= 0.0f && time < 13000.0f;
}

struct server_stats server_stats = {.chunks.free_mb = -1};

void server_stats_reset_gen(void) {
	server_stats.gen.built = 0;
	server_stats.gen.chunks_per_sec = 0.0f;
	server_stats.gen.percent = 0;
	server_stats.gen.active = false;
	server_stats.chunks.corrupt = 0;
	server_stats.chunks.no_memory = 0;
	server_stats.chunks.read_failures = 0;
}

/* Largest view distance requested by any active player (0 = not reported
 * yet -> default). */
static int server_local_requested_view_distance(const struct server_local* s) {
	int vd = 0;
#ifdef SPLITSCREEN
	for(int i = 0; i < s->players_cap; i++)
		if(s->players[i]->active && s->players[i]->view_distance > vd)
			vd = s->players[i]->view_distance;
#else
	vd = s->player.view_distance;
#endif
	return vd > 0 ? vd : SERVER_DEFAULT_VIEW_DISTANCE;
}

#ifdef SPLITSCREEN
/* Tell the client how long player i has been standing in a portal. Only sent
 * on change; retried next tick if the client queue is full. */
static void server_local_send_portal_ticks(struct server_local* s, int i) {
	struct server_player* p = s->players[i];
	if(p->portal_ticks == p->portal_ticks_sent)
		return;
	if(svout_rpc_try_send(&(struct client_rpc) {
		   CRPC_PLAYER_ID(i)
		   .type = CRPC_PORTAL_TICKS,
		   .payload.portal_ticks.ticks = (int16_t)p->portal_ticks,
	   }))
		p->portal_ticks_sent = p->portal_ticks;
}
#endif

static bool server_local_damage_enabled(const struct server_local* s) {
#if defined(FAST_MOVE) || defined(FAST_MOVING)
	return !s->debug_no_damage;
#else
	(void)s;
	return true;
#endif
}

static size_t server_local_count_nearby_animals(struct server_local* s, float px,
												float py, float pz, float radius) {
	assert(s);

	size_t count = 0;
	float radius2 = radius * radius;

	dict_entity_it_t it;
	dict_entity_it(it, s->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_MONSTER
		   && server_local_is_spawn_animal(e->data.monster.id)) {
			float dx = e->pos[0] - px;
			float dy = e->pos[1] - py;
			float dz = e->pos[2] - pz;
			if(dx * dx + dy * dy + dz * dz <= radius2)
				count++;
		}
		dict_entity_next(it);
	}

	return count;
}

static int server_local_choose_spawn_animal(struct server_local* s) {
	assert(s);

	size_t count = sizeof(server_local_spawn_animals)
				   / sizeof(server_local_spawn_animals[0]);
	return server_local_spawn_animals[rand_gen_range(&s->rand_src, 0, count)];
}

static size_t server_local_count_nearby_dark_monsters(struct server_local* s,
													  float px, float py,
													  float pz, float radius) {
	assert(s);

	size_t count = 0;
	float radius2 = radius * radius;

	dict_entity_it_t it;
	dict_entity_it(it, s->entities);
	while(!dict_entity_end_p(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e && e->type == ENTITY_MONSTER
		   && server_local_is_spawn_dark_monster(e->data.monster.id)) {
			float dx = e->pos[0] - px;
			float dy = e->pos[1] - py;
			float dz = e->pos[2] - pz;
			if(dx * dx + dy * dy + dz * dz <= radius2)
				count++;
		}
		dict_entity_next(it);
	}

	return count;
}

static int server_local_choose_spawn_dark_monster(struct server_local* s) {
	assert(s);

	size_t count = sizeof(server_local_spawn_dark_monsters)
				   / sizeof(server_local_spawn_dark_monsters[0]);
	return server_local_spawn_dark_monsters[rand_gen_range(&s->rand_src, 0,
														   count)];
}

static bool server_local_is_dark_monster_spawn(const struct server_local* s,
												   const struct block_data* body,
												   const struct block_data* head) {
	assert(s && body && head);

	if(body->torch_light > MONSTER_MAX_TORCH_LIGHT
	   || head->torch_light > MONSTER_MAX_TORCH_LIGHT)
		return false;

	/* Stored sky light stays 15 under open sky even at night, so the time of
	 * day decides: at night open ground is dark enough, during the day the
	 * spot must get no sky light at all (cave, overhang, ...). */
	if(server_local_is_daytime(s)
	   && (body->sky_light > MONSTER_MAX_DAY_SKY_LIGHT
		   || head->sky_light > MONSTER_MAX_DAY_SKY_LIGHT))
		return false;

	return true;
}

static bool server_local_find_animal_spawn(struct server_local* s, float px,
										   float pz, vec3 out_pos) {
	assert(s && out_pos);

	for(int attempt = 0; attempt < 12; attempt++) {
		int sx = (int)floorf(px)
				 + rand_gen_range(&s->rand_src, -ANIMAL_SPAWN_MAX_DIST,
								  ANIMAL_SPAWN_MAX_DIST + 1);
		int sz = (int)floorf(pz)
				 + rand_gen_range(&s->rand_src, -ANIMAL_SPAWN_MAX_DIST,
								  ANIMAL_SPAWN_MAX_DIST + 1);
		int dx = sx - (int)floorf(px);
		int dz = sz - (int)floorf(pz);
		int dist2 = dx * dx + dz * dz;

		if(dist2 < ANIMAL_SPAWN_MIN_DIST * ANIMAL_SPAWN_MIN_DIST
		   || dist2 > ANIMAL_SPAWN_MAX_DIST * ANIMAL_SPAWN_MAX_DIST)
			continue;

		struct block_data ground, body, head;
		for(int y = WORLD_HEIGHT - 2; y >= 1; y--) {
			if(!server_world_get_block(AWORLD(s), sx, y - 1, sz, &ground)
			   || !server_world_get_block(AWORLD(s), sx, y, sz, &body)
			   || !server_world_get_block(AWORLD(s), sx, y + 1, sz, &head))
				break;

			if((ground.type == BLOCK_GRASS || ground.type == BLOCK_DIRT)
			   && body.type == BLOCK_AIR && head.type == BLOCK_AIR) {
				out_pos[0] = (float)sx + 0.5f;
				out_pos[1] = (float)y;
				out_pos[2] = (float)sz + 0.5f;
				return true;
			}
		}
	}

	return false;
}

static bool server_local_find_dark_monster_spawn(struct server_local* s, float px,
												 float pz, vec3 out_pos) {
	assert(s && out_pos);

	for(int attempt = 0; attempt < 32; attempt++) {
		int sx = (int)floorf(px)
				 + rand_gen_range(&s->rand_src, -ANIMAL_SPAWN_MAX_DIST,
								  ANIMAL_SPAWN_MAX_DIST + 1);
		int sz = (int)floorf(pz)
				 + rand_gen_range(&s->rand_src, -ANIMAL_SPAWN_MAX_DIST,
								  ANIMAL_SPAWN_MAX_DIST + 1);
		int dx = sx - (int)floorf(px);
		int dz = sz - (int)floorf(pz);
		int dist2 = dx * dx + dz * dz;

		if(dist2 < ANIMAL_SPAWN_MIN_DIST * ANIMAL_SPAWN_MIN_DIST
		   || dist2 > ANIMAL_SPAWN_MAX_DIST * ANIMAL_SPAWN_MAX_DIST)
			continue;

		struct block_data ground, body, head;
		for(int y = WORLD_HEIGHT - 2; y >= 1; y--) {
			if(!server_world_get_block(AWORLD(s), sx, y - 1, sz, &ground)
			   || !server_world_get_block(AWORLD(s), sx, y, sz, &body)
			   || !server_world_get_block(AWORLD(s), sx, y + 1, sz, &head))
				break;

			if((blocks[ground.type] && !blocks[ground.type]->can_see_through)
			   && body.type == BLOCK_AIR && head.type == BLOCK_AIR
			   && server_local_is_dark_monster_spawn(s, &body, &head)) {
				out_pos[0] = (float)sx + 0.5f;
				out_pos[1] = (float)y;
				out_pos[2] = (float)sz + 0.5f;
				return true;
			}
		}
	}

	return false;
}

static void server_local_try_spawn_nearby_animal(struct server_local* s, float px,
												 float py, float pz) {
	assert(s);

	if(!s->worlds[0].generator.finisher_animals)
		return;

	if(!server_local_is_daytime(s))
		return;

	if(s->world_time % ANIMAL_SPAWN_INTERVAL_TICKS != 0)
		return;

	if(server_local_count_nearby_animals(s, px, py, pz, ANIMAL_NEARBY_RADIUS)
	   >= ANIMAL_NEARBY_LIMIT)
		return;

	vec3 spawn_pos;
	if(server_local_find_animal_spawn(s, px, pz, spawn_pos))
		server_local_spawn_monster(spawn_pos,
								   server_local_choose_spawn_animal(s), s);
}

static void server_local_try_spawn_nearby_dark_monster(struct server_local* s,
														   float px, float py,
														   float pz) {
	assert(s);

#if !SERVER_LOCAL_NATURAL_CREEPER_SPAWN
	(void)px;
	(void)py;
	(void)pz;
	return;
#endif

	if(s->world_time % ANIMAL_SPAWN_INTERVAL_TICKS != 0)
		return;

	if(server_local_count_nearby_dark_monsters(
		   s, px, py, pz, ANIMAL_NEARBY_RADIUS)
	   >= ANIMAL_NEARBY_LIMIT)
		return;

	vec3 spawn_pos;
	if(server_local_find_dark_monster_spawn(s, px, pz, spawn_pos))
		server_local_spawn_monster(
			spawn_pos, server_local_choose_spawn_dark_monster(s), s);
}


/* ---- Nether portal helpers -------------------------------------------- */

#define PORTAL_MAX_SIDE 22  /* max interior dimension in each axis */

static bool portal_scan_axis(struct server_local* s,
                              int sx, int sy, int sz,
                              int hdx, int hdz) {
	struct block_data blk;

	/* find vertical bounds (y) starting from sy */
	int y_min = sy, y_max = sy;
	while(y_min > 0) {
		if(!server_world_get_block(AWORLD(s), sx, y_min - 1, sz, &blk)
		   || blk.type != BLOCK_AIR)
			break;
		if(sy - (--y_min) > PORTAL_MAX_SIDE)
			return false;
	}
	while(y_max < WORLD_HEIGHT - 1) {
		if(!server_world_get_block(AWORLD(s), sx, y_max + 1, sz, &blk)
		   || blk.type != BLOCK_AIR)
			break;
		if((++y_max) - sy > PORTAL_MAX_SIDE)
			return false;
	}

	/* find horizontal bounds along (hdx, hdz) starting from h=0 */
	int h_min = 0, h_max = 0;
	while(true) {
		int nh = h_min - 1;
		if(!server_world_get_block(AWORLD(s), sx + hdx * nh, sy, sz + hdz * nh, &blk)
		   || blk.type != BLOCK_AIR)
			break;
		h_min = nh;
		if(-h_min > PORTAL_MAX_SIDE)
			return false;
	}
	while(true) {
		int nh = h_max + 1;
		if(!server_world_get_block(AWORLD(s), sx + hdx * nh, sy, sz + hdz * nh, &blk)
		   || blk.type != BLOCK_AIR)
			break;
		h_max = nh;
		if(h_max > PORTAL_MAX_SIDE)
			return false;
	}

	int width  = h_max - h_min + 1;
	int height = y_max - y_min + 1;
	if(width < 2 || height < 3)
		return false;

	/* verify top/bottom border = obsidian */
	for(int h = h_min; h <= h_max; h++) {
		int nx = sx + hdx * h, nz = sz + hdz * h;
		if(!server_world_get_block(AWORLD(s), nx, y_min - 1, nz, &blk)
		   || blk.type != BLOCK_OBSIDIAN)
			return false;
		if(!server_world_get_block(AWORLD(s), nx, y_max + 1, nz, &blk)
		   || blk.type != BLOCK_OBSIDIAN)
			return false;
	}

	/* verify left/right border = obsidian, interior = air */
	for(int y = y_min; y <= y_max; y++) {
		if(!server_world_get_block(AWORLD(s), sx + hdx * (h_min - 1), y,
		                           sz + hdz * (h_min - 1), &blk)
		   || blk.type != BLOCK_OBSIDIAN)
			return false;
		if(!server_world_get_block(AWORLD(s), sx + hdx * (h_max + 1), y,
		                           sz + hdz * (h_max + 1), &blk)
		   || blk.type != BLOCK_OBSIDIAN)
			return false;
		for(int h = h_min; h <= h_max; h++) {
			if(!server_world_get_block(AWORLD(s), sx + hdx * h, y,
			                           sz + hdz * h, &blk)
			   || blk.type != BLOCK_AIR)
				return false;
		}
	}

	/* valid frame — fill interior with portal blocks */
	uint8_t meta = (hdx != 0) ? 1 : 0;
	for(int y = y_min; y <= y_max; y++) {
		for(int h = h_min; h <= h_max; h++) {
			server_world_set_block(s, sx + hdx * h, y, sz + hdz * h,
			                       (struct block_data) {
			                           .type        = BLOCK_PORTAL,
			                           .metadata    = meta,
			                           .sky_light   = 0,
			                           .torch_light = 0,
			                       });
		}
	}

	/* Portal im aktuellen Spieler-Dimension registrieren.
	 * Eintragspunkt: linke untere Ecke des Innenraums (h_min, y_min). */
	int reg_x = sx + hdx * h_min;
	int reg_z = sz + hdz * h_min;
	server_local_register_portal(s, reg_x, y_min, reg_z,
	                              s->players[s->active_player_id]->dimension);
	return true;
}

bool server_local_try_portal(struct server_local* s, int x, int y, int z) {
	return portal_scan_axis(s, x, y, z, 1, 0)
	    || portal_scan_axis(s, x, y, z, 0, 1);
}

void server_local_collapse_portal(struct server_local* s, int x, int y, int z) {
#define MAX_PORTAL_BLOCKS 600
	int sx[MAX_PORTAL_BLOCKS], sy[MAX_PORTAL_BLOCKS], sz[MAX_PORTAL_BLOCKS];
	int top = 0;

	struct block_data blk;
	if(!server_world_get_block(AWORLD(s), x, y, z, &blk)
	   || blk.type != BLOCK_PORTAL)
		return;

	/* Bounding-Box der tatsächlich kollabierten Portal-Blöcke mitführen,
	 * damit nur DIESES Portal aus der Registry entfernt wird (und nicht
	 * benachbarte, eigenständige Portale im pauschalen 8-Block-Radius). */
	int min_x = x, max_x = x, min_z = z, max_z = z;

	sx[top] = x; sy[top] = y; sz[top] = z; top++;
	server_world_set_block(s, x, y, z,
	                       (struct block_data) {.type = BLOCK_AIR});

	static const int dirs[6][3] = {
	    {1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}
	};
	while(top > 0) {
		top--;
		int cx = sx[top], cy = sy[top], cz = sz[top];
		for(int d = 0; d < 6; d++) {
			int nx = cx + dirs[d][0];
			int ny = cy + dirs[d][1];
			int nz = cz + dirs[d][2];
			if(!server_world_get_block(AWORLD(s), nx, ny, nz, &blk)
			   || blk.type != BLOCK_PORTAL)
				continue;
			if(top >= MAX_PORTAL_BLOCKS)
				continue;
			if(nx < min_x) min_x = nx;
			if(nx > max_x) max_x = nx;
			if(nz < min_z) min_z = nz;
			if(nz > max_z) max_z = nz;
			sx[top] = nx; sy[top] = ny; sz[top] = nz; top++;
			server_world_set_block(s, nx, ny, nz,
			                       (struct block_data) {.type = BLOCK_AIR});
		}
	}

	/* Nur registrierte Portale löschen, deren Position INNERHALB der
	 * kollabierten Region liegt (±1 Block Toleranz für die Frame-Kante).
	 * Ein separates Portal daneben bleibt erhalten. */
	enum world_dim dim = s->players[s->active_player_id]->dimension;
	int di = WDIM_IDX(dim);
	for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
		if(!s->portal_registry[di][i].valid) continue;
		int rx = s->portal_registry[di][i].x;
		int rz = s->portal_registry[di][i].z;
		if(rx >= min_x - 1 && rx <= max_x + 1
		   && rz >= min_z - 1 && rz <= max_z + 1) {
#ifdef PORTAL_DEBUG
			CAVEX_DEBUG_PRINTF("[PORTAL] collapse: removing slot=%d x=%d y=%d z=%d dim=%s "
			       "(in collapsed region x[%d..%d] z[%d..%d])\n",
			       i, rx, s->portal_registry[di][i].y, rz, di ? "NETHER" : "OW",
			       min_x, max_x, min_z, max_z);
#endif
			s->portal_registry[di][i].valid = false;
		}
	}
#undef MAX_PORTAL_BLOCKS
}

/* ---- Portal-Registrierung ---- */

/* Registriert ein Portal an (x, y, z) in der gegebenen Dimension.
 * Doppeleinträge im Umkreis von 4 Blöcken werden übersprungen. */
/* Debug: gesamte Portal-Registry beider Dimensionen ausgeben. */
void server_local_dump_portal_registry(struct server_local* s, const char* tag) {
#ifdef PORTAL_DEBUG
	const char* dim_name[2] = {"OW    ", "NETHER"};

	CAVEX_DEBUG_PRINTF("[PORTAL] ===== Registry dump (%s) =====\n", tag ? tag : "");
#endif

	for(int di = 0; di < 2; di++) {
#ifdef PORTAL_DEBUG
		int count = 0;
#endif
		for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
			if(!s->portal_registry[di][i].valid) continue;
#ifdef PORTAL_DEBUG
			CAVEX_DEBUG_PRINTF("[PORTAL]   %s [%d] x=%d y=%d z=%d\n",
			       dim_name[di], i,
			       s->portal_registry[di][i].x,
			       s->portal_registry[di][i].y,
			       s->portal_registry[di][i].z);

			count++;
#endif
		}
#ifdef PORTAL_DEBUG
		if(count == 0)
			CAVEX_DEBUG_PRINTF("[PORTAL]   %s (empty)\n", dim_name[di]);
#endif
	}
#ifdef PORTAL_DEBUG
	CAVEX_DEBUG_PRINTF("[PORTAL] ================================\n");
#endif
}

void server_local_register_portal(struct server_local* s,
                                   int x, int y, int z,
                                   enum world_dim dim) {
	int di = WDIM_IDX(dim);
	/* Duplikat-Check */
	for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
		if(!s->portal_registry[di][i].valid) continue;
		if(abs(s->portal_registry[di][i].x - x) <= 4
		   && abs(s->portal_registry[di][i].z - z) <= 4) {
#ifdef PORTAL_DEBUG
			CAVEX_DEBUG_PRINTF("[PORTAL] register SKIP (duplicate of x=%d z=%d) "
			       "new x=%d y=%d z=%d dim=%s\n",
			       s->portal_registry[di][i].x, s->portal_registry[di][i].z,
			       x, y, z, di ? "NETHER" : "OW");
#endif
			return;
		}
	}
	/* Freien Slot suchen */
	for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
		if(!s->portal_registry[di][i].valid) {
			s->portal_registry[di][i].x     = x;
			s->portal_registry[di][i].y     = y;
			s->portal_registry[di][i].z     = z;
			s->portal_registry[di][i].valid = true;
#ifdef PORTAL_DEBUG
			CAVEX_DEBUG_PRINTF("[PORTAL] register OK slot=%d x=%d y=%d z=%d dim=%s\n",
			       i, x, y, z, di ? "NETHER" : "OW");
#endif
			return;
		}
	}
#ifdef PORTAL_DEBUG
			CAVEX_DEBUG_PRINTF("[PORTAL] register FAILED (no free slot) "
	       "x=%d y=%d z=%d dim=%s\n", x, y, z, di ? "NETHER" : "OW");
#endif
}

/* Entfernt alle Portaleinträge innerhalb von 8 Blöcken XZ um (x, z). */
void server_local_unregister_portal(struct server_local* s,
                                     int x, int y, int z,
                                     enum world_dim dim) {
	(void)y;
	int di = WDIM_IDX(dim);
	for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
		if(!s->portal_registry[di][i].valid) continue;
		if(abs(s->portal_registry[di][i].x - x) <= 8
		   && abs(s->portal_registry[di][i].z - z) <= 8) {
#ifdef PORTAL_DEBUG
			CAVEX_DEBUG_PRINTF("[PORTAL] unregister slot=%d x=%d y=%d z=%d dim=%s "
			       "(nahe x=%d z=%d)\n",
			       i, s->portal_registry[di][i].x, s->portal_registry[di][i].y,
			       s->portal_registry[di][i].z, di ? "NETHER" : "OW", x, z);
#endif

			s->portal_registry[di][i].valid = false;
		}
	}
}

/* Sucht das nächste registrierte Portal in der Zieldimension
 * im Umkreis 'radius' Blöcke (XZ) um (dest_x, dest_z).
 * Gibt 1 zurück und setzt *out_x / *out_y / *out_z wenn gefunden. */
static int server_local_find_registered_portal(struct server_local* s,
                                                int dest_x, int dest_z,
                                                enum world_dim dim,
                                                int radius,
                                                int* out_x, int* out_y,
                                                int* out_z) {
	int di = WDIM_IDX(dim);
	int best_dist2 = -1;

	for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
		if(!s->portal_registry[di][i].valid) continue;
		int dx = s->portal_registry[di][i].x - dest_x;
		int dz = s->portal_registry[di][i].z - dest_z;
		int d2 = dx * dx + dz * dz;
		if(d2 > radius * radius) continue;
		if(best_dist2 < 0 || d2 < best_dist2) {
			best_dist2 = d2;
			*out_x = s->portal_registry[di][i].x;
			*out_y = s->portal_registry[di][i].y;
			*out_z = s->portal_registry[di][i].z;
		}
	}
	return best_dist2 >= 0;
}

/* Speichert die Portal-Registry in <level>/portals.json. */
void server_local_save_portal_registry(struct server_local* s) {
	JSON_Value* root = json_value_init_object();
	JSON_Object* obj = json_value_get_object(root);

	const char* dim_keys[2] = {"overworld", "nether"};
	for(int di = 0; di < 2; di++) {
		JSON_Value* arr_val = json_value_init_array();
		JSON_Array* arr     = json_value_get_array(arr_val);
		for(int i = 0; i < MAX_PORTAL_ENTRIES; i++) {
			if(!s->portal_registry[di][i].valid) continue;
			JSON_Value*  ev = json_value_init_object();
			JSON_Object* eo = json_value_get_object(ev);
			json_object_set_number(eo, "x", s->portal_registry[di][i].x);
			json_object_set_number(eo, "y", s->portal_registry[di][i].y);
			json_object_set_number(eo, "z", s->portal_registry[di][i].z);
			json_array_append_value(arr, ev);
		}
		json_object_set_value(obj, dim_keys[di], arr_val);
	}

	char path[512];
	snprintf(path, sizeof(path), "%s/portals.json",
	         string_get_cstr(s->level_name));
	json_serialize_to_file(root, path);
	json_value_free(root);
}

/* Lädt die Portal-Registry aus <level>/portals.json. */
void server_local_load_portal_registry(struct server_local* s) {
	char path[512];
	snprintf(path, sizeof(path), "%s/portals.json",
	         string_get_cstr(s->level_name));

	JSON_Value* root = json_parse_file(path);
	if(!root) return;
	JSON_Object* obj = json_value_get_object(root);
	if(!obj) { json_value_free(root); return; }

	const char* dim_keys[2] = {"overworld", "nether"};
	for(int di = 0; di < 2; di++) {
		JSON_Array* arr = json_object_get_array(obj, dim_keys[di]);
		if(!arr) continue;
		size_t n = json_array_get_count(arr);
		for(size_t k = 0; k < n; k++) {
			JSON_Object* eo = json_array_get_object(arr, k);
			if(!eo) continue;
			int x = (int)json_object_get_number(eo, "x");
			int y = (int)json_object_get_number(eo, "y");
			int z = (int)json_object_get_number(eo, "z");
			enum world_dim d = (di == 1) ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
			server_local_register_portal(s, x, y, z, d);
		}
	}
	json_value_free(root);
}

/* ---- Nether-Portal Teleportation ---- */

/* Prüft ob ein Block ein geeigneter fester Untergrund ist
 * (nicht Luft, kein Wasser, keine Lava, kein Portal). */
/* Echte feste Untergrund-Blöcke: Vegetation, Flüssigkeiten und transparente
 * Blöcke sind kein Untergrund für ein Portal. */
static bool server_local_is_solid_ground(uint8_t type) {
	switch(type) {
	/* Luft / Transparentes */
	case BLOCK_AIR:
	case BLOCK_PORTAL:
	case BLOCK_WATER_STILL: case BLOCK_WATER_FLOW:
	case BLOCK_LAVA_STILL:  case BLOCK_LAVA_FLOW:
	/* Vegetation / nicht-solide Blöcke */
	case BLOCK_TALL_GRASS:
	case BLOCK_SAPLING:
	case BLOCK_FLOWER: case BLOCK_ROSE:
	case BLOCK_BROWM_MUSHROOM: case BLOCK_RED_MUSHROOM:
	case BLOCK_FIRE:
	case BLOCK_SNOW:
	case BLOCK_REED:
	case BLOCK_CACTUS:
	case BLOCK_LADDER:
	case BLOCK_VINE:
	case BLOCK_TORCH:
		return false;
	default:
		return true;
	}
}

/* Sucht in geladenen Chunks nach dem nächsten BLOCK_PORTAL im Umkreis
 * 'radius' Blöcke (XZ-Euklid) um (dest_x, ?, dest_z).
 * Gibt 1 zurück und setzt *out_x / *out_y / *out_z wenn ein Portal gefunden. */
static int __attribute__((unused)) server_local_find_portal_near(
                                          struct server_world* w,
                                          int dest_x, int dest_z,
                                          int radius,
                                          int* out_x, int* out_y, int* out_z) {
	int best_dist2 = -1;
	int chunk_r = radius / CHUNK_SIZE + 2;
	int dest_cx = WCOORD_CHUNK_OFFSET(dest_x);
	int dest_cz = WCOORD_CHUNK_OFFSET(dest_z);

	for(int dcx = -chunk_r; dcx <= chunk_r; dcx++) {
		for(int dcz = -chunk_r; dcz <= chunk_r; dcz++) {
			int cx = dest_cx + dcx;
			int cz = dest_cz + dcz;

			/* Schnell-Check: Chunk geladen? */
			struct block_data probe;
			if(!server_world_get_block(w,
			       cx * CHUNK_SIZE + 8, 64, cz * CHUNK_SIZE + 8, &probe))
				continue;

			/* Spaltenweise nach Portal-Blöcken suchen */
			for(int lx = 0; lx < CHUNK_SIZE; lx++) {
				for(int lz = 0; lz < CHUNK_SIZE; lz++) {
					int wx = cx * CHUNK_SIZE + lx;
					int wz = cz * CHUNK_SIZE + lz;
					int ddx = wx - dest_x, ddz = wz - dest_z;
					int d2  = ddx * ddx + ddz * ddz;
					if(d2 > radius * radius) continue;

					/* Untersten Portal-Block mit festem Untergrund finden */
					for(int y = 1; y < WORLD_HEIGHT - 1; y++) {
						struct block_data blk;
						if(!server_world_get_block(w, wx, y, wz, &blk)) break;
						if(blk.type != BLOCK_PORTAL) continue;

						struct block_data below;
						server_world_get_block(w, wx, y - 1, wz, &below);
						if(!server_local_is_solid_ground(below.type)) continue;

						if(best_dist2 < 0 || d2 < best_dist2) {
							best_dist2 = d2;
							*out_x = wx;
							*out_y = y;
							*out_z = wz;
						}
						break;
					}
				}
			}
		}
	}
	return best_dist2 >= 0;
}

/* Baut ein Obsidian-Portal an der günstigsten Landposition nahe (*px_io, *pz_io).
 * Sucht zuerst einen 16-Block-XZ-Radius nach der nächsten gültigen Spalte.
 * Wenn nirgends Untergrund gefunden wird, baut es eine Netherrack/Erde-Plattform.
 * Gibt die Y-Koordinate der untersten Portal-Blöcke zurück.
 * *px_io / *pz_io werden auf die tatsächliche Bauposition aktualisiert. */
#define PORTAL_PLACE_RADIUS 16
static int server_local_place_destination_portal(struct server_local* s,
                                                  int* px_io, int* pz_io,
                                                  enum world_dim dim) {
	struct server_world* dw = &s->worlds[WDIM_IDX(dim)];
	int origin_x = *px_io, origin_z = *pz_io;

	int py       = -1;
	int best_x   = origin_x, best_z = origin_z;
	int best_dist2 = PORTAL_PLACE_RADIUS * PORTAL_PLACE_RADIUS + 1;

	/* Im Nether von Y=10 aufwärts, in der Oberwelt von oben abwärts suchen.
	 * So werden Portale an der Nether-Decke vermieden. */
	int y_start = (dim == WORLD_DIM_NETHER) ? 10 : (WORLD_HEIGHT - 3);
	int y_end   = (dim == WORLD_DIM_NETHER) ? 108 : 5;
	int y_inc   = (dim == WORLD_DIM_NETHER) ? 1 : -1;

	for(int dx = -PORTAL_PLACE_RADIUS; dx <= PORTAL_PLACE_RADIUS; dx++) {
		for(int dz = -PORTAL_PLACE_RADIUS; dz <= PORTAL_PLACE_RADIUS; dz++) {
			int d2 = dx * dx + dz * dz;
			if(d2 > PORTAL_PLACE_RADIUS * PORTAL_PLACE_RADIUS) continue;
			if(d2 >= best_dist2) continue; /* bereits bessere Spalte bekannt */

			int cx = origin_x + dx, cz = origin_z + dz;

			for(int y = y_start;
			    (y_inc > 0) ? (y < y_end) : (y >= y_end);
			    y += y_inc) {
				struct block_data here;
				if(!server_world_get_block(dw, cx, y, cz, &here)) break;
				if(!server_local_is_solid_ground(here.type)) continue;
				bool ok = true;
				for(int k = 1; k <= 4 && ok; k++) {
					struct block_data a;
					if(!server_world_get_block(dw, cx, y + k, cz, &a)) {
						ok = false; break;
					}
					if(k <= 3 && a.type != BLOCK_AIR) ok = false;
				}
				if(ok) {
					best_dist2 = d2;
					best_x = cx; best_z = cz;
					py = y + 1;
					break;
				}
			}
		}
	}

	/* Kein gültiger Untergrund im Radius: Plattform aus Terrain-Block bauen */
	if(py < 0) {
		py = 64;
		uint8_t fill_type = (dim == WORLD_DIM_NETHER) ? BLOCK_NETHERRACK : BLOCK_DIRT;
		struct block_data platform = {.type = fill_type};
		for(int fy = py - 1; fy >= 5; fy--) {
			struct block_data blk;
			if(server_world_get_block(dw, best_x, fy, best_z, &blk)
			   && server_local_is_solid_ground(blk.type))
				break;
			server_world_set_block(s, best_x, fy, best_z, platform);
		}
		CAVEX_DEBUG_PRINTF("[PORTAL] no ground at x=%d z=%d (r=%d) — platform at y=%d\n",
		       origin_x, origin_z, PORTAL_PLACE_RADIUS, py);
	}

	*px_io = best_x;
	*pz_io = best_z;

	struct block_data obs    = {.type = BLOCK_OBSIDIAN};
	struct block_data portal = {.type = BLOCK_PORTAL};
	struct block_data air    = {.type = BLOCK_AIR};

	/* Innenraum freimachen (2 breit × 3 hoch) */
	for(int dx = 0; dx <= 1; dx++)
		for(int dy = 0; dy < 3; dy++)
			server_world_set_block(s, best_x + dx, py + dy, best_z, air);

	/* Obsidian-Rahmen: unten, oben, links, rechts */
	for(int dx = -1; dx <= 2; dx++) {
		server_world_set_block(s, best_x + dx, py - 1, best_z, obs);
		server_world_set_block(s, best_x + dx, py + 3, best_z, obs);
	}
	for(int dy = 0; dy < 3; dy++) {
		server_world_set_block(s, best_x - 1, py + dy, best_z, obs);
		server_world_set_block(s, best_x + 2, py + dy, best_z, obs);
	}

	/* Portal-Blöcke */
	for(int dx = 0; dx <= 1; dx++)
		for(int dy = 0; dy < 3; dy++)
			server_world_set_block(s, best_x + dx, py + dy, best_z, portal);

	/* Neues Portal in Registry eintragen */
	server_local_register_portal(s, best_x, py, best_z, dim);

	return py; /* unterste Portal-Block-Ebene = Spieler-Füße */
}

/* Suchradius OW→Nether: 128 Nether-Blöcke
 * Suchradius Nether→OW: 1024 OW-Blöcke (= 128 × 8) */
#define PORTAL_SEARCH_RADIUS_NETHER   128
#define PORTAL_SEARCH_RADIUS_OVERWORLD 1024

static void server_local_switch_dimension(struct server_local* s, int player_id) {
	struct server_player* sp = s->players[player_id];
	enum world_dim dest_dim = (sp->dimension == WORLD_DIM_OVERWORLD)
	                          ? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
	double scale = (dest_dim == WORLD_DIM_NETHER) ? (1.0 / 8.0) : 8.0;
	int search_radius = (dest_dim == WORLD_DIM_NETHER)
	                    ? PORTAL_SEARCH_RADIUS_NETHER
	                    : PORTAL_SEARCH_RADIUS_OVERWORLD;

	int dest_x = (int)floor(sp->x * scale);
	int dest_z = (int)floor(sp->z * scale);

	sp->dimension = dest_dim;
	sp->portal_ticks = 0;
							sp->portal_ticks_sent = -1; /* resend 0 to the client */
	sp->vel_y = 0;
	sp->old_vel_y = 0;
	sp->fall_distance = 0.0f;

	/* Registry-Suche: wenn ein Portal gefunden wird, als Pending-Ziel setzen
	 * damit die Verifizierung (Chunk geladen?) beim Auflösen stattfindet.
	 * So wird niemals blind auf ein evtl. kaputtes Portal teleportiert, und
	 * falls das gefundene Portal fehlt, wird ein anderes in der Nähe gesucht
	 * (z.B. N2 wenn N1 kaputt), bevor ein neues gebaut wird. */
#ifdef PORTAL_DEBUG
	CAVEX_DEBUG_PRINTF("[PORTAL] switch_dimension p%d: von=(%.1f,%.1f,%.1f) dim=%s -> "
	       "dest=(%d,%d) dim=%s radius=%d\n",
	       player_id, sp->x, sp->y, sp->z,
	       (dest_dim == WORLD_DIM_NETHER) ? "OW" : "NETHER",
	       dest_x, dest_z, (dest_dim == WORLD_DIM_NETHER) ? "NETHER" : "OW",
	       search_radius);
#endif
	server_local_dump_portal_registry(s, "vor Teleport");

	int found_x, found_y, found_z;
	bool reg_found = server_local_find_registered_portal(s, dest_x, dest_z,
	                                                      dest_dim, search_radius,
	                                                      &found_x, &found_y, &found_z);

#ifdef PORTAL_DEBUG
	if(reg_found)
		CAVEX_DEBUG_PRINTF("[PORTAL] registry hit at x=%d y=%d z=%d "
		       "(wird beim Ankommen verifiziert)\n", found_x, found_y, found_z);
	else
		CAVEX_DEBUG_PRINTF("[PORTAL] no registered portal in radius -> "
		       "building a new one at destination (%d,%d)\n", dest_x, dest_z);
#endif

	/* WICHTIG: Spieler AN die Pending-Zielposition setzen (nicht an den
	 * berechneten Punkt), damit der Chunk-Loader die Chunks um das gesuchte
	 * Portal lädt. Sonst wartet die 5x5-Prüfung um ein Portal das nie geladen
	 * wird (Loader lädt um den Spieler, nicht um portal_pending) → Hänger. */
	int target_x = reg_found ? found_x : dest_x;
	int target_z = reg_found ? found_z : dest_z;
	sp->x = target_x + 0.5;
	sp->y = reg_found ? (found_y + 1.62) : 68.0;
	sp->z = target_z + 0.5;
	sp->portal_pending_active = true;
	sp->portal_pending_ticks = 0;
	sp->portal_pending_x = target_x;
	sp->portal_pending_z = target_z;

	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(player_id)
		.type = CRPC_PORTAL_LOADING,
	});
}

/* ----------------------------------------------------------------------- */

struct entity* server_local_spawn_minecart(vec3 pos, struct server_local* s) {
    uint32_t entity_id = entity_gen_id(s->entities);
    struct entity** e_ptr = dict_entity_safe_get(s->entities, entity_id);
    *e_ptr = malloc(sizeof(struct entity));
    struct entity* e = *e_ptr;
    assert(e);

    entity_minecart(entity_id, e, true, AWORLD(s));
    e->teleport(e, pos);

    glm_vec3_copy(
        (vec3){ rand_gen_flt(&s->rand_src) - 0.5f,
               rand_gen_flt(&s->rand_src) - 0.5f,
               rand_gen_flt(&s->rand_src) - 0.5f },
        e->vel
    );
    glm_vec3_normalize(e->vel);
    glm_vec3_scale(
        e->vel,
        (2.0f * rand_gen_flt(&s->rand_src) + 0.5f) * 0.1f,
        e->vel
    );

    svout_rpc_send(&(struct client_rpc) {
        .type = CRPC_SPAWN_MINECART,
        .payload.spawn_minecart.entity_id = e->id,
        .payload.spawn_minecart.pos       = { pos[0], pos[1], pos[2] },
    });

    return e;
}

struct entity* server_local_spawn_fishing_hook(vec3 pos, float rx, float ry,
                                               uint32_t owner_id,
                                               struct server_local* s) {
    uint32_t entity_id = entity_gen_id(s->entities);
    struct entity** e_ptr = dict_entity_safe_get(s->entities, entity_id);
    *e_ptr = malloc(sizeof(struct entity));
    struct entity* e = *e_ptr;
    assert(e);

    entity_fishing_hook(entity_id, e, true, AWORLD(s));
    e->teleport(e, pos);

    // Throw in the direction the player is looking. rx = pitch (degrees,
    // positive = down), ry = yaw (degrees). Matches server_local_spawn_item.
    float rxr = glm_rad(-rx);
    float ryr = glm_rad(ry + 90.0f);
    float speed = 0.5f;
    e->vel[0] = sinf(rxr) * sinf(ryr) * speed;
    e->vel[1] = cosf(ryr) * speed;
    e->vel[2] = cosf(rxr) * sinf(ryr) * speed;

    e->data.fishing_hook.owner_id = owner_id;

    svout_rpc_send(&(struct client_rpc) {
        .type = CRPC_SPAWN_FISHING_HOOK,
        .payload.spawn_fishing_hook.entity_id = e->id,
        .payload.spawn_fishing_hook.owner_id  = owner_id,
        .payload.spawn_fishing_hook.pos       = {pos[0], pos[1], pos[2]},
        .payload.spawn_fishing_hook.vel_x     = e->vel[0],
        .payload.spawn_fishing_hook.vel_y     = e->vel[1],
        .payload.spawn_fishing_hook.vel_z     = e->vel[2],
    });

    return e;
}

struct entity* server_local_spawn_boat(vec3 pos, float yaw,
                                       struct server_local* s) {
    uint32_t entity_id = entity_gen_id(s->entities);
    struct entity** e_ptr = dict_entity_safe_get(s->entities, entity_id);
    *e_ptr = malloc(sizeof(struct entity));
    struct entity* e = *e_ptr;
    assert(e);

    entity_boat(entity_id, e, true, AWORLD(s));
    e->teleport(e, pos);
    e->data.boat.yaw = yaw;
    e->orient[0] = yaw;

    svout_rpc_send(&(struct client_rpc) {
        .type = CRPC_SPAWN_BOAT,
        .payload.spawn_boat.entity_id = e->id,
        .payload.spawn_boat.pos       = { pos[0], pos[1], pos[2] },
        .payload.spawn_boat.yaw       = yaw,
    });

    return e;
}



struct entity* server_local_spawn_item(vec3 pos, struct item_data* it,
									   bool throw, struct server_local* s) {
	uint32_t entity_id = entity_gen_id(s->entities);
	struct entity** e_ptr = dict_entity_safe_get(s->entities, entity_id);
	*e_ptr = malloc(sizeof(struct entity));
	struct entity* e = *e_ptr;
	assert(e);

	entity_item(entity_id, e, true, AWORLD(s), *it);
	e->teleport(e, pos);
#if PRESSURE_PLATE_DEBUG
	printf("[PLATE_DEBUG] spawn_item entity=%u item=%u pos=%.3f,%.3f,%.3f throw=%d\n",
		   (unsigned)e->id, (unsigned)it->id, e->pos[0], e->pos[1],
		   e->pos[2], throw ? 1 : 0);
#endif

	if(throw) {
#ifdef SPLITSCREEN
		uint8_t pid = s->active_player_id;
		float rx = glm_rad(-s->players[pid]->rx
						   + (rand_gen_flt(&s->rand_src) - 0.5F) * 22.5F);
		float ry = glm_rad(s->players[pid]->ry + 90.0F
						   + (rand_gen_flt(&s->rand_src) - 0.5F) * 22.5F);
#else
		float rx = glm_rad(-s->player.rx
						   + (rand_gen_flt(&s->rand_src) - 0.5F) * 22.5F);
		float ry = glm_rad(s->player.ry + 90.0F
						   + (rand_gen_flt(&s->rand_src) - 0.5F) * 22.5F);
#endif
		e->vel[0] = sinf(rx) * sinf(ry) * 0.25F;
		e->vel[1] = cosf(ry) * 0.25F;
		e->vel[2] = cosf(rx) * sinf(ry) * 0.25F;
	} else {
		glm_vec3_copy((vec3) {rand_gen_flt(&s->rand_src) - 0.5F,
							  rand_gen_flt(&s->rand_src) - 0.5F,
							  rand_gen_flt(&s->rand_src) - 0.5F},
					  e->vel);
		glm_vec3_normalize(e->vel);
		glm_vec3_scale(
			e->vel, (2.0F * rand_gen_flt(&s->rand_src) + 0.5F) * 0.1F, e->vel);
	}

	svout_rpc_send(&(struct client_rpc) {
		.type = CRPC_SPAWN_ITEM,
		.payload.spawn_item.entity_id = e->id,
		.payload.spawn_item.item = e->data.item.item,
		.payload.spawn_item.pos = {e->pos[0], e->pos[1], e->pos[2]},
		.payload.spawn_item.vel = {e->vel[0], e->vel[1], e->vel[2]},
		.payload.spawn_item.dimension = s->players[s->active_player_id]->dimension,
	});

	return e;
}

struct entity* server_local_spawn_item_velocity(vec3 pos, struct item_data* it,
											 vec3 velocity,
											 struct server_local* s) {
	uint32_t entity_id = entity_gen_id(s->entities);
	struct entity** e_ptr = dict_entity_safe_get(s->entities, entity_id);
	*e_ptr = malloc(sizeof(struct entity));
	struct entity* e = *e_ptr;
	assert(e);

	entity_item(entity_id, e, true, AWORLD(s), *it);
	e->teleport(e, pos);
	glm_vec3_copy(velocity, e->vel);

	svout_rpc_send(&(struct client_rpc) {
		.type = CRPC_SPAWN_ITEM,
		.payload.spawn_item.entity_id = e->id,
		.payload.spawn_item.item = e->data.item.item,
		.payload.spawn_item.pos = {e->pos[0], e->pos[1], e->pos[2]},
		.payload.spawn_item.vel = {e->vel[0], e->vel[1], e->vel[2]},
		.payload.spawn_item.dimension = s->players[s->active_player_id]->dimension,
	});

	return e;
}

struct entity* server_local_spawn_monster(vec3 pos, int monster_id,
									   struct server_local* s) {
	uint32_t entity_id = entity_gen_id(s->entities);

	struct entity** e_ptr = dict_entity_safe_get(s->entities, entity_id);
	*e_ptr = malloc(sizeof(struct entity));
	struct entity* e = *e_ptr;
	assert(e);


	entity_monster(entity_id, e, true, AWORLD(s), monster_id);

	pos[0] = floorf(pos[0]) + 0.5f;
	pos[2] = floorf(pos[2]) + 0.5f;
	//pos[1] = pos[1] + 1.0f;
	e->teleport(e, pos);

	glm_vec3_copy((vec3) {rand_gen_flt(&s->rand_src) - 0.5F,
							rand_gen_flt(&s->rand_src) - 0.5F,
							rand_gen_flt(&s->rand_src) - 0.5F},
					e->vel);
	glm_vec3_normalize(e->vel);
	glm_vec3_scale(
		e->vel, (2.0F * rand_gen_flt(&s->rand_src) + 0.5F) * 0.1F, e->vel);

	svout_rpc_send(&(struct client_rpc) {
		.type = CRPC_SPAWN_MONSTER,
		.payload.spawn_monster.entity_id = e->id,
		.payload.spawn_monster.monster_id = monster_id,
		.payload.spawn_monster.pos = {e->pos[0], e->pos[1], e->pos[2]},
		.payload.spawn_monster.dimension = s->players[s->active_player_id]->dimension,
	});

	return e;
}

void server_local_spawn_block_drops(struct server_local* s,
									struct block_info* blk_info) {
	assert(s && blk_info);

	if(!blocks[blk_info->block->type])
		return;

	struct random_gen tmp = s->rand_src;
	size_t count
		= blocks[blk_info->block->type]->getDroppedItem(blk_info, NULL, &tmp, s);

	if(count > 0) {
		struct item_data items[count];
		blocks[blk_info->block->type]->getDroppedItem(blk_info, items,
													  &s->rand_src, s);

		for(size_t k = 0; k < count; k++)
			server_local_spawn_item((vec3) {blk_info->x + 0.5F,
											blk_info->y + 0.5F,
											blk_info->z + 0.5F},
									items + k, false, s);
	}
}

void server_local_send_inv_changes(uint8_t player_id, set_inv_slot_t changes,
								   struct inventory* inv, uint8_t window) {
	assert(changes && inv);

	set_inv_slot_it_t it;
	set_inv_slot_it(it, changes);

	while(!set_inv_slot_end_p(it)) {
		size_t slot = *set_inv_slot_ref(it);

		svout_rpc_send(&(struct client_rpc) {
			CRPC_PLAYER_ID(player_id)
			.type = CRPC_INVENTORY_SLOT,
			.payload.inventory_slot.window = window,
			.payload.inventory_slot.slot = slot,
			.payload.inventory_slot.item = (slot == SPECIAL_SLOT_PICKED_ITEM) ?
				inv->picked_item :
				inv->items[slot],
		});

		set_inv_slot_next(it);
	}
}

void server_local_set_player_food(struct server_local* s, int player_id,
							  uint8_t food, float saturation) {
#ifdef SPLITSCREEN
	if(player_id < 0 || player_id >= s->players_cap)
		player_id = 0;
	struct server_player* player = s->players[player_id];
#else
	(void)player_id;
	struct server_player* player = &s->player;
#endif
	if(food > MAX_PLAYER_FOOD)
		food = MAX_PLAYER_FOOD;
	if(saturation < 0.0F)
		saturation = 0.0F;
	if(saturation > (float)food)
		saturation = (float)food;
	player->food = food;
	player->saturation = saturation;
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(player_id)
		.type = CRPC_PLAYER_SET_FOOD,
		.payload.player_set_food.food = food,
		.payload.player_set_food.saturation = saturation,
	});
}

static bool server_local_item_is_food(uint16_t item_id) {
	switch(item_id) {
		case ITEM_APPLE:
		case ITEM_BREAD:
		case ITEM_PORKCHOP:
		case ITEM_PORKCHOP_COOKED:
		case ITEM_APPLE_GOLDEN:
		case ITEM_FISH:
		case ITEM_FISH_COOKED:
		case ITEM_MUSHROOM_STEW:
		case ITEM_COOKIE:
		case ITEM_MELON:
			return true;
		default:
			return false;
	}
}

bool server_local_eat(struct server_local* s, int player_id, uint16_t item_id) {
	int food = 0;
	float saturation_modifier = 0.0F;
	switch(item_id) {
		case ITEM_APPLE:           food = 4; saturation_modifier = 0.3F; break;
		case ITEM_BREAD:           food = 5; saturation_modifier = 0.6F; break;
		case ITEM_PORKCHOP:        food = 3; saturation_modifier = 0.3F; break;
		case ITEM_PORKCHOP_COOKED: food = 8; saturation_modifier = 0.8F; break;
		case ITEM_APPLE_GOLDEN:    food = 4; saturation_modifier = 1.2F; break;
		case ITEM_FISH:            food = 2; saturation_modifier = 0.1F; break;
		case ITEM_FISH_COOKED:     food = 5; saturation_modifier = 0.6F; break;
		case ITEM_MUSHROOM_STEW:   food = 6; saturation_modifier = 0.6F; break;
		case ITEM_COOKIE:          food = 2; saturation_modifier = 0.1F; break;
		case ITEM_MELON:           food = 2; saturation_modifier = 0.3F; break;
		default: return false;
	}
#ifdef SPLITSCREEN
	if(player_id < 0 || player_id >= s->players_cap)
		player_id = 0;
	struct server_player* player = s->players[player_id];
#else
	(void)player_id;
	struct server_player* player = &s->player;
#endif
	if(!player->creative && player->food >= MAX_PLAYER_FOOD)
		return false;
	uint8_t new_food = player->food + food > MAX_PLAYER_FOOD
		? MAX_PLAYER_FOOD : (uint8_t)(player->food + food);
	float new_saturation = player->saturation
		+ (float)food * saturation_modifier * 2.0F;
	server_local_set_player_food(s, player_id, new_food, new_saturation);
	if(!player->creative) {
		size_t slot = inventory_get_hotbar(&player->inventory)
			+ INVENTORY_SLOT_HOTBAR;
		inventory_consume(&player->inventory, slot);
		if(item_id == ITEM_MUSHROOM_STEW)
			inventory_set_slot(&player->inventory, slot,
				(struct item_data) {.id = ITEM_BOWL, .count = 1, .durability = 0});
		svout_rpc_send(&(struct client_rpc) {
			CRPC_PLAYER_ID(player_id)
			.type = CRPC_INVENTORY_SLOT,
			.payload.inventory_slot.window = WINDOWC_INVENTORY,
			.payload.inventory_slot.slot = slot,
			.payload.inventory_slot.item = player->inventory.items[slot],
		});
	}
	return true;
}

static void server_local_food_tick(struct server_local* s, int player_id,
								   struct server_player* player) {
	if(player->creative)
		return;
	if(player->sprinting && player->food >= 7)
		player->exhaustion += 0.005F; /* 0.1 exhaustion per second at 20 TPS */
	player->food_tick++;
	bool food_changed = false;
	while(player->exhaustion >= 4.0F) {
		player->exhaustion -= 4.0F;
		if(player->saturation > 0.0F) {
			player->saturation -= 1.0F;
			if(player->saturation < 0.0F)
				player->saturation = 0.0F;
		} else if(player->food > 0) {
			player->food--;
		}
		food_changed = true;
	}

	if(player->food >= 18 && player->health < MAX_PLAYER_HEALTH
	   && player->food_tick % 80 == 0) {
		server_local_set_player_health(s, player_id,
			player->health + HEALTH_PER_HEART / 2);
		player->exhaustion += 3.0F;
	} else if(player->food == 0 && player->food_tick % 80 == 0
			   && server_local_damage_enabled(s)) {
		server_local_set_player_health(s, player_id,
			player->health - HEALTH_PER_HEART / 2);
	}
	if(food_changed)
		server_local_set_player_food(s, player_id, player->food,
			player->saturation);
}

void server_local_set_player_health(struct server_local* s, int player_id, short new_health) {
#ifdef SPLITSCREEN
	if(player_id < 0 || player_id >= s->players_cap)
		player_id = 0;
#else
	(void)player_id;
	player_id = 0;
#endif
#ifdef SPLITSCREEN
	struct server_player* player = s->players[player_id];
#else
	struct server_player* player = &s->player;
#endif
	if(player->creative && new_health < player->health)
		return;
	if(new_health < player->health) {
		static const enum pcm_sound hits[] = {pcm_mob_hit1, pcm_mob_hit2, pcm_mob_hit3};
		server_local_sound(player_id, SOUND_EVENT_PCM, hits[rand() % 3],
						   NULL, 1.0F);
	}
	player->health = new_health;
	if (player->health > MAX_PLAYER_HEALTH) player->health = MAX_PLAYER_HEALTH;
	if (player->health <= 0) {
		//player dead, drop all items and move to spawn position
		for (int i = 0; i < INVENTORY_SIZE; i++) {
			struct item_data item;
			inventory_get_slot(&player->inventory, i, &item);

			if (item.id != 0) {
				inventory_clear_slot(&player->inventory, i);
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(player_id)
					.type = CRPC_INVENTORY_SLOT,
					.payload.inventory_slot.window = WINDOWC_INVENTORY,
					.payload.inventory_slot.slot = i,
					.payload.inventory_slot.item = player->inventory.items[i]
				});

				server_local_spawn_item(
					(vec3) {player->x, player->y, player->z}, &item, false, s);
			}
		}

		/* Respawn: volle Gesundheit, Spieler zum Spawnpunkt in der Oberwelt. */
		player->health = MAX_PLAYER_HEALTH;
		player->portal_ticks = 0;
		player->portal_cooldown = true;
		player->vel_y = 0;
		player->old_vel_y = 0;
		player->fall_distance = 0.0f;

		player->x = player->spawn_x + 0.5;
		player->y = player->spawn_y;
		player->z = player->spawn_z + 0.5;

		if(player->dimension == WORLD_DIM_NETHER) {
			/* Aus dem Nether → Ladescreen + auf OW-Chunks warten. */
			player->dimension = WORLD_DIM_OVERWORLD;
			player->portal_pending_active  = true;
			player->portal_pending_ticks   = 0;
			player->portal_pending_respawn = true;
			player->portal_pending_x = player->spawn_x;
			player->portal_pending_z = player->spawn_z;
			svout_rpc_send(&(struct client_rpc) {
				CRPC_PLAYER_ID(player_id)
				.type = CRPC_PORTAL_LOADING,
			});
		} else {
			/* In der Oberwelt gestorben → direkt respawnen, kein Ladescreen. */
			svout_rpc_send(&(struct client_rpc) {
				CRPC_PLAYER_ID(player_id)
				.type = CRPC_PLAYER_POS,
				.payload.player_pos.position = {player->x, player->y, player->z},
				.payload.player_pos.rotation = {0, 0},
				.payload.player_pos.dimension = WORLD_DIM_OVERWORLD,
				.payload.player_pos.teleport  = false,
			});
		}
	}

	//send updated health to client
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(player_id)
		.type = CRPC_PLAYER_SET_HEALTH,
		.payload.player_set_health.health = player->health
	});
}

void server_local_queue_fluid_change(struct server_local* s, w_coord_t x,
									 w_coord_t y, w_coord_t z,
									 struct block_data blk) {
	if(s->fluid_change_count >= MAX_FLUID_CHANGES)
		return; // buffer full: the surplus is handled on the next fluid step
	s->fluid_changes[s->fluid_change_count++] = (struct fluid_change) {
		.x = x, .y = y, .z = z, .blk = blk,
	};
}

void server_local_flush_fluid_changes(struct server_local* s) {
	for(int i = 0; i < s->fluid_change_count; i++) {
		struct fluid_change* fc = &s->fluid_changes[i];
		server_world_set_block(s, fc->x, fc->y, fc->z, fc->blk);
	}
	s->fluid_change_count = 0;
}

void server_local_schedule_fluid(struct server_local* s, w_coord_t x,
								 w_coord_t y, w_coord_t z) {
	// dedup via open addressing: the same cell is woken by many neighbours each
	// round; without this the buffer overflows with duplicates and real cells
	// get dropped (and then never dry up).
	uint32_t h = ((uint32_t)x * 73856093u) ^ ((uint32_t)y * 19349663u)
		^ ((uint32_t)z * 83492791u);
	uint32_t slot = h & (FLUID_HASH_SIZE - 1);
	while(s->fluid_hash[slot]) {
		struct fluid_pos* p = &s->fluid_sched[s->fluid_hash[slot] - 1];
		if(p->x == x && p->y == y && p->z == z)
			return; // already scheduled this round
		slot = (slot + 1) & (FLUID_HASH_SIZE - 1);
	}
	if(s->fluid_sched_count >= MAX_FLUID_UPDATES)
		return; // wavefront buffer full: the rest is handled once it drains
	s->fluid_sched[s->fluid_sched_count] = (struct fluid_pos) {
		.x = x, .y = y, .z = z,
	};
	s->fluid_hash[slot] = s->fluid_sched_count + 1;
	s->fluid_sched_count++;
}

void server_local_tick_fluids(struct server_local* s) {
	int n = s->fluid_sched_count;
	if(n == 0)
		return;

	// Snapshot this round's schedule; cells woken while we process (via
	// server_world_set_block -> schedule_fluid during the flush below) accumulate
	// fresh in fluid_sched and are handled next round -> one ring per round.
	static struct fluid_pos work[MAX_FLUID_UPDATES];
	memcpy(work, s->fluid_sched, (size_t)n * sizeof(struct fluid_pos));
	s->fluid_sched_count = 0;
	// clear the dedup table so next round's wakes start fresh
	memset(s->fluid_hash, 0, sizeof(s->fluid_hash));
	s->fluid_change_count = 0;

	for(int i = 0; i < n; i++) {
		struct block_data bd;
		if(!server_world_get_block(AWORLD(s), work[i].x, work[i].y, work[i].z,
								   &bd))
			continue;
		if(bd.type != BLOCK_WATER_STILL && bd.type != BLOCK_WATER_FLOW)
			continue; // block changed to non-water since it was scheduled
		block_water_flow_update(s, &(struct block_info) {
			.block = &bd,
			.neighbours = NULL,
			.x = work[i].x,
			.y = work[i].y,
			.z = work[i].z,
		});
	}

	server_local_flush_fluid_changes(s);
}


void server_local_sound(int player_id, enum sound_event_kind kind, uint16_t id,
						const float* pos, float volume) {
	struct client_rpc call = {
		CRPC_PLAYER_ID(player_id)
		.type = CRPC_PLAY_SOUND,
		.payload.play_sound.kind = (uint8_t)kind,
		.payload.play_sound.id = id,
		.payload.play_sound.positional = pos != NULL,
		.payload.play_sound.volume = volume,
	};
#ifndef SPLITSCREEN
	(void)player_id;
#endif
	if(pos)
		glm_vec3_copy((float*)pos, call.payload.play_sound.pos);
	svout_rpc_try_send(&call);
}

void server_local_entity_hurt(uint32_t entity_id) {
	svout_rpc_try_send(&(struct client_rpc) {
		.type = CRPC_ENTITY_HURT,
		.payload.entity_hurt.entity_id = entity_id,
	});
}

void server_local_entity_death(uint32_t entity_id) {
	svout_rpc_try_send(&(struct client_rpc) {
		.type = CRPC_ENTITY_DEATH,
		.payload.entity_death.entity_id = entity_id,
	});
}

void server_local_particles(enum particle_event_kind kind, const float* pos,
							float intensity, enum world_dim dimension) {
	struct client_rpc call = {
		.type = CRPC_PARTICLES,
		.payload.particles.kind = (uint8_t)kind,
		.payload.particles.intensity = intensity,
		.payload.particles.dimension = dimension,
	};
	glm_vec3_copy((float*)pos, call.payload.particles.pos);
	svout_rpc_try_send(&call);
}

enum world_dim server_local_entity_dim(const struct server_local* s,
									   const struct entity* e) {
	return e->world == &s->worlds[WDIM_IDX(WORLD_DIM_NETHER)]
		? WORLD_DIM_NETHER : WORLD_DIM_OVERWORLD;
}

bool place_block = false;

/* ----------------------------------------------------- remote players */

/* chunks a remote client gets per tick (per connection) */
#define REMOTE_CHUNKS_PER_TICK 6
/* Flow control: at most this many chunks may be on their way to / waiting
 * in a client. Without it the server pushes chunks faster than the client
 * imports them and every later message (movement, blocks) waits behind the
 * growing chunk queue -- seconds of lag even on localhost. */
#define REMOTE_CHUNK_WINDOW 12

static struct server_remote_client*
server_local_remote_client(struct server_local* s, uint32_t conn_id,
						   bool create) {
	for(int i = 0; i < s->remote_count; i++)
		if(s->remote_clients[i].conn_id == conn_id)
			return s->remote_clients + i;
	if(!create)
		return NULL;
	if(s->remote_count >= s->remote_cap) {
		int cap = s->remote_cap ? s->remote_cap * 2 : 4;
		struct server_remote_client* n
			= realloc(s->remote_clients, sizeof(*n) * (size_t)cap);
		if(!n)
			return NULL;
		s->remote_clients = n;
		s->remote_cap = cap;
	}
	struct server_remote_client* rc = s->remote_clients + s->remote_count++;
	memset(rc, 0, sizeof(*rc));
	rc->conn_id = conn_id;
	chunk_set_init(&rc->sent);
	return rc;
}

static void server_local_remote_clear(struct server_local* s) {
	for(int i = 0; i < s->remote_count; i++)
		chunk_set_free(&s->remote_clients[i].sent);
	s->remote_count = 0;
}

static void server_local_player_join(struct server_local* s, int slot,
									 uint32_t conn_id, const char* name,
									 const char* key) {
	if(slot < SVOUT_LOCAL_SLOTS || !s->world_initialized)
		return;
	server_local_ensure_players(s, slot + 1);
	struct server_remote_client* rc
		= server_local_remote_client(s, conn_id, true);
	if(!rc || rc->nslots >= 4)
		return;
	rc->slots[rc->nslots++] = (uint16_t)slot;

	struct server_player* p = s->players[slot];
	struct server_player* host = s->players[0];
	inventory_clear(&p->inventory);
	p->active_inventory = &p->inventory;
	p->active = true;
	p->remote = true;
	p->dimension = WORLD_DIM_OVERWORLD;
	p->spawn_x = host->spawn_x;
	p->spawn_y = host->spawn_y;
	p->spawn_z = host->spawn_z;
	p->x = host->spawn_x + 0.5 + (double)(rc->nslots - 1);
	p->y = host->spawn_y + 0.5;
	p->z = host->spawn_z + 0.5;
	p->rx = p->ry = 0.0F;
	p->vel_y = p->old_vel_y = 0.0F;
	p->fall_distance = 0.0F;
	p->health = MAX_PLAYER_HEALTH;
	p->food = MAX_PLAYER_FOOD;
	p->saturation = MAX_PLAYER_FOOD;
	p->exhaustion = 0.0F;
	p->oxygen = MAX_OXYGEN;
	p->creative = host->creative;
	p->portal_ticks = 0;
	p->portal_ticks_sent = -1;
	p->portal_pending_active = false;
	p->portal_cooldown = false;
	p->view_distance = 0;
	p->vis_spawned = false;

	/* unique name (it selects the save file) */
	const char* base = name && name[0] ? name : "Player";
	snprintf(p->name, sizeof(p->name), "%s", base);
	for(int n = 2; n < 100; n++) {
		bool taken = false;
		for(int i = 0; i < s->players_cap && !taken; i++)
			taken = i != slot && s->players[i]->active && s->players[i]->remote
				&& !strcmp(s->players[i]->name, p->name);
		if(!taken)
			break;
		snprintf(p->name, sizeof(p->name), "%.13s_%d", base, n);
	}

	/* save file key: the console id (names can change); without one the
	 * name is used like before */
	snprintf(p->save_key, sizeof(p->save_key), "%s",
			 key && key[0] ? key : p->name);

	/* returning player: restore position, vitals and inventory */
	const char* level_dir = string_get_cstr(s->level_name);
	bool loaded = player_save_load(level_dir, p->save_key, p);
	if(loaded && p->dimension == WORLD_DIM_NETHER && !s->worlds[1].initialized) {
		/* the Nether is not running: back to the overworld spawn */
		p->dimension = WORLD_DIM_OVERWORLD;
		p->x = p->spawn_x + 0.5;
		p->y = p->spawn_y + 0.5;
		p->z = p->spawn_z + 0.5;
	}
	/* the client always starts on hotbar slot 0 */
	p->inventory.hotbar_slot = 0;
	p->has_pos = true;
	p->finished_loading = false;

	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_WORLD_RESET,
		.payload.world_reset.dimension = p->dimension,
	});
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_PLAYER_POS,
		.payload.player_pos.position = {p->x, p->y, p->z},
		.payload.player_pos.rotation = {p->rx, p->ry},
	});
	svout_rpc_send(&(struct client_rpc) {
		.type = CRPC_TIME_SET,
		.payload.time_set = s->world_time,
	});
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_PLAYER_SET_HEALTH,
		.payload.player_set_health.health = p->health,
	});
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_PLAYER_SET_FOOD,
		.payload.player_set_food.food = p->food,
		.payload.player_set_food.saturation = p->saturation,
	});
}

static void server_local_player_leave(struct server_local* s, int slot) {
	if(slot < SVOUT_LOCAL_SLOTS || slot >= s->players_cap)
		return;
	struct server_player* p = s->players[slot];
	if(p->active && p->remote && s->world_initialized)
		player_save_store(string_get_cstr(s->level_name), p->save_key, p);
	p->active = false;
	p->remote = false;
	p->has_pos = false;
	p->finished_loading = false;
	if(p->vis_spawned) {
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_ENTITY_DESTROY,
			.payload.entity_destroy.entity_id = PLAYER_ENTITY_ID(slot),
		});
		p->vis_spawned = false;
	}

	for(int i = 0; i < s->remote_count; i++) {
		struct server_remote_client* rc = s->remote_clients + i;
		for(int k = 0; k < rc->nslots; k++) {
			if(rc->slots[k] != slot)
				continue;
			rc->slots[k] = rc->slots[--rc->nslots];
			if(rc->nslots == 0) {
				chunk_set_free(&rc->sent);
				s->remote_clients[i] = s->remote_clients[--s->remote_count];
			}
			return;
		}
	}
}

static int server_local_remote_vd(const struct server_player* p) {
	int vd = g_effective_view_distance;
	if(p->view_distance > 0 && p->view_distance < vd)
		vd = p->view_distance;
	return vd < MIN_VIEW_DISTANCE ? MIN_VIEW_DISTANCE : vd;
}

static bool server_local_send_remote_chunk(struct server_local* s,
										   struct server_remote_client* rc,
										   enum world_dim dim, w_coord_t x,
										   w_coord_t z) {
	struct server_world* w = &s->worlds[WDIM_IDX(dim)];
	struct server_chunk* sc = dict_server_chunks_get(w->chunks,
													 S_CHUNK_ID(x, z));
	if(!sc)
		return false;
	size_t sz = CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT;
	uint8_t* block = malloc(PROTO_CHUNK_MAX_RAW);
	if(!block)
		return false;
	memcpy(block, sc->ids, sz);
	memcpy(block + sz, sc->metadata, sz / 2);
	memcpy(block + sz + sz / 2, sc->lighting_sky, sz / 2);
	memcpy(block + sz * 2, sc->lighting_torch, sz / 2);

	if(!chunk_set_add(&rc->sent, dim, x, z)) {
		free(block);
		return false;
	}
	rc->chunks_in_flight++;
	/* ownership of block passes to the host */
	net_host_enqueue(rc->slots[0], &(struct client_rpc) {
		.type = CRPC_CHUNK,
		.payload.chunk.x = x * CHUNK_SIZE,
		.payload.chunk.y = 0,
		.payload.chunk.z = z * CHUNK_SIZE,
		.payload.chunk.sx = CHUNK_SIZE,
		.payload.chunk.sy = WORLD_HEIGHT,
		.payload.chunk.sz = CHUNK_SIZE,
		.payload.chunk.ids = block,
		.payload.chunk.metadata = block + sz,
		.payload.chunk.lighting_sky = block + sz + sz / 2,
		.payload.chunk.lighting_torch = block + sz * 2,
		.payload.chunk.dimension = dim,
	}, true);
	return true;
}

/* is chunk (x, z) of dim wanted by any player of the connection? */
static bool server_local_remote_wants(struct server_local* s,
									  const struct server_remote_client* rc,
									  enum world_dim dim, w_coord_t x,
									  w_coord_t z, int margin) {
	for(int k = 0; k < rc->nslots; k++) {
		struct server_player* p = s->players[rc->slots[k]];
		if(!p->active || !p->has_pos || p->dimension != dim)
			continue;
		int vd = server_local_remote_vd(p) + margin;
		w_coord_t px = WCOORD_CHUNK_OFFSET(floor(p->x));
		w_coord_t pz = WCOORD_CHUNK_OFFSET(floor(p->z));
		if(CHUNK_DIST2(px, x, pz, z) <= vd * vd)
			return true;
	}
	return false;
}

/* Entities that existed before a remote player joined: send them to that
 * player's connection only (everyone else already knows them). */
static void server_local_entity_snapshot(struct server_local* s, int slot) {
	dict_entity_it_t it;
	for(dict_entity_it(it, s->entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e->delay_destroy == 0)
			continue;
		enum world_dim dim = server_local_entity_dim(s, e);
		struct client_rpc call;
		memset(&call, 0, sizeof(call));
		switch(e->type) {
			case ENTITY_ITEM:
				call.type = CRPC_SPAWN_ITEM;
				call.payload.spawn_item.entity_id = e->id;
				call.payload.spawn_item.item = e->data.item.item;
				glm_vec3_copy(e->pos, call.payload.spawn_item.pos);
				call.payload.spawn_item.dimension = dim;
				break;
			case ENTITY_MONSTER:
				if(e->health <= 0)
					continue;
				call.type = CRPC_SPAWN_MONSTER;
				call.payload.spawn_monster.entity_id = e->id;
				call.payload.spawn_monster.monster_id = e->data.monster.id;
				glm_vec3_copy(e->pos, call.payload.spawn_monster.pos);
				call.payload.spawn_monster.dimension = dim;
				break;
			case ENTITY_MINECART:
				call.type = CRPC_SPAWN_MINECART;
				call.payload.spawn_minecart.entity_id = e->id;
				glm_vec3_copy(e->pos, call.payload.spawn_minecart.pos);
				break;
			case ENTITY_BOAT:
				call.type = CRPC_SPAWN_BOAT;
				call.payload.spawn_boat.entity_id = e->id;
				glm_vec3_copy(e->pos, call.payload.spawn_boat.pos);
				call.payload.spawn_boat.yaw = e->data.boat.yaw;
				break;
			default:
				continue; /* fishing hooks etc. are short-lived */
		}
		net_host_enqueue((uint16_t)slot, &call, true);
	}
}

static void server_local_remote_finish(struct server_local* s, int slot) {
	struct server_player* p = s->players[slot];
	server_local_entity_snapshot(s, slot);
	/* re-announce every player so the newcomer sees them */
	for(int i = 0; i < s->players_cap; i++)
		s->players[i]->vis_spawned = false;
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_PLAYER_POS,
		.payload.player_pos.position = {p->x, p->y, p->z},
		.payload.player_pos.rotation = {p->rx, p->ry},
		.payload.player_pos.dimension = p->dimension,
		.payload.player_pos.teleport = true,
	});
	for(size_t k = 0; k < INVENTORY_SIZE; k++) {
		if(p->inventory.items[k].id > 0) {
			svout_rpc_send(&(struct client_rpc) {
				CRPC_PLAYER_ID(slot)
				.type = CRPC_INVENTORY_SLOT,
				.payload.inventory_slot.window = WINDOWC_INVENTORY,
				.payload.inventory_slot.slot = k,
				.payload.inventory_slot.item = p->inventory.items[k],
			});
		}
	}
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_GAMEMODE,
		.payload.gamemode.creative = p->creative,
	});
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_SPAWN_POINT,
		.payload.spawn_point.x = p->spawn_x,
		.payload.spawn_point.z = p->spawn_z,
	});
	svout_rpc_send(&(struct client_rpc) {
		CRPC_PLAYER_ID(slot)
		.type = CRPC_WORLD_LOADED,
	});
	p->finished_loading = true;
}

/* Per-connection chunk replication for remote clients (server thread). */
static void server_local_replicate(struct server_local* s) {
	int max_in_flight = 0;
	for(int i = 0; i < s->remote_count; i++) {
		struct server_remote_client* rc = s->remote_clients + i;
		if(rc->chunks_in_flight > max_in_flight)
			max_in_flight = rc->chunks_in_flight;

		/* unload what nobody of this connection needs any more */
		for(size_t e = 0; e < rc->sent.cap; e++) {
			if(!chunk_set_used(&rc->sent, e))
				continue;
			struct chunk_set_entry ce = rc->sent.slots[e];
			enum world_dim dim = (enum world_dim)ce.dim;
			bool loaded = server_world_is_chunk_loaded(
				&s->worlds[WDIM_IDX(dim)], ce.x, ce.z);
			if(loaded && server_local_remote_wants(s, rc, dim, ce.x, ce.z, 1))
				continue;
			chunk_set_remove(&rc->sent, dim, ce.x, ce.z);
			net_host_enqueue(rc->slots[0], &(struct client_rpc) {
				.type = CRPC_UNLOAD_CHUNK,
				.payload.unload_chunk.x = ce.x,
				.payload.unload_chunk.z = ce.z,
				.payload.unload_chunk.dimension = dim,
			}, true);
		}

		/* send loaded chunks in range, nearest rings first, but never more
		 * than the client can keep up with */
		int budget = REMOTE_CHUNK_WINDOW - rc->chunks_in_flight;
		if(budget > REMOTE_CHUNKS_PER_TICK)
			budget = REMOTE_CHUNKS_PER_TICK;
		for(int k = 0; k < rc->nslots && budget > 0; k++) {
			int slot = rc->slots[k];
			struct server_player* p = s->players[slot];
			if(!p->active || !p->has_pos)
				continue;
			enum world_dim dim = p->dimension;
			struct server_world* w = &s->worlds[WDIM_IDX(dim)];
			if(!w->initialized)
				continue;
			int vd = server_local_remote_vd(p);
			w_coord_t px = WCOORD_CHUNK_OFFSET(floor(p->x));
			w_coord_t pz = WCOORD_CHUNK_OFFSET(floor(p->z));
			for(int r = 0; r <= vd && budget > 0; r++) {
				for(int dz = -r; dz <= r && budget > 0; dz++) {
					for(int dx = -r; dx <= r && budget > 0; dx++) {
						if(abs(dx) != r && abs(dz) != r)
							continue; /* ring only */
						if(dx * dx + dz * dz > vd * vd)
							continue;
						w_coord_t cx = px + dx, cz = pz + dz;
						if(chunk_set_has(&rc->sent, dim, cx, cz)
						   || !server_world_is_chunk_loaded(w, cx, cz))
							continue;
						if(server_local_send_remote_chunk(s, rc, dim, cx, cz))
							budget--;
					}
				}
			}

			/* the spawn area arrived -> let the player in */
			if(!p->finished_loading) {
				bool ready = true;
				for(int dz = -1; dz <= 1 && ready; dz++)
					for(int dx = -1; dx <= 1 && ready; dx++)
						ready = chunk_set_has(&rc->sent, dim, px + dx, pz + dz);
				if(ready)
					server_local_remote_finish(s, slot);
			}
		}
	}
	server_stats.remote_chunks_in_flight = max_in_flight;
}

static void server_local_player_equip(struct server_player* p,
									  struct item_data out[5]) {
	memset(out, 0, sizeof(struct item_data) * 5);
	inventory_get_hotbar_item(&p->inventory, &out[0]);
	for(int k = 0; k < 4; k++)
		inventory_get_slot(&p->inventory, INVENTORY_SLOT_ARMOR + k, &out[1 + k]);
}

/* ------------------------------------------------- interest management */

#define INTEREST_EVENT_RANGE 64.0F /* blocks: sounds, particles, hit effects */

static struct server_local* interest_server = NULL;
static bool create_headless = false;

void server_local_set_headless(bool headless) {
	create_headless = headless;
}

static bool interest_near(struct server_local* s,
						  const struct server_remote_client* rc,
						  const float* pos) {
	for(int k = 0; k < rc->nslots; k++) {
		struct server_player* p = s->players[rc->slots[k]];
		if(!p->active || !p->has_pos)
			continue;
		float dx = (float)p->x - pos[0], dy = (float)p->y - pos[1],
			  dz = (float)p->z - pos[2];
		if(dx * dx + dy * dy + dz * dz
		   <= INTEREST_EVENT_RANGE * INTEREST_EVENT_RANGE)
			return true;
	}
	return false;
}

static bool interest_has_chunk(const struct server_remote_client* rc,
							   enum world_dim dim, float x, float z) {
	return chunk_set_has(&rc->sent, dim,
						 WCOORD_CHUNK_OFFSET((w_coord_t)floorf(x)),
						 WCOORD_CHUNK_OFFSET((w_coord_t)floorf(z)));
}

/* Broadcasts that only matter near their position go only to the remote
 * connections that can see them (server thread, via svout). */
static bool server_local_fanout(const struct client_rpc* call, bool block) {
	struct server_local* s = interest_server;
	if(!s || s->remote_count == 0)
		return false;

	enum { BY_CHUNK, BY_RANGE, NOT_OWNER } mode;
	enum world_dim dim = WORLD_DIM_OVERWORLD;
	float pos[3] = {0, 0, 0};
	struct entity* e = NULL;
	uint32_t owner_slot = 0;

	switch(call->type) {
		/* a player's own state never goes back to its own connection */
		case CRPC_SPAWN_PLAYER:
		case CRPC_PLAYER_MOVE:
		case CRPC_PLAYER_EQUIP: {
			uint32_t id = call->type == CRPC_SPAWN_PLAYER
				? call->payload.spawn_player.entity_id
				: call->type == CRPC_PLAYER_MOVE
				? call->payload.player_move.entity_id
				: call->payload.player_equip.entity_id;
			owner_slot = id & 0x00FFFFFFu;
			if(owner_slot < SVOUT_LOCAL_SLOTS)
				return false; /* host player: everyone remote gets it */
			mode = NOT_OWNER;
		} break;
		case CRPC_SET_BLOCK:
			mode = BY_CHUNK;
			dim = call->payload.set_block.dimension;
			pos[0] = (float)call->payload.set_block.x;
			pos[2] = (float)call->payload.set_block.z;
			break;
		case CRPC_ENTITY_MOVE: {
			struct entity** ep = dict_entity_get(
				s->entities, call->payload.entity_move.entity_id);
			if(!ep || !*ep)
				return false;
			e = *ep;
			mode = BY_CHUNK;
			dim = server_local_entity_dim(s, e);
			glm_vec3_copy((float*)call->payload.entity_move.pos, pos);
		} break;
		case CRPC_PLAY_SOUND:
			if(!call->payload.play_sound.positional)
				return false;
			mode = BY_RANGE;
			glm_vec3_copy((float*)call->payload.play_sound.pos, pos);
			break;
		case CRPC_PARTICLES:
			mode = BY_RANGE;
			glm_vec3_copy((float*)call->payload.particles.pos, pos);
			break;
		case CRPC_ENTITY_HURT:
		case CRPC_ENTITY_DEATH: {
			uint32_t id = call->type == CRPC_ENTITY_HURT
				? call->payload.entity_hurt.entity_id
				: call->payload.entity_death.entity_id;
			struct entity** ep = dict_entity_get(s->entities, id);
			if(!ep || !*ep)
				return false;
			mode = BY_RANGE;
			glm_vec3_copy((*ep)->pos, pos);
		} break;
		default:
			return false; /* spawns, players, time, ...: everyone */
	}

	for(int i = 0; i < s->remote_count; i++) {
		struct server_remote_client* rc = s->remote_clients + i;
		if(rc->nslots == 0)
			continue;
		bool wants;
		if(mode == NOT_OWNER) {
			wants = true;
			for(int k = 0; k < rc->nslots; k++)
				if(rc->slots[k] == owner_slot)
					wants = false;
		} else {
			wants = mode == BY_CHUNK
				? interest_has_chunk(rc, dim, pos[0], pos[2])
				: interest_near(s, rc, pos);
		}
		if(wants)
			net_host_enqueue(rc->slots[0], call, block);
	}
	return true;
}

/* Forward a player's new position to the other consoles right away (as
 * soon as it arrives, ~20 Hz) instead of batching it in the server tick. */
static void server_local_relay_player_move(struct server_local* s, int slot) {
	struct server_player* p = s->players[slot];
	if(s->remote_count == 0 || !p->vis_spawned || p->vis_dim != p->dimension)
		return;
	svout_rpc_send(&(struct client_rpc) {
		.type = CRPC_PLAYER_MOVE,
		.payload.player_move.entity_id = PLAYER_ENTITY_ID(slot),
		.payload.player_move.pos = {(float)p->x, (float)p->y, (float)p->z},
		.payload.player_move.yaw = p->rx,
		.payload.player_move.pitch = p->ry,
	});
}

/* Make all players visible to each other while remote clients are
 * connected (local split-screen players see each other directly). */
static void server_local_sync_players(struct server_local* s) {
	static bool had_remote = false;
	if(s->remote_count == 0) {
		if(had_remote)
			for(int i = 0; i < s->players_cap; i++)
				s->players[i]->vis_spawned = false;
		had_remote = false;
		return;
	}
	had_remote = true;

	for(int i = 0; i < s->players_cap; i++) {
		struct server_player* p = s->players[i];
		uint32_t id = PLAYER_ENTITY_ID(i);
		bool visible = p->active && p->has_pos && p->finished_loading;
		if(!visible) {
			if(p->vis_spawned) {
				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_ENTITY_DESTROY,
					.payload.entity_destroy.entity_id = id,
				});
				p->vis_spawned = false;
			}
			continue;
		}

		float pos[3] = {(float)p->x, (float)p->y, (float)p->z};
		bool spawn = !p->vis_spawned || p->vis_dim != p->dimension;
		if(spawn) {
			if(!p->name[0])
				snprintf(p->name, sizeof(p->name), "Player%d", i + 1);
			struct client_rpc call = {
				.type = CRPC_SPAWN_PLAYER,
				.payload.spawn_player.entity_id = id,
				.payload.spawn_player.slot = (uint16_t)i,
				.payload.spawn_player.pos = {pos[0], pos[1], pos[2]},
				.payload.spawn_player.yaw = p->rx,
				.payload.spawn_player.pitch = p->ry,
				.payload.spawn_player.dimension = p->dimension,
			};
			memcpy(call.payload.spawn_player.name, p->name,
				   sizeof(call.payload.spawn_player.name));
			svout_rpc_send(&call);
			p->vis_spawned = true;
			p->vis_dim = p->dimension;
			memset(p->vis_equip, 0xFF, sizeof(p->vis_equip)); /* resend */
		}
		/* movement is relayed directly (server_local_relay_player_move) */

		struct item_data eq[5];
		server_local_player_equip(p, eq);
		if(memcmp(eq, p->vis_equip, sizeof(eq)) != 0) {
			struct client_rpc call = {
				.type = CRPC_PLAYER_EQUIP,
				.payload.player_equip.entity_id = id,
				.payload.player_equip.held = eq[0],
			};
			memcpy(call.payload.player_equip.armor, eq + 1,
				   sizeof(call.payload.player_equip.armor));
			svout_rpc_send(&call);
			memcpy(p->vis_equip, eq, sizeof(eq));
		}
	}
}

static void server_local_process(struct server_rpc* call, void* user) {
	assert(call && user);

	struct server_local* s = user;
#ifdef SPLITSCREEN
	if(call->type == SRPC_PLAYER_JOIN) {
		server_local_player_join(s, call->player_id,
								 call->payload.player_join.conn_id,
								 call->payload.player_join.name,
								 call->payload.player_join.key);
		return;
	}
	if(call->type == SRPC_PLAYER_LEAVE) {
		server_local_player_leave(s, call->player_id);
		return;
	}
	uint8_t pid = call->player_id;
	if(pid >= s->players_cap)
		return;
	/* late RPCs of a remote player that already left */
	if(pid >= SVOUT_LOCAL_SLOTS && !s->players[pid]->active)
		return;
	struct server_player* player = s->players[pid];
	s->active_player_id = pid;
#else
	struct server_player* player = &s->player;
#endif

	switch(call->type) {
		case SRPC_TOGGLE_PAUSE:
			s->paused = !s->paused;
			svout_rpc_send(&(struct client_rpc) {
				.type = CRPC_TIME_SET,
				.payload.time_set = s->world_time,
			});
			break;
		case SRPC_PLAYER_POS:
			/* Während eines laufenden Portal-Teleports (Ladescreen) sendet der
			 * Client noch seine ALTE Position/Dimension. Diese Updates würden
			 * die server-seitige Ziel-Position überschreiben → Teleport
			 * scheitert. Daher ignorieren bis der Teleport abgeschlossen ist. */
			if(player->portal_pending_active)
				break;
			player->sprinting = !player->creative
				&& call->payload.player_pos.sprinting
				&& player->food >= 7;
			// Accept position updates as soon as the player slot exists.
			player->x = call->payload.player_pos.x;
			player->y = call->payload.player_pos.y;
			player->z = call->payload.player_pos.z;
			player->rx = call->payload.player_pos.rx;
			player->ry = call->payload.player_pos.ry;
			player->old_vel_y = player->vel_y;
			player->vel_y = call->payload.player_pos.vel_y;
			player->flying = call->payload.player_pos.flying;
			player->has_pos = true;
			if(player->y <= WORLD_FALL_BOUNDARY_Y) {
				player->y = WORLD_FALL_BOUNDARY_Y;
				player->vel_y = 0.0F;
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(pid)
					.type = CRPC_PLAYER_POS,
					.payload.player_pos.position = {player->x, player->y, player->z},
					.payload.player_pos.rotation = {player->rx, player->ry},
					.payload.player_pos.dimension = player->dimension,
					.payload.player_pos.teleport = false,
				});
			}
			server_local_relay_player_move(s, pid);
			break;
		case SRPC_HOTBAR_SLOT:
			if(player->has_pos
			   && call->payload.hotbar_slot.slot < INVENTORY_SIZE_HOTBAR)
				inventory_set_hotbar(&player->inventory,
									 call->payload.hotbar_slot.slot);
			break;
		case SRPC_WINDOW_CLICK: {
			set_inv_slot_t changes;
			set_inv_slot_init(changes);

			bool accept = inventory_action(
				player->active_inventory, call->payload.window_click.slot,
				call->payload.window_click.right_click, changes);

			svout_rpc_send(&(struct client_rpc) {
				CRPC_PLAYER_ID(pid)
				.type = CRPC_WINDOW_TRANSACTION,
				.payload.window_transaction.accepted = accept,
				.payload.window_transaction.action_id
				= call->payload.window_click.action_id,
				.payload.window_transaction.window
				= call->payload.window_click.window,
			});

			server_local_send_inv_changes(pid, changes,
										  player->active_inventory,
										  call->payload.window_click.window);
			set_inv_slot_clear(changes);
			break;
		}
		case SRPC_WINDOW_CLOSE: {
			if(player->active_inventory->logic
			   && player->active_inventory->logic->on_close)
				player->active_inventory->logic->on_close(
					player->active_inventory);

			player->active_inventory = &player->inventory;
			break;
		}
		case SRPC_SET_GAMEMODE:
			if(player->has_pos) {
				if(call->payload.set_gamemode.toggle)
					player->creative = !player->creative;
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(pid)
					.type = CRPC_GAMEMODE,
					.payload.gamemode.creative = player->creative,
				});
			}
			break;
		case SRPC_CREATIVE_PICK_BLOCK: {
			uint16_t id = call->payload.creative_pick_block.block_id;
			if(player->has_pos && player->creative && id > 0 && id < 256
			   && blocks[id] && blocks[id]->block_item.renderItem) {
				size_t slot = inventory_get_hotbar(&player->inventory)
					+ INVENTORY_SLOT_HOTBAR;
				struct item_data stack = {
					.id = id,
					.durability = 0,
					.count = blocks[id]->block_item.max_stack,
				};
				inventory_set_slot(&player->inventory, slot, stack);
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(pid)
					.type = CRPC_INVENTORY_SLOT,
					.payload.inventory_slot.window = WINDOWC_INVENTORY,
					.payload.inventory_slot.slot = slot,
					.payload.inventory_slot.item = stack,
				});
			}
			break;
		}
		case SRPC_CREATIVE_SET_PICKED: {
			if(player->has_pos && player->creative) {
				uint16_t id = call->payload.creative_set_picked.item_id;
				struct item_data picked = {.id = 0, .durability = 0, .count = 0};
				if(id > 0 && id < ITEMS_MAX && items[id] && items[id]->renderItem) {
					picked.id = id;
					picked.count = items[id]->max_stack;
				}
				inventory_set_picked_item(&player->inventory, picked);
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(pid)
					.type = CRPC_INVENTORY_SLOT,
					.payload.inventory_slot.window = WINDOWC_INVENTORY,
					.payload.inventory_slot.slot = SPECIAL_SLOT_PICKED_ITEM,
					.payload.inventory_slot.item = picked,
				});
			}
			break;
		}
		case SRPC_CREATIVE_SET_PICKED_STACK: {
			if(player->has_pos && player->creative) {
				struct item_data picked =
					call->payload.creative_set_picked_stack.item;
				if(picked.id == 0 || picked.count == 0
				   || picked.id >= ITEMS_MAX || !items[picked.id]
				   || !items[picked.id]->renderItem)
					picked = (struct item_data) {0};
				inventory_set_picked_item(&player->inventory, picked);
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(pid)
					.type = CRPC_INVENTORY_SLOT,
					.payload.inventory_slot.window = WINDOWC_INVENTORY,
					.payload.inventory_slot.slot = SPECIAL_SLOT_PICKED_ITEM,
					.payload.inventory_slot.item = picked,
				});
			}
			break;
		}
		case SRPC_CREATIVE_SAVED_REQUEST: {
			if(player->has_pos && player->creative) {
				for(uint8_t k = 0; k < CREATIVE_INVENTORY_SIZE; k++)
					svout_rpc_send(&(struct client_rpc) {
						CRPC_PLAYER_ID(pid)
						.type = CRPC_CREATIVE_SAVED_SLOT,
						.payload.creative_saved_slot.slot = k,
						.payload.creative_saved_slot.item =
							s->creative_saved_items[k],
					});
			}
			break;
		}
		case SRPC_CREATIVE_SAVED_SLOT: {
			if(player->has_pos && player->creative
			   && call->payload.creative_saved_slot.slot
					< CREATIVE_INVENTORY_SIZE) {
				s->creative_saved_items[
					call->payload.creative_saved_slot.slot]
					= call->payload.creative_saved_slot.item;
				level_archive_write_creative_inventory(
					&s->level, s->creative_saved_items,
					CREATIVE_INVENTORY_SIZE);
			}
			break;
		}
		case SRPC_CREATIVE_HOTBAR_PRESET: {
			uint8_t row = call->payload.creative_hotbar_preset.row;
			if(player->has_pos && player->creative && row < 5) {
				size_t base = (size_t)row * INVENTORY_SIZE_HOTBAR;
				if(call->payload.creative_hotbar_preset.save) {
					for(size_t k = 0; k < INVENTORY_SIZE_HOTBAR; k++) {
						s->creative_saved_items[base + k]
							= player->inventory.items[INVENTORY_SLOT_HOTBAR + k];
						svout_rpc_send(&(struct client_rpc) {
							CRPC_PLAYER_ID(pid)
							.type = CRPC_CREATIVE_SAVED_SLOT,
							.payload.creative_saved_slot.slot = base + k,
							.payload.creative_saved_slot.item = s->creative_saved_items[base + k],
						});
					}
					level_archive_write_creative_inventory(
						&s->level, s->creative_saved_items,
						CREATIVE_INVENTORY_SIZE);
				} else {
					for(size_t k = 0; k < INVENTORY_SIZE_HOTBAR; k++) {
						struct item_data item = s->creative_saved_items[base + k];
						player->inventory.items[INVENTORY_SLOT_HOTBAR + k] = item;
						svout_rpc_send(&(struct client_rpc) {
							CRPC_PLAYER_ID(pid)
							.type = CRPC_INVENTORY_SLOT,
							.payload.inventory_slot.window = WINDOWC_INVENTORY,
							.payload.inventory_slot.slot = INVENTORY_SLOT_HOTBAR + k,
							.payload.inventory_slot.item = item,
						});
					}
				}
			}
			break;
		}
		case SRPC_BLOCK_DIG:
			BLOCK_LAT_PRINTF("[BLOCK_LAT] SERVER_RECV dig p=%d pos=%d,%d,%d finished=%d\n",
				   (int)pid, (int)call->payload.block_dig.x,
				   (int)call->payload.block_dig.y,
				   (int)call->payload.block_dig.z,
				   (int)call->payload.block_dig.finished);
			if(player->has_pos && call->payload.block_dig.y >= 0
			   && call->payload.block_dig.y < WORLD_HEIGHT
			   && call->payload.block_dig.finished) {
				struct block_data blk;
				if(server_world_get_block(AWORLD(s), call->payload.block_dig.x,
										  call->payload.block_dig.y,
										  call->payload.block_dig.z, &blk)) {
					/* Portal-Block direkt abgebaut → gesamtes Portal entfernen
					 * und aus Registry löschen, BEVOR server_world_set_block
					 * den Block überschreibt. */
					if(blk.type == BLOCK_PORTAL) {
						server_local_collapse_portal(
						    s, call->payload.block_dig.x,
						    call->payload.block_dig.y,
						    call->payload.block_dig.z);
					}

					BLOCK_LAT_PRINTF("[BLOCK_LAT] SERVER_SET dig_air p=%d pos=%d,%d,%d "
						   "old=%u:%u\n",
						   (int)pid, (int)call->payload.block_dig.x,
						   (int)call->payload.block_dig.y,
						   (int)call->payload.block_dig.z, blk.type,
						   blk.metadata);
					server_world_set_block(s, call->payload.block_dig.x,
									   call->payload.block_dig.y,
									   call->payload.block_dig.z,
									   (struct block_data) {
										   .type = BLOCK_AIR,
										   .metadata = 0,
									   });
					notifyNeighbours(s, call->payload.block_dig.x,
								 call->payload.block_dig.y,
								 call->payload.block_dig.z);

					server_local_sound(pid, SOUND_EVENT_BLOCK_DIG, blk.type,
					                   (vec3) {call->payload.block_dig.x,
					                           call->payload.block_dig.y,
					                           call->payload.block_dig.z},
					                   1.0f);

					/* collapse any nether portal attached to broken obsidian */
					if(blk.type == BLOCK_OBSIDIAN) {
						static const int ndirs[6][3] = {
						    {1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}
						};
						for(int _d = 0; _d < 6; _d++)
							server_local_collapse_portal(
							    s,
							    call->payload.block_dig.x + ndirs[_d][0],
							    call->payload.block_dig.y + ndirs[_d][1],
							    call->payload.block_dig.z + ndirs[_d][2]);
					}

					struct item_data it_data;
					bool has_tool = inventory_get_hotbar_item(
						&player->inventory, &it_data);
					struct item* it = has_tool ? item_get(&it_data) : NULL;

					if(blocks[blk.type]) {
						struct block_info broken_block = {
							.block = &blk,
							.neighbours = NULL,
							.x = call->payload.block_dig.x,
							.y = call->payload.block_dig.y,
							.z = call->payload.block_dig.z,
						};

						if(player->creative) {
							struct random_gen tmp = s->rand_src;
							blocks[blk.type]->getDroppedItem(
								&broken_block, NULL, &tmp, s);
						} else if((it
								&& it->tool.type == blocks[blk.type]->digging.tool
								&& it->tool.tier >= blocks[blk.type]->digging.min)
							   || blocks[blk.type]->digging.min == TOOL_TIER_ANY
							   || blocks[blk.type]->digging.tool == TOOL_TYPE_ANY) {
							server_local_spawn_block_drops(s, &broken_block);
						}
					}
				}
			}
			break;
		case SRPC_PLAYER_ANIMATION:
			if(player->has_pos) {
				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_PLAYER_ANIMATION,
					.payload.player_animation.player_id = pid,
					.payload.player_animation.digging
						= call->payload.player_animation.digging,
				});
			}
			break;
	case SRPC_BLOCK_PLACE:
			//CAVEX_DEBUG_PRINTF("srpc_block_place");
			{
				struct item_data held;
				if(inventory_get_hotbar_item(&player->inventory, &held)
				   && server_local_item_is_food(held.id)) {
					server_local_eat(s, pid, held.id);
					break;
				}
			}
			BLOCK_LAT_PRINTF("[PLACE_SERVER_RECV] p=%d id=%u hit=(%d,%d,%d) "
						"side=%d click_player=(%.3f,%.3f,%.3f) "
						"server_player=(%.3f,%.3f,%.3f) dim=%d\n",
				   (int)pid, call->payload.block_place.placement_id,
				   (int)call->payload.block_place.x,
				   (int)call->payload.block_place.y,
				   (int)call->payload.block_place.z,
				   (int)call->payload.block_place.side,
				   call->payload.block_place.player_x,
				   call->payload.block_place.player_y,
				   call->payload.block_place.player_z,
				   player->x, player->y, player->z, player->dimension);
			if(player->has_pos && call->payload.block_place.y >= 0
			   && call->payload.block_place.y < WORLD_HEIGHT) {
				int x, y, z;
				blocks_side_offset(call->payload.block_place.side, &x, &y, &z);

				struct block_data blk_where, blk_on;
				if(server_world_get_block(
					   AWORLD(s), call->payload.block_place.x + x,
					   call->payload.block_place.y + y,
					   call->payload.block_place.z + z, &blk_where)
				   && server_world_get_block(
					   AWORLD(s), call->payload.block_place.x,
					   call->payload.block_place.y, call->payload.block_place.z,
					   &blk_on)) {
					//CAVEX_DEBUG_PRINTF("true 1");
					struct block_info where = (struct block_info) {
						.block = &blk_where,
						.neighbours = NULL,
						.x = call->payload.block_place.x + x,
						.y = call->payload.block_place.y + y,
						.z = call->payload.block_place.z + z,
					};

					struct block_info on = (struct block_info) {
						.block = &blk_on,
						.neighbours = NULL,
						.x = call->payload.block_place.x,
						.y = call->payload.block_place.y,
						.z = call->payload.block_place.z,
					};

					struct item_data it_data;
					inventory_get_hotbar_item(&player->inventory, &it_data);
					struct item* it = item_get(&it_data);
					bool placed = false;
					bool target_replaceable = !blocks[blk_where.type]
						|| blocks[blk_where.type]->place_ignore;
					BLOCK_LAT_PRINTF(
						"[PLACE_SERVER_TARGET] p=%d id=%u on=(%d,%d,%d) type=%u:%u "
						"where=(%d,%d,%d) type=%u:%u replaceable=%d item=%u\n",
						(int)pid, call->payload.block_place.placement_id,
						on.x, on.y, on.z, blk_on.type, blk_on.metadata,
						where.x, where.y, where.z, blk_where.type,
						blk_where.metadata, target_replaceable,
						it_data.id);

					s->placement_player_pos_valid = true;
					s->placement_player_x = call->payload.block_place.player_x;
					s->placement_player_y = call->payload.block_place.player_y;
					s->placement_player_z = call->payload.block_place.player_z;
					s->placement_hit_valid = true;
					s->placement_hit_x = call->payload.block_place.hit_x;
					s->placement_hit_y = call->payload.block_place.hit_y;
					s->placement_hit_z = call->payload.block_place.hit_z;
					if(blocks[blk_on.type]
					   && blocks[blk_on.type]->onRightClick) {
						//CAVEX_DEBUG_PRINTF("true 2");
						blocks[blk_on.type]->onRightClick(
							s, &it_data, &where, &on,
							call->payload.block_place.side);
						bool do_place = place_block;
						place_block = false;
						if (do_place && target_replaceable && it
							&& it->onItemPlace) {
							s->placement_sync_pending
								= call->payload.block_place.placement_id != 0;
							s->placement_sync_id
								= call->payload.block_place.placement_id;
							s->placement_sync_player_id = pid;
							placed = it->onItemPlace(
								s, &it_data, &where, &on,
								call->payload.block_place.side);
						}
					} else if(target_replaceable
							  && it && it->onItemPlace
							  ) {
						s->placement_sync_pending
							= call->payload.block_place.placement_id != 0;
						s->placement_sync_id = call->payload.block_place.placement_id;
						s->placement_sync_player_id = pid;
						placed = it->onItemPlace(
							s, &it_data, &where, &on,
							call->payload.block_place.side);
						//CAVEX_DEBUG_PRINTF("false2");
					}
					s->placement_player_pos_valid = false;
					s->placement_hit_valid = false;
					s->placement_sync_pending = false;
					BLOCK_LAT_PRINTF("[PLACE_SERVER_RESULT] p=%d id=%u placed=%d "
						"where=(%d,%d,%d)\n", (int)pid,
						call->payload.block_place.placement_id, placed,
						where.x, where.y, where.z);

					if(placed) {
						struct block_data placed_blk;
						bool have_placed_block
							= server_world_get_block(AWORLD(s), where.x, where.y,
							                         where.z, &placed_blk);
						if(have_placed_block) {
							BLOCK_LAT_PRINTF("[BLOCK_LAT] SERVER_SET place p=%d pos=%d,%d,%d "
								   "new=%u:%u\n",
								   (int)pid, (int)where.x, (int)where.y,
								   (int)where.z, placed_blk.type,
								   placed_blk.metadata);
							if(placed_blk.type != BLOCK_AIR)
							server_local_sound(pid, SOUND_EVENT_BLOCK_PLACE,
							                   placed_blk.type,
							                   (vec3) {where.x, where.y, where.z},
							                   1.0f);
						}

						size_t slot
							= inventory_get_hotbar(&player->inventory);
						struct server_placement_record *record
							= &s->players[pid]->last_placement;
						record->valid = have_placed_block
							&& call->payload.block_place.placement_id != 0;
						record->id = call->payload.block_place.placement_id;
						record->x = where.x;
						record->y = where.y;
						record->z = where.z;
						record->old_block = blk_where;
						record->new_block = placed_blk;
						record->slot = slot;
						record->item_before = it_data;
						if(!player->creative)
							inventory_consume(&player->inventory,
											  slot + INVENTORY_SLOT_HOTBAR);

						svout_rpc_send(&(struct client_rpc) {
							CRPC_PLAYER_ID(pid)
							.type = CRPC_INVENTORY_SLOT,
							.payload.inventory_slot.window = WINDOWC_INVENTORY,
							.payload.inventory_slot.slot
							= slot + INVENTORY_SLOT_HOTBAR,
							.payload.inventory_slot.item
							= player->inventory
								  .items[slot + INVENTORY_SLOT_HOTBAR],
						});
					} else {
						/* Reconcile a client that may have predicted this placement. */
						svout_rpc_send(&(struct client_rpc) {
							CRPC_PLAYER_ID(pid)
							.type = CRPC_SET_BLOCK,
							.payload.set_block.x = where.x,
							.payload.set_block.y = where.y,
							.payload.set_block.z = where.z,
							.payload.set_block.block = blk_where,
							.payload.set_block.dimension = player->dimension,
						});

						size_t slot = inventory_get_hotbar(&player->inventory);
						svout_rpc_send(&(struct client_rpc) {
							CRPC_PLAYER_ID(pid)
							.type = CRPC_INVENTORY_SLOT,
							.payload.inventory_slot.window = WINDOWC_INVENTORY,
							.payload.inventory_slot.slot =
								slot + INVENTORY_SLOT_HOTBAR,
							.payload.inventory_slot.item = player->inventory
								.items[slot + INVENTORY_SLOT_HOTBAR],
						});
					}
				}
			}
			break;
		case SRPC_BLOCK_PLACE_REJECT: {
			struct server_placement_record *record = &s->players[pid]->last_placement;
			struct block_data current;
			if(record->valid && record->id == call->payload.block_place_reject.placement_id
			   && record->x == call->payload.block_place_reject.x
			   && record->y == call->payload.block_place_reject.y
			   && record->z == call->payload.block_place_reject.z
			   && server_world_get_block(AWORLD(s), record->x, record->y,
										 record->z, &current)
			   && current.type == record->new_block.type
			   && current.metadata == record->new_block.metadata) {
				BLOCK_PLACE_SERVER_PRINTF(
				       "[PLACE_SERVER_ROLLBACK] id=%u pos=(%d,%d,%d) "
				       "item=%u count=%u\n",
				       record->id, record->x, record->y, record->z,
				       record->item_before.id, record->item_before.count);
				server_world_set_block(s, record->x, record->y, record->z,
									   record->old_block);
				if(!player->creative)
					player->inventory.items[record->slot + INVENTORY_SLOT_HOTBAR]
						= record->item_before;
				svout_rpc_send(&(struct client_rpc) {
					CRPC_PLAYER_ID(pid)
					.type = CRPC_INVENTORY_SLOT,
					.payload.inventory_slot.window = WINDOWC_INVENTORY,
					.payload.inventory_slot.slot =
						record->slot + INVENTORY_SLOT_HOTBAR,
					.payload.inventory_slot.item = record->item_before,
				});
				record->valid = false;
			} else {
				BLOCK_PLACE_SERVER_PRINTF(
				       "[PLACE_SERVER_ROLLBACK_IGNORED] id=%u pos=(%d,%d,%d)\n",
				       call->payload.block_place_reject.placement_id,
				       call->payload.block_place_reject.x,
				       call->payload.block_place_reject.y,
				       call->payload.block_place_reject.z);
			}
			break;
		}
			case SRPC_UNLOAD_WORLD:
			// Splitscreen can send duplicate unload/save requests (e.g. from
			// multiple local players). If the world is already unloaded, ignore.
			if(string_get_cstr(s->level_name)[0] == '\0')
				break;
			if(!s->world_initialized)
				break;

			// save chunks here, then destroy all
			svout_rpc_send(&(struct client_rpc) {
				.type = CRPC_WORLD_RESET,
				.payload.world_reset.dimension = player->dimension,
				.payload.world_reset.local_entity = 0,
			});

			/* level.dat keeps player 1 like before (older versions and
			 * tools read it); the players themselves are saved by id. A
			 * release's player 1 still waiting to be assigned is kept. */
			if(legacy_players_level_dat_free(string_get_cstr(s->level_name))) {
				struct server_player* p0 = s->players[0];
				level_archive_write_player(
					&s->level, (vec3) {p0->x, p0->y, p0->z},
					(vec2) {p0->rx, p0->ry}, NULL, p0->dimension);
				level_archive_write_inventory(&s->level, &p0->inventory);
			}
			server_local_save_local_players(s);
			level_archive_write_creative_inventory(
				&s->level, s->creative_saved_items,
				CREATIVE_INVENTORY_SIZE);
			level_archive_write(&s->level, LEVEL_TIME, &s->world_time);
			{
				int64_t last_played = server_local_last_played();
				level_archive_write(&s->level, LEVEL_LAST_PLAYED, &last_played);
			}
			{
				int32_t gm = player->creative ? 1 : 0;
				level_archive_write(&s->level, LEVEL_PLAYER_GAMEMODE, &gm);
			}

			level_archive_write(&s->level, LEVEL_PLAYER_HEALTH, &player->health);

			chest_archive_write(s->chest_pos, s->chest_items[0], s->level_name);
			dispenser_archive_write(s->dispenser_pos, s->dispenser_items[0], s->level_name);
			furnace_archive_write(s->furnaces, s->level_name);
			sign_archive_write(s->sign_pos, s->sign_texts[0], s->level_name);
			server_local_save_portal_registry(s);
			server_world_generation_profile_save();

			dict_entity_it_t it;
			dict_entity_it(it, s->entities);

			while(!dict_entity_end_p(it)) {
				free(dict_entity_ref(it)->value);
				dict_entity_next(it);
			}
			dict_entity_reset(s->entities);
			server_world_destroy(&s->worlds[0]);
			server_world_destroy(&s->worlds[1]);
			s->world_initialized = false;
			level_archive_destroy(&s->level);
			server_local_finish_placed_chests(s);

			// In splitscreen, a single "save/unload world" must stop *all*
			// server players, otherwise the server tick continues and touches
			// a destroyed `s->world` (chunks dict no longer initialized).
#ifdef SPLITSCREEN
			for(int i = 0; i < s->players_cap; i++) {
				s->players[i]->has_pos = false;
				s->players[i]->finished_loading = false;
				if(i >= SVOUT_LOCAL_SLOTS)
					s->players[i]->active = false;
			}
			server_local_remote_clear(s);
#else
			player->has_pos = false;
			player->finished_loading = false;
#endif
				string_reset(s->level_name);
				// Ensure we don't stay paused across worlds.
				s->paused = false;
				break;

		case SRPC_ENTITY_ATTACK: {
		  uint32_t id = call->payload.entity_attack.entity_id;
		  struct entity **ptr = dict_entity_get(s->entities, id);
		  if (ptr && *ptr) {
		    struct entity *e = *ptr;
		    server_local_sound(pid, SOUND_EVENT_PCM, pcm_successful_hit,
		                       NULL, 1.0F);
		    e->health -= 5;    // damage per hit
		    if (e->type == ENTITY_MONSTER) {
		      // Start the red hit flash on the client copy of this entity.
		      server_local_entity_hurt(id);

		      // Hop away from the attacker (non-lethal hits only).
		      if (e->health > 0
		          && (e->data.monster.id == ANIMAIL_PIG
		              || e->data.monster.id == ANIMAIL_SHEEP
		              || e->data.monster.id == MONSTER_CREEPER)) {
		        float kx = e->pos[0] - (float)s->players[pid]->x;
		        float kz = e->pos[2] - (float)s->players[pid]->z;
		        float len = sqrtf(kx * kx + kz * kz);
		        if (len < 0.001f) {
		          kx = 1.0f;
		          kz = 0.0f;
		          len = 1.0f;
		        }
		        e->vel[0] = kx / len * KNOCKBACK_SPEED;
		        e->vel[2] = kz / len * KNOCKBACK_SPEED;
		        e->vel[1] = KNOCKBACK_HOP_VELOCITY;
		        e->data.monster.knockback_time = KNOCKBACK_TICKS;
		      }
		    }
		    if (e->health <= 0) {
		      if (e->type == ENTITY_MINECART) {
		        // Server entity stays at spawn position; the client sends the
		        // real (client-simulated) position with the attack.
		        float* cp = call->payload.entity_attack.pos;
		        vec3 pos = { cp[0], cp[1], cp[2] };
		        server_local_spawn_item(pos, &e->data.minecart.item, true, s);
		        e->delay_destroy = 0;
		      } else if (e->type == ENTITY_BOAT) {
		        float* cp = call->payload.entity_attack.pos;
		        vec3 pos = { cp[0], cp[1], cp[2] };
		        server_local_spawn_item(pos, &e->drop_item, true, s);
		        e->delay_destroy = 0;
			  } else if (e->type == ENTITY_MONSTER) {
				if(e->data.monster.id == ANIMAIL_PIG
				   || e->data.monster.id == ANIMAIL_SHEEP) {
					e->data.monster.flee_time = 100;
					e->data.monster.flee_player_id = pid;
				}
				bool starting_creeper_fuse =
					e->data.monster.id == MONSTER_CREEPER
					&& e->data.monster.fuse < 0;
			        e->data.monster.fuse = e->data.monster.id == MONSTER_CREEPER
					? 52 : 30;
				if(starting_creeper_fuse)
					server_local_sound(pid, SOUND_EVENT_PCM, pcm_fuse,
									   e->pos, 1.0F);
			        e->ai_state = AI_FUSE;
		      }
		    }
		  }
		  break;
		}
		case SRPC_ENTITY_IGNITE: {
		  struct entity** ep
		      = dict_entity_get(s->entities, call->payload.entity_ignite.entity_id);
		  if (ep && *ep && (*ep)->type == ENTITY_MONSTER
		      && (*ep)->data.monster.id == MONSTER_CREEPER
		      && (*ep)->health > 0 && !(*ep)->data.monster.lit) {
		    struct entity* e = *ep;
		    e->data.monster.lit = true;
		    // Short fuse; keep a shorter one if it was already burning.
		    if (e->data.monster.fuse < 0
		        || e->data.monster.fuse > CREEPER_LIGHTER_FUSE_TICKS)
		      e->data.monster.fuse = CREEPER_LIGHTER_FUSE_TICKS;
		    e->ai_state = AI_FUSE;
		    server_local_sound(pid, SOUND_EVENT_PCM, pcm_fuse, e->pos, 1.0F);
		  }
		  break;
		}
		case SRPC_CHUNK_ACK:
		  for(int i = 0; i < s->remote_count; i++) {
		    struct server_remote_client* rc = s->remote_clients + i;
		    for(int k = 0; k < rc->nslots; k++) {
		      if(rc->slots[k] != pid)
		        continue;
		      rc->chunks_in_flight -= call->payload.chunk_ack.count;
		      if(rc->chunks_in_flight < 0)
		        rc->chunks_in_flight = 0;
		    }
		  }
		  break;
		case SRPC_VEHICLE_STATE: {
		  /* the rider drives its vehicle; keep the server copy in place and
		   * show it to the other consoles */
		  struct entity** ep = dict_entity_get(
		      s->entities, call->payload.vehicle_state.entity_id);
		  if(!ep || !*ep
		     || ((*ep)->type != ENTITY_BOAT && (*ep)->type != ENTITY_MINECART))
		    break;
		  struct entity* e = *ep;
		  glm_vec3_copy(call->payload.vehicle_state.pos, e->pos);
		  if(e->type == ENTITY_BOAT)
		    e->data.boat.yaw = call->payload.vehicle_state.yaw;
		  if(s->remote_count > 0) {
		    svout_rpc_send(&(struct client_rpc) {
		      .type = CRPC_VEHICLE_STATE,
		      .payload.vehicle_state.entity_id = e->id,
		      .payload.vehicle_state.pos = {e->pos[0], e->pos[1], e->pos[2]},
		      .payload.vehicle_state.yaw = call->payload.vehicle_state.yaw,
		      .payload.vehicle_state.ridden = call->payload.vehicle_state.ridden,
		      .payload.vehicle_state.rider_slot = pid,
		      .payload.vehicle_state.rider_off = {
		        call->payload.vehicle_state.rider_off[0],
		        call->payload.vehicle_state.rider_off[1],
		        call->payload.vehicle_state.rider_off[2]},
		    });
		  }
		} break;
		case SRPC_BOAT_CONTROL: {
		  // Apply the rider's steer/throttle to the server boat. The boat's own
		  // tick_server integrates it; here we just latch the inputs so the
		  // server stays authoritative over the motion (client only interpolates).
		  struct entity** ep = dict_entity_get(
		      s->entities, call->payload.boat_control.entity_id);
		  if (ep && *ep && (*ep)->type == ENTITY_BOAT) {
		    struct entity* e = *ep;
		    if (call->payload.boat_control.dismount) {
		      e->data.boat.passenger_id = 0;
		      e->data.boat.control_forward = 0;
		      e->data.boat.control_turn = 0;
		      e->data.boat.powered = false;
		    } else {
		      e->data.boat.passenger_id = 1; // marker: ridden
		      e->data.boat.control_forward = call->payload.boat_control.forward;
		      e->data.boat.control_turn = call->payload.boat_control.turn;
		      e->data.boat.powered = call->payload.boat_control.powered;
		    }
		  }
		} break;
		case SRPC_ITEM_USE: {
		  // Right-click use with no block/entity target (e.g. drinking milk).
		  struct item_data it_data;
		  if(inventory_get_hotbar_item(&player->inventory, &it_data)) {
		    struct item* it = item_get(&it_data);
		    if(server_local_eat(s, pid, it_data.id)) {
		      /* Food use was handled above. */
		    } else if(it && it_data.id == ITEM_MILK_BUCKET && it->onItemPlace) {
		      it->onItemPlace(s, &it_data, NULL, NULL, SIDE_TOP);
		    } else if(it && it_data.id == ITEM_FISHING_ROD) {
		      // Cast or reel: find an existing hook owned by this player.
		      uint32_t owner_key = (uint32_t)pid + 1;
		      uint32_t existing_id = 0;
		      bool has_bite = false;
		      struct item_data catch_item = {.id = 0};

		      vec3 hook_pos_found = {0, 0, 0};
		      dict_entity_it_t eit;
		      dict_entity_it(eit, s->entities);
		      while(!dict_entity_end_p(eit)) {
		        struct entity* ent = dict_entity_ref(eit)->value;
		        if(ent && ent->type == ENTITY_FISHING_HOOK
		           && ent->data.fishing_hook.owner_id == owner_key) {
		          existing_id  = ent->id;
		          has_bite     = ent->data.fishing_hook.has_bite;
		          catch_item   = ent->data.fishing_hook.catch_item;
		          glm_vec3_copy(ent->pos, hook_pos_found);
		          break;
		        }
		        dict_entity_next(eit);
		      }

		      if(existing_id) {
		        // Reel in: spawn the catch if there was a bite.
		        if(has_bite && catch_item.id != 0)
		          server_local_spawn_item(hook_pos_found, &catch_item,
		                                  false, s);

		        // Destroy the hook (server + client).
		        struct entity** ep = dict_entity_get(s->entities, existing_id);
		        if(ep) free(*ep);
		        dict_entity_erase(s->entities, existing_id);
		        svout_rpc_send(&(struct client_rpc) {
		          .type = CRPC_ENTITY_DESTROY,
		          .payload.entity_destroy.entity_id = existing_id,
		        });
		      } else {
		        // Cast: spawn a new hook from the player's eye.
		        vec3 hook_pos = {
		            (float)player->x,
		            (float)player->y + 0.6f,
		            (float)player->z,
		        };
		        server_local_spawn_fishing_hook(hook_pos,
		                                        player->rx, player->ry,
		                                        owner_key, s);
		      }

		      // Reduce rod durability by 1 on each cast or reel-in.
		      // If it breaks, clear the hotbar slot.
		      {
		        const size_t hotbar_rel = inventory_get_hotbar(&player->inventory);
		        const size_t slot_abs   = INVENTORY_SLOT_HOTBAR + hotbar_rel;
		        struct item_data rod_it;
		        inventory_get_hotbar_item(&player->inventory, &rod_it);
		        struct item* rod = item_get(&rod_it);
		        if(rod && rod->has_damage) {
		          rod_it.durability++;
		          if(rod_it.durability >= rod->max_damage)
		            rod_it = (struct item_data) {0}; // broken
		          inventory_set_slot(&player->inventory, slot_abs, rod_it);
		          set_inv_slot_t dura_changes;
		          set_inv_slot_init(dura_changes);
		          set_inv_slot_push(dura_changes, slot_abs);
		          server_local_send_inv_changes(pid, dura_changes,
		                                        &player->inventory,
		                                        WINDOWC_INVENTORY);
		          set_inv_slot_clear(dura_changes);
		        }
		      }
		    }
		  }
		} break;
		case SRPC_PLAYER_ATTACK:
#ifdef SPLITSCREEN
		  if(call->payload.player_attack.target_player_id < s->players_cap
		     && s->players[call->payload.player_attack.target_player_id]->active
		     && call->payload.player_attack.target_player_id != pid) {
			uint8_t target_pid = call->payload.player_attack.target_player_id;
			struct server_player* target = s->players[target_pid];
			if(target->has_pos
			   && target->dimension == player->dimension) {
				server_local_set_player_health(
					s, target_pid, target->health - HEALTH_PER_HEART);
			}
		  }
#endif
		  break;
		case SRPC_CLIENT_SETTINGS: {
			int vd = call->payload.client_settings.view_distance;
#ifdef SPLITSCREEN
			s->players[pid]->view_distance = vd;
			/* remote players keep the (unique) name they joined with */
			if(pid < SVOUT_LOCAL_SLOTS && call->payload.client_settings.name[0]
			   && strcmp(s->players[pid]->name,
						 call->payload.client_settings.name)) {
				memcpy(s->players[pid]->name, call->payload.client_settings.name,
					   sizeof(s->players[pid]->name));
				s->players[pid]->vis_spawned = false; /* re-announce */
			}
			/* player 0 speaks for the (single, local) client for now */
			if(pid == 0) {
				int n = call->payload.client_settings.num_local_players;
				if(n < 1) n = 1;
				server_local_set_local_players(s, n);
				s->debug_no_damage = call->payload.client_settings.no_damage;
			}
#else
			s->player.view_distance = vd;
			s->debug_no_damage = call->payload.client_settings.no_damage;
#endif
		} break;
		/* handled before the switch */
		case SRPC_PLAYER_JOIN:
		case SRPC_PLAYER_LEAVE:
			break;
		case SRPC_SERVER_CONFIG:
			/* TODO(network): accept only from the in-process host */
			if(call->payload.server_config.chunk_build_per_tick > 0)
				s->chunk_build_per_tick
					= call->payload.server_config.chunk_build_per_tick;
			if(call->payload.server_config.chunk_build_budget_ms > 0)
				s->chunk_build_budget_ms
					= call->payload.server_config.chunk_build_budget_ms;
			break;
		case SRPC_LOAD_WORLD:
			if(call->payload.load_world.num_players > 0) {
				server_local_set_local_players(
					s, call->payload.load_world.num_players);
			}
			#ifdef SPLITSCREEN
			{
				int player_count = s->num_players;
				for(int i = 0; i < player_count; i++) {
					s->players[i]->has_pos = false;
					s->players[i]->finished_loading = false;
					s->players[i]->active_inventory = &s->players[i]->inventory;
					s->players[i]->oxygen = MAX_OXYGEN;
					s->players[i]->health = MAX_PLAYER_HEALTH;
					inventory_clear(&s->players[i]->inventory);
				}
			}
			#else
			assert(!player->has_pos);
			player->finished_loading = false;
			#endif

			string_set(s->level_name, call->payload.load_world.name);
			string_clear(call->payload.load_world.name);
			s->find_spawn = call->payload.load_world.find_spawn;
			memcpy(s->local_keys, call->payload.load_world.player_keys,
				   sizeof(s->local_keys));
			/* a world made by this version is no release world, even though
			 * its level.dat has a Player */
			if(s->find_spawn)
				legacy_players_mark_new(string_get_cstr(s->level_name));
#ifdef SRPC_LOAD_WORLD_DEBUG
			CAVEX_DEBUG_PRINTF("[DEBUG server_local SRPC_LOAD_WORLD] name='%s'\n", string_get_cstr(s->level_name));
#endif
			if(level_archive_create(&s->level, s->level_name)) {
				memset(s->creative_saved_items, 0,
					   sizeof(s->creative_saved_items));
				level_archive_read_creative_inventory(
					&s->level, s->creative_saved_items,
					CREATIVE_INVENTORY_SIZE);
				vec3 base_pos = {0.0f, 80.0f, 0.0f};
				vec2 base_rot = {0.0f, 0.0f};
				enum world_dim dim = WORLD_DIM_OVERWORLD;

				// Load base player state (single-player format). If missing, keep defaults.
				level_archive_read_player(&s->level, base_pos, base_rot, NULL, &dim);

				/* Beide Dimensionen gleichzeitig aufbauen; Spieler starten
				 * immer in der Oberwelt (Spawn-Punkt ist immer Overworld). */
				server_world_create(&s->worlds[0], s->level_name, WORLD_DIM_OVERWORLD);
				server_world_create(&s->worlds[1], s->level_name, WORLD_DIM_NETHER);
				{
					int64_t world_seed = 0;
					if(!level_archive_read(&s->level, LEVEL_RANDOM_SEED, &world_seed, 0)
					   || world_seed == 0) {
						world_seed = server_local_hash_seed_from_name(
							string_get_cstr(s->level_name));
						level_archive_write(&s->level, LEVEL_RANDOM_SEED, &world_seed);
					}
					server_world_set_seed(&s->worlds[0], world_seed);
					server_world_set_seed(&s->worlds[1], world_seed);
				}
				s->world_initialized = true;

				level_archive_read(&s->level, LEVEL_TIME, &s->world_time, 0);

				{
					/* the world's game mode; players with a save of their own
					 * get theirs back below */
					int32_t gm = 0;
					level_archive_read(&s->level, LEVEL_PLAYER_GAMEMODE, &gm, 0);
					for(int i = 0; i < s->num_players && i < SVOUT_LOCAL_SLOTS; i++)
						s->players[i]->creative = (gm == 1);
				}

				// Read health/spawn if present (old `level.dat` may not have it).
				{
					short health = MAX_PLAYER_HEALTH;
					if(level_archive_read(&s->level, LEVEL_PLAYER_HEALTH, &health, 0)) {
						if(health > MAX_PLAYER_HEALTH)
							health = MAX_PLAYER_HEALTH;
						if(health < 0)
							health = MAX_PLAYER_HEALTH;
					}

					int spawn_x = (int)floorf(base_pos[0]);
					int spawn_y = (int)floorf(base_pos[1]);
					int spawn_z = (int)floorf(base_pos[2]);
					level_archive_read(&s->level, LEVEL_PLAYER_SPAWNX, &spawn_x, 0);
					level_archive_read(&s->level, LEVEL_PLAYER_SPAWNY, &spawn_y, 0);
					level_archive_read(&s->level, LEVEL_PLAYER_SPAWNZ, &spawn_z, 0);

#ifdef SPLITSCREEN
						int player_count = s->num_players;
						for(int i = 0; i < player_count; i++) {
							struct server_player* sp = s->players[i];
						/* Neue Welt (find_spawn) oder Spieler ≥1: immer Oberwelt.
						 * Bestehende Welt, Spieler 0: gespeicherte Dimension laden. */
						sp->dimension = (s->find_spawn || i > 0)
						                ? WORLD_DIM_OVERWORLD : dim;
						sp->x = base_pos[0] + (float)(i * 2);
						sp->y = base_pos[1];
						sp->z = base_pos[2] + (float)(i * 2);
						sp->rx = base_rot[0];
						sp->ry = base_rot[1];
						sp->fall_distance = 0.0f;
						sp->old_vel_y = 0;
						sp->vel_y = 0;
						sp->has_pos = true;
						sp->health = health;
						sp->spawn_x = spawn_x;
						sp->spawn_y = spawn_y;
							sp->spawn_z = spawn_z;
							sp->active_inventory = &sp->inventory;
							sp->finished_loading = false;
							sp->portal_ticks = 0;
							sp->portal_ticks_sent = -1; /* resend 0 to the client */
						}

					/* every local player has a save of its own under its id; a
					 * player new to this world keeps the defaults above */
					for(int i = 0; i < player_count && i < SVOUT_LOCAL_SLOTS; i++)
						if(s->local_keys[i][0])
							player_save_load(string_get_cstr(s->level_name),
											 s->local_keys[i], s->players[i]);
					dim = s->players[0]->dimension;
#else
						player->dimension = dim;
					player->x = base_pos[0];
					player->y = base_pos[1];
					player->z = base_pos[2];
					player->rx = base_rot[0];
					player->ry = base_rot[1];
					player->fall_distance = 0.0f;
					player->old_vel_y = 0;
					player->vel_y = 0;
					player->has_pos = true;
					player->health = health;
					player->spawn_x = spawn_x;
					player->spawn_y = spawn_y;
						player->spawn_z = spawn_z;
						player->active_inventory = &player->inventory;
						player->finished_loading = false;

						level_archive_read_inventory(&s->level, &player->inventory);
#endif
					}

				chest_archive_read(s->chest_pos, s->chest_items[0], s->level_name);
				server_local_load_pending_chests(s);
					dispenser_archive_read(s->dispenser_pos, s->dispenser_items[0], s->level_name);
					/* A powered dispenser loaded from disk has no rising edge. */
				for(int i = 0; i < MAX_DISPENSERS; i++)
					s->dispenser_state_initialized[i] = false;
				furnace_archive_read(s->furnaces, s->level_name);
				sign_archive_read(s->sign_pos, s->sign_texts[0], s->level_name);
				server_local_load_portal_registry(s);

				dict_entity_reset(s->entities);

				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_WORLD_RESET,
					.payload.world_reset.dimension = dim,
					.payload.world_reset.local_entity = 0,
				});

				// Send initial player positions immediately so the client can
				// start rendering while chunks stream in.
#ifdef SPLITSCREEN
				for(int i = 0; i < s->num_players; i++) {
					struct server_player* sp = s->players[i];
					svout_rpc_send(&(struct client_rpc) {
						CRPC_PLAYER_ID(i)
						.type = CRPC_PLAYER_POS,
						.payload.player_pos.position
							= {sp->x, sp->y, sp->z},
						.payload.player_pos.rotation
							= {sp->rx, sp->ry},
				});
			}
#else
				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_PLAYER_POS,
					.payload.player_pos.position
						= {player->x, player->y, player->z},
					.payload.player_pos.rotation
						= {player->rx, player->ry},
				});
#endif

				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_TIME_SET,
					.payload.time_set = s->world_time,
				});

#ifdef SPLITSCREEN
				for(int i = 0; i < s->num_players; i++) {
					svout_rpc_send(&(struct client_rpc) {
						CRPC_PLAYER_ID(i)
						.type = CRPC_PLAYER_SET_HEALTH,
						.payload.player_set_health.health = s->players[i]->health
					});
					svout_rpc_send(&(struct client_rpc) {
						CRPC_PLAYER_ID(i)
						.type = CRPC_PLAYER_SET_FOOD,
						.payload.player_set_food.food = s->players[i]->food,
						.payload.player_set_food.saturation = s->players[i]->saturation
					});
				}
#else
				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_PLAYER_SET_HEALTH,
					.payload.player_set_health.health = player->health
				});
				svout_rpc_send(&(struct client_rpc) {
					.type = CRPC_PLAYER_SET_FOOD,
					.payload.player_set_food.food = player->food,
					.payload.player_set_food.saturation = player->saturation
				});
#endif
			}
			break;
	}
}

static void entity_server_step_sound(struct entity* e,
                                     struct server_local* server) {
	if(!e || e->type != ENTITY_MONSTER || e->health <= 0)
		return;
	if(e->data.monster.step_sound_cooldown > 0)
		e->data.monster.step_sound_cooldown--;
	if(!e->on_ground || e->data.monster.step_sound_cooldown > 0)
		return;
	float dx = e->pos[0] - e->pos_old[0];
	float dz = e->pos[2] - e->pos_old[2];
	if(dx * dx + dz * dz < 0.0001f)
		return;
	struct block_data below = {.type = BLOCK_AIR};
	struct block_data here = {.type = BLOCK_AIR};
	server_world_get_block(AWORLD(server), (w_coord_t)floorf(e->pos[0]),
	                       (w_coord_t)floorf(e->pos[1] - 0.05f),
	                       (w_coord_t)floorf(e->pos[2]), &below);
	server_world_get_block(AWORLD(server), (w_coord_t)floorf(e->pos[0]),
	                       (w_coord_t)floorf(e->pos[1] + 0.5f),
	                       (w_coord_t)floorf(e->pos[2]), &here);
	if(here.type == BLOCK_WATER_STILL || here.type == BLOCK_WATER_FLOW)
		server_local_sound(0, SOUND_EVENT_PCM, pcm_splash + rand() % 2,
		                   e->pos, 0.65f);
	else if(below.type != BLOCK_AIR)
		server_local_sound(0, SOUND_EVENT_BLOCK_STEP, below.type, e->pos,
		                   0.65f);
	e->data.monster.step_sound_cooldown = 10;
}

static void server_local_update(struct server_local* s) {
	assert(s);

	// print TPS
	#ifdef PRINT_TPS
	ptime_t this_tick = time_get();
	float dt = time_diff_s(s->last_tick, this_tick);
	float tps = 1.0F / dt;
	s->last_tick = this_tick;
	CAVEX_DEBUG_PRINTF("%f\n", tps);
	#endif

	svin_process_messages(server_local_process, s, false);

	#ifdef SPLITSCREEN
		/* every slot counts: on a dedicated server only remote players
		 * (slots >= 4) are in the world. During loading the anchor player 0
		 * has a position. */
		bool any_active = false;
		for(int i = 0; i < s->players_cap && !any_active; i++)
			any_active = s->players[i]->has_pos;
		if(!any_active || s->paused) {
			s->loading = false; /* nothing to do: keep the 50 ms pace */
			return;
		}
	#else
		if(!s->player.has_pos || s->paused)
			return;
	#endif

	// World might not be loaded yet (or just got unloaded). Avoid touching the
	// server_world / chunk dict in that case (m-dict iterators assert when the
	// dict isn't initialized).
	if(!s->world_initialized || !s->worlds[0].initialized
	   || s->worlds[0].chunks->index == NULL)
		return;

	s->world_time++;

	/* Entity-Keys vor dem Tick in ein Array snapshotten. tick_server() kann
	 * dict_entity_safe_get() aufrufen (z.B. via server_local_spawn_item),
	 * was einen Rehash ausloesen und den Iterator invalidieren wuerde. Durch
	 * das Snapshot-Muster wird das Dict waehrend des Ticks nicht iteriert. */
#define ENTITY_TICK_CAP 512
	uint32_t tick_keys[ENTITY_TICK_CAP];
	int tick_count = 0;
	{
		dict_entity_it_t snap;
		dict_entity_it(snap, s->entities);
		while(!dict_entity_end_p(snap)) {
			if(dict_entity_ref(snap)->value->tick_server
			   && tick_count < ENTITY_TICK_CAP)
				tick_keys[tick_count++] = dict_entity_ref(snap)->key;
			dict_entity_next(snap);
		}
	}

	for(int _i = 0; _i < tick_count; _i++) {
		uint32_t key = tick_keys[_i];
		struct entity** ep = dict_entity_get(s->entities, key);
		if(!ep) continue; /* wurde von einem frueheren Tick in diesem Frame entfernt */
		struct entity* e = *ep;

		bool remove = (e->delay_destroy == 0) || e->tick_server(e, s);
		entity_server_step_sound(e, s);

		if(remove) {
			svout_rpc_send(&(struct client_rpc) {
				.type = CRPC_ENTITY_DESTROY,
				.payload.entity_destroy.entity_id = key,
			});

			/* Free the mob navigator (Recast/Detour) before the entity
			 * memory itself; no-op for non-monsters. */
			entity_monster_free_nav(e);
			free(e);
			dict_entity_erase(s->entities, key);
		} else if(e->delay_destroy < 0) {
			// TODO: find a more optimized way of moving entities on both client and server
			/*
			svout_rpc_send(&(struct client_rpc) {
				.type = CRPC_ENTITY_MOVE,
				.payload.entity_move.entity_id = key,
				.payload.entity_move.pos
				= {e->pos[0], e->pos[1], e->pos[2]},
			});
			*/
		}
	}
#undef ENTITY_TICK_CAP

#ifdef SPLITSCREEN
		w_coord_t px = WCOORD_CHUNK_OFFSET(floor(s->players[0]->x));
		w_coord_t pz = WCOORD_CHUNK_OFFSET(floor(s->players[0]->z));
		float player_x = (float)s->players[0]->x;
		float player_y = (float)s->players[0]->y;
		float player_z = (float)s->players[0]->z;
#else
		w_coord_t px = WCOORD_CHUNK_OFFSET(floor(s->player.x));
		w_coord_t pz = WCOORD_CHUNK_OFFSET(floor(s->player.z));
		float player_x = (float)s->player.x;
		float player_y = (float)s->player.y;
		float player_z = (float)s->player.z;
#endif
#ifdef SPLITSCREEN
	/* Overworld chunk centres: player 0 (as before) plus every other active
	 * player in the overworld, local or remote. */
	static w_coord_t* ctr_x = NULL;
	static w_coord_t* ctr_z = NULL;
	static int ctr_cap = 0;
	if(ctr_cap < s->players_cap) {
		w_coord_t* nx = realloc(ctr_x, sizeof(*nx) * (size_t)s->players_cap);
		w_coord_t* nz = realloc(ctr_z, sizeof(*nz) * (size_t)s->players_cap);
		assert(nx && nz);
		ctr_x = nx;
		ctr_z = nz;
		ctr_cap = s->players_cap;
	}
	int ctr_count = 1;
	ctr_x[0] = px;
	ctr_z[0] = pz;
	for(int i = 1; i < s->players_cap; i++) {
		struct server_player* cp = s->players[i];
		if(!cp->active || !cp->has_pos
		   || cp->dimension != WORLD_DIM_OVERWORLD)
			continue;
		ctr_x[ctr_count] = WCOORD_CHUNK_OFFSET(floor(cp->x));
		ctr_z[ctr_count] = WCOORD_CHUNK_OFFSET(floor(cp->z));
		ctr_count++;
	}
#endif

	int vd = g_effective_view_distance;

	/* Beide Welten ticken.
	 * WICHTIG: server_world_set_block() in Block-Callbacks nutzt AWORLD(s),
	 * das von s->active_player_id abhängt. Wir setzen active_player_id
	 * temporär auf einen Spieler in der jeweiligen Dimension, damit
	 * AWORLD(s) korrekt auf die zu tickende Welt zeigt — sonst schreibt
	 * z.B. der Overworld-Gras-Tick in die Nether-Welt. */
	{
		uint8_t _saved_pid = s->active_player_id;
		int _pc = s->players_cap;

		/* Overworld nur ticken wenn ein Spieler dort ist.
		 * Ohne diese Prüfung würde AWORLD(s) auf die Nether-Welt zeigen
		 * und alle Tick-Callbacks (Gras, Blätter, Flüssigkeiten) würden
		 * Blöcke in die falsche Welt schreiben → Dirt/Setzlinge im Nether,
		 * kontinuierliche Chunk-Rebuilds (snt/fail/blt/rcv steigen). */
		{
			bool _ow_tick_player = false;
			for(int _i = 0; _i < _pc; _i++) {
				if(s->players[_i]->active
				   && s->players[_i]->dimension == WORLD_DIM_OVERWORLD) {
					s->active_player_id = (uint8_t)_i;
					_ow_tick_player = true;
					break;
				}
			}
			if(_ow_tick_player) {
				particle_spawn_dim = WORLD_DIM_OVERWORLD;
				/* around the player that is actually in the overworld (on a
				 * dedicated server player 0 is only the spawn anchor) */
				struct server_player* _tp = s->players[s->active_player_id];
				w_coord_t _tpx = WCOORD_CHUNK_OFFSET(floor(_tp->x));
				w_coord_t _tpz = WCOORD_CHUNK_OFFSET(floor(_tp->z));
			server_world_random_tick(&s->worlds[0], &s->rand_src, s, _tpx, _tpz,
				                         vd > 2 ? vd - 2 : 0);
				server_world_tick(&s->worlds[0], s);
			}
		}

		/* Nether ticken: nur wenn ein Spieler darin ist */
		if(s->worlds[1].initialized) {
			bool _nether_has_player = false;
			for(int _i = 0; _i < _pc; _i++) {
				if(s->players[_i]->active
				   && s->players[_i]->dimension == WORLD_DIM_NETHER) {
					s->active_player_id = (uint8_t)_i;
					_nether_has_player = true;
					break;
				}
			}
			if(_nether_has_player) {
				/* Nether-Spieler-Chunk-Position für den Tick verwenden */
				w_coord_t _npx = WCOORD_CHUNK_OFFSET(
				    floor(s->players[s->active_player_id]->x));
				w_coord_t _npz = WCOORD_CHUNK_OFFSET(
				    floor(s->players[s->active_player_id]->z));
				particle_spawn_dim = WORLD_DIM_NETHER;
			server_world_random_tick(&s->worlds[1], &s->rand_src, s,
				                         _npx, _npz, vd > 2 ? vd - 2 : 0);
				server_world_tick(&s->worlds[1], s);
			particle_spawn_dim = WORLD_DIM_OVERWORLD;
			}
		}

		s->active_player_id = _saved_pid;
	}
	/* Water flow: every 5th tick, process the cells woken by recent block
	 * changes (Minecraft's fluid tick rate). Static/generated water that nobody
	 * disturbed is never scheduled, so it stays put and doesn't churn. */
	if(s->world_time % 5 == 0)
		server_local_tick_fluids(s);
	/* natural spawning near an active overworld player (nobody -> none) */
	{
		struct server_player* _sp = NULL;
		for(int _i = 0; _i < s->players_cap && !_sp; _i++) {
			struct server_player* _c = s->players[_i];
			if(_c->active && _c->has_pos
			   && _c->dimension == WORLD_DIM_OVERWORLD)
				_sp = _c;
		}
		if(_sp) {
			player_x = (float)_sp->x;
			player_y = (float)_sp->y;
			player_z = (float)_sp->z;
			server_local_try_spawn_nearby_animal(s, player_x, player_y,
												 player_z);
			server_local_try_spawn_nearby_dark_monster(s, player_x, player_y,
														player_z);
		}
	}

#ifndef SPLITSCREEN
	w_coord_t cx, cz;
#endif
	/* Langsame Erholung: alle 200 Ticks (10 s bei 20 TPS) Sichtweite um 1
	 * erhöhen, falls sie unter MAX_VIEW_DISTANCE liegt. */
	static int vd_prev = MAX_VIEW_DISTANCE;
	#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
	static int dbg_tick = 0;
	#endif

#ifdef PLATFORM_WII
	/* Adaptive Chunk-Grenze + Sichtweiten-Governor (alle 20 Ticks ~1s).
	 * Seit dem festen zlib-Save-Puffer (nbt_zarena) gibt es keinen großen,
	 * fragmentierenden malloc mehr -> der FREIE Speicher ist wieder ein
	 * zuverlässiges Signal. Also: g_chunk_cap direkt am freien Speicher führen.
	 *   viel frei (> HIGH) -> cap schnell anheben (zügige Erholung)
	 *   wenig frei (< LOW)  -> cap senken (Druck ablassen)
	 * Der OOM-Handler senkt cap zusätzlich hart, falls doch mal ein malloc
	 * scheitert. So kann cap NICHT mehr bei einem Ausreißer-Tief kleben. */
	static int ram_check_counter = 0;
	static int vd_cooldown = 0;
	if(vd_cooldown > 0)
		vd_cooldown--;
	if(++ram_check_counter >= 20) {
		ram_check_counter = 0;

		size_t lc = dict_server_chunks_size(s->worlds[0].chunks)
		          + dict_server_chunks_size(s->worlds[1].chunks);
		int vd = g_effective_view_distance;

		/* Freigegebenen Heap-Top an die MEM2-Arena zurueckgeben (falls dieser
		 * libogc-malloc das per sbrk-Shrink unterstuetzt). Ohne das kehrt MEM2
		 * nie zurueck -> jeder Working-Set-Peak frisst MEM2 dauerhaft auf. */
		malloc_trim(0);

		u32 mem2_free = (u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo();
		u32 mem1_free = (u32)mallinfo().fordblks + SYS_GetArena1Size();
		u32 free_mb = (mem2_free + mem1_free) / (1024u * 1024u);
		server_stats.chunks.free_mb = (int)free_mb;
#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
		u32 mem2_mb = mem2_free / (1024u * 1024u);
#endif

		/* free_mb = GESAMTER wiederverwendbarer Speicher (Free-List + Arenen).
		 * Das ist das relevante Mass: nach den Pools (Server-Chunk, Client-Block,
		 * Transfer) und der NBT-Arena braucht das Nachladen KEINE grosse
		 * zusammenhaengende Allokation aus der MEM2-Arena mehr -> die Free-List
		 * (auch wenn sie physisch in MEM2 liegt) bedient es. Darum steuert der
		 * Governor nur nach free_mb; die alte mem2arena>=2-Sperre hat den
		 * gewuenschten vd-Wert grundlos ignoriert, obwohl 28MB frei waren.
		 * Echte Allokationsfehler faengt der OOM-Handler (senkt cap hart) ab. */
		if(free_mb >= 8 && g_chunk_cap < SERVER_CHUNK_HARD_CAP) {
			g_chunk_cap += 8;
			if(g_chunk_cap > SERVER_CHUNK_HARD_CAP)
				g_chunk_cap = SERVER_CHUNK_HARD_CAP;
		} else if(free_mb < 4 && g_chunk_cap > 8) {
			g_chunk_cap -= 4;
		}

		/* Vom Spieler gewuenschte Sichtweite als Obergrenze (nie ueber die harte
		 * MAX_VIEW_DISTANCE). Kleiner gestellt -> beide Splitscreen-Spieler
		 * passen sicher in die Chunk-Grenze, kein vd-Pumpen das Spieler 2 die
		 * Chunks wegnimmt. */
		int user_vd = server_local_requested_view_distance(s);
		if(user_vd < MIN_VIEW_DISTANCE) user_vd = MIN_VIEW_DISTANCE;
		if(user_vd > MAX_VIEW_DISTANCE) user_vd = MAX_VIEW_DISTANCE;

		if(vd > user_vd) {
			/* Setting wurde gesenkt -> sofort darauf klemmen. */
			g_effective_view_distance = user_vd;
		} else if(free_mb < 6 && vd > MIN_VIEW_DISTANCE) {
			/* vd nur bei ECHTEM Speicherdruck senken (freier Speicher knapp),
			 * NICHT blos weil die Chunk-Zahl den Cap kratzt. Sonst schrumpft die
			 * gewuenschte Sichtweite, obwohl noch RAM frei ist (dein Fall: 28MB
			 * frei, Wert ignoriert). Die Chunk-Zahl deckelt separat der harte
			 * Lade-Stopp (chunks >= g_chunk_cap) -> bei zwei getrennten Spielern
			 * fehlen am Rand hoechstens ein paar Chunks, statt beiden die Sicht
			 * zu kuerzen. */
			g_effective_view_distance--;
			vd_cooldown = 60; /* 3 s Sperre -> kein Pumpen */
			CDBG("[VD] RAM pressure (%zu/%d, %uMB free, MEM2=%uMB) -> vd=%d\n",
				 lc, g_chunk_cap, free_mb, mem2_mb, g_effective_view_distance);
		} else if(free_mb >= 10
				  && lc < (size_t)(g_chunk_cap * 60 / 100)
				  && vd_cooldown == 0 && vd < user_vd) {
			g_effective_view_distance++;
			CDBG("[VD] Luft (%zu/%d, %uMB frei, MEM2=%uMB) -> vd=%d\n",
				 lc, g_chunk_cap, free_mb, mem2_mb, g_effective_view_distance);
		}
	}
#else
	/* PC: keine RAM-Begrenzung, aber die gewuenschte Sichtweite respektieren. */
	{
		int user_vd = server_local_requested_view_distance(s);
		if(user_vd < MIN_VIEW_DISTANCE) user_vd = MIN_VIEW_DISTANCE;
		if(user_vd > MAX_VIEW_DISTANCE) user_vd = MAX_VIEW_DISTANCE;
		g_effective_view_distance = user_vd;
	}
#endif

	bool vd_shrank = g_effective_view_distance < vd_prev;
	if(vd_shrank)
		CDBG("[VD] gesunken %d->%d\n", vd_prev, g_effective_view_distance);
	vd_prev = g_effective_view_distance;

	/* Alle 40 Ticks (~2s) Gesamtstatus ausgeben */
	#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
	if(++dbg_tick >= 40) {
		dbg_tick = 0;
		extern volatile unsigned long chunk_mesher_dbg_sent;
		extern volatile unsigned long chunk_mesher_dbg_failed;
		extern volatile unsigned long chunk_mesher_dbg_built;
		extern volatile unsigned long chunk_mesher_dbg_recv;
		/* Debug: Leak-Diagnose. cchunks = live Client-Chunks (chunk_init -
		 * chunk_destroy); csec = geladene Client-Sections; uord = tatsaechlich
		 * belegte Heap-Bytes (KB). Steigt cchunks/uord bei konstantem chunks,
		 * leakt der Client-Load/Unload-Pfad. */
		extern volatile long chunk_live_count;
		size_t nc = dict_server_chunks_size(s->worlds[0].chunks)
		          + dict_server_chunks_size(s->worlds[1].chunks);
		unsigned mem2f = 0, mem1f = 0, uordk = 0;
#ifdef PLATFORM_WII
		mem2f = (unsigned)(((u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo()) / 1024);
		mem1f = (unsigned)(((u32)mallinfo().fordblks + SYS_GetArena1Size()) / 1024);
		uordk = (unsigned)((u32)mallinfo().uordblks / 1024);
#endif
		/* mem2arena = noch NICHT beanspruchte MEM2-Arena (Arena2Hi-Lo, physisch).
		 * heapfree = GESAMTE Heap-Free-List (fordblks + freie MEM1-Arena) -- der
		 * newlib-Heap waechst von MEM1 nahtlos in MEM2 hinein, daher liegt diese
		 * Free-List physisch in BEIDEN Baenken und kann 24MB (MEM1 physisch)
		 * ueberschreiten. Das ist wiederverwendbarer Speicher, NICHT "MEM1". */
		CDBG("[STATUS] vd=%d chunks=%zu cchunks=%ld csec=%zu ccpool=%d cap=%d mem2arena=%uK heapfree=%uK uord=%uK sent=%lu fail=%lu built=%lu\n",
			 g_effective_view_distance, nc, chunk_live_count,
			 world_loaded_chunks(&gstate.world), client_chunk_pool_slots(),
			 g_chunk_cap, mem2f, mem1f, uordk,
			 chunk_mesher_dbg_sent, chunk_mesher_dbg_failed,
			 chunk_mesher_dbg_built);

		/* Pro Spieler: geladene und fehlende Chunks im Sichtbereich */
		#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
		for(int pi = 0; pi < ctr_count; pi++) {
			w_coord_t ppx = ctr_x[pi], ppz = ctr_z[pi];
			int loaded = 0, missing = 0;
			for(w_coord_t cz = ppz - vd; cz <= ppz + vd; cz++) {
				for(w_coord_t cx = ppx - vd; cx <= ppx + vd; cx++) {
					if(CHUNK_DIST2(ppx, cx, ppz, cz) > vd * vd)
						continue;
					if(server_world_is_chunk_loaded(&s->worlds[0], cx, cz))
						loaded++;
					else
						missing++;
				}
			}
			CDBG("[P%d] pos=(%d,%d) loaded=%d missing=%d\n",
				 pi + 1, (int)ppx, (int)ppz, loaded, missing);
		}
		#endif
	}
	#endif

	/* Overworld-Chunks nur laden/generieren wenn ein Spieler dort ist.
	 * Wenn alle Spieler im Nether sind, wird keine Overworld-Generation
	 * ausgelöst und keine Nether-Blöcke entstehen durch Overworld-Ticks. */
#ifdef SPLITSCREEN
	{
		bool _ow_has_player = false;
		int _pc2 = s->players_cap;
		for(int _i = 0; _i < _pc2; _i++) {
			if(s->players[_i]->active && s->players[_i]->has_pos
			   && s->players[_i]->dimension == WORLD_DIM_OVERWORLD) {
				_ow_has_player = true;
				break;
			}
		}
		if(!_ow_has_player && !s->find_spawn)
			goto unload_done;
	}
#endif

	/* O(1): m-lib keeps the element count, so don't walk the whole dictionary
	 * every tick (that made each tick O(N) and the whole generation O(N^2) --
	 * the more chunks were loaded, the slower generation got). */
	size_t loaded_chunks = dict_server_chunks_size(s->worlds[0].chunks);
#ifdef SPLITSCREEN
	{
		size_t max_allowed = (size_t)(2 * vd + 1) * (size_t)(2 * vd + 1);
		max_allowed *= (size_t)ctr_count;
		/* Harte (adaptive) Speichergrenze: nie mehr als g_chunk_cap Chunks
		 * gleichzeitig, egal was vd sagt. Deckelt den RAM zuverlässig. */
		if(max_allowed > (size_t)g_chunk_cap)
			max_allowed = (size_t)g_chunk_cap;

		if(loaded_chunks == 0) {
			goto unload_done;
		}

		/* WICHTIG: Chunks AUSSERHALB der Sichtweite beider Spieler (d > vd^2)
		 * werden IMMER entladen -- auch wenn loaded == cap. Frueher lief die
		 * Eviction nur bei loaded > max_allowed; bei loaded == cap blieben
		 * veraltete (out-of-range) Chunks liegen und belegten das Budget, sodass
		 * ein laufender Spieler seine fehlenden In-Range-Chunks nicht mehr laden
		 * konnte (P1 missing=30 trotz freiem RAM). Nur die Rate skaliert mit dem
		 * Ueberschuss; unter Cap raeumen wir mit einer Basisrate zuegig auf. */
		size_t over = loaded_chunks > max_allowed ? loaded_chunks - max_allowed : 0;
		int evict_limit = vd_shrank ? (int)loaded_chunks
		                : over > 4 * max_allowed ? 16
		                : over > 2 * max_allowed ? 8 : 8;

		/* Kandidaten sammeln (Iteration vor Eviction, da dict-Änderung
		 * während Iteration nicht sicher ist). MAX_CHUNKS als obere Grenze.
		 * static: nur der Server-Thread nutzt das (nicht reentrant) -> hält
		 * ~1KB vom ohnehin tiefen server_local_update-Stackframe fern
		 * (Stack-Overflow-Schutz auf dem kleinen Wii-Thread-Stack). */
		static w_coord_t evict_x[MAX_CHUNKS], evict_z[MAX_CHUNKS];
		int evict_count = 0;

		dict_server_chunks_it_t u_it;
		dict_server_chunks_it(u_it, s->worlds[0].chunks);
		while(!dict_server_chunks_end_p(u_it)
			  && evict_count < evict_limit && evict_count < MAX_CHUNKS) {
			int64_t id = dict_server_chunks_ref(u_it)->key;
			w_coord_t ucx = S_CHUNK_X(id);
			w_coord_t ucz = S_CHUNK_Z(id);
			w_coord_t d = CHUNK_DIST2(px, ucx, pz, ucz);
			for(int ci = 1; ci < ctr_count; ci++) {
				w_coord_t d1 = CHUNK_DIST2(ctr_x[ci], ucx, ctr_z[ci], ucz);
				if(d1 < d) d = d1;
			}
			if(d > vd * vd) {
				evict_x[evict_count] = ucx;
				evict_z[evict_count] = ucz;
				evict_count++;
			}
			dict_server_chunks_next(u_it);
		}

		#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
		static unsigned long evict_total = 0;
		#endif
		if(evict_count > 0) {
			#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
			evict_total += evict_count;
			#endif
			#if CHUNK_MESHER_DEBUG && defined(PLATFORM_PC)
			CDBG("[EVICT] %d chunks (total=%lu loaded=%zu->%zu max=%zu vd=%d)\n",
				 evict_count, evict_total, loaded_chunks,
				 loaded_chunks - evict_count, max_allowed,
				 g_effective_view_distance);
			#else
			CDBG("[EVICT] %d chunks (total=%lu loaded=%zu->%zu max=%zu vd=%d)\n",
				 evict_count, 0UL, loaded_chunks,
				 loaded_chunks - evict_count, max_allowed,
				 g_effective_view_distance);
			#endif
		}
		for(int i = 0; i < evict_count; i++) {
			/* erste 2 Chunks pro Tick einzeln loggen (Ringpuffer nicht fluten) */
			if(i < 2)
				CDBG("[EVICT]   -> chunk (%d,%d)\n",
					 (int)evict_x[i], (int)evict_z[i]);
			server_world_save_chunk(&s->worlds[0], true, evict_x[i], evict_z[i]);
			svout_rpc_send(&(struct client_rpc) {
				.type = CRPC_UNLOAD_CHUNK,
				.payload.unload_chunk.x = evict_x[i],
				.payload.unload_chunk.z = evict_z[i],
				.payload.unload_chunk.dimension = WORLD_DIM_OVERWORLD,
			});
		}
	}
unload_done: ;
#else
	if(server_world_furthest_chunk(&s->worlds[0], vd, px, pz, &cx, &cz)) {
		CDBG("[EVICT] chunk (%d,%d) loaded=%zu vd=%d\n",
			 (int)cx, (int)cz, loaded_chunks, g_effective_view_distance);
		server_world_save_chunk(&s->worlds[0], true, cx, cz);
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_UNLOAD_CHUNK,
			.payload.unload_chunk.x = cx,
			.payload.unload_chunk.z = cz,
		});
	}
#endif

#ifdef SPLITSCREEN
	int num_players = s->num_players;
	bool finished_loading = true;
	for (int i = 0; i < num_players; i++) {
		if (!s->players[i]->finished_loading) {
			finished_loading = false;
			break;
		}
	}
#else
	bool finished_loading = s->player.finished_loading;
#endif

	/* Chunk build speed is configurable via SRPC_SERVER_CONFIG (applies both while
	 * loading AND while streaming in game):
	 *  - chunk_build_per_tick: work units per server tick. While generating a new
	 *    world it counts *whole chunks* finished per tick; otherwise it counts
	 *    generation/load steps per tick.
	 *  - chunk_build_budget_ms: time budget per tick in milliseconds. NOTE: in
	 *    game the chunk loop shares the 50ms tick with game logic, so a very
	 *    large budget can make gameplay run in slow motion while it generates. */
	bool generating = s->find_spawn;

	int chunk_build = s->chunk_build_per_tick;
	if(chunk_build < 1)
		chunk_build = 1;

	int load_per_tick;
	int chunk_budget_ms;
	if(finished_loading) {
		/* IN GAME: generation speed is controlled by the user settings
		 * (chunk_build_*). Thanks to the mesher running at a HIGHER thread
		 * priority than this server thread, meshing always preempts generation,
		 * so rendering/block edits stay responsive even at a large budget --
		 * raising the budget just lets generation use more of each tick.
		 *  - chunk_build_budget_ms = milliseconds of each ~50ms tick spent
		 *    generating (the main knob). Going much above ~40ms eats the whole
		 *    tick, so the game clock (movement etc.) starts to run slow.
		 *  - chunk_build_per_tick = hard cap on generation steps per tick (set
		 *    high to let the time budget be the only limit). */
		chunk_budget_ms = s->chunk_build_budget_ms;
		if(chunk_budget_ms < 1)
			chunk_budget_ms = 1;
		load_per_tick = chunk_build;
	} else {
		/* LOADING SCREEN: always run at full speed, independent of the in-game
		 * settings (the server spins back-to-back here, nothing to keep at 50ms). */
#ifdef PLATFORM_WII
		chunk_budget_ms = 60;
#else
		chunk_budget_ms = 80;
#endif
		load_per_tick = 1000000; /* time is the only cap */
	}

	/* While loading/generating (loading screen, no game logic that must stay at
	 * 50ms) the server thread ticks back-to-back; in game it keeps a steady
	 * ~50ms tick (handled in server_local_thread). */
	s->loading = !finished_loading;

	int loaded_this_tick = 0;
	int generated_this_tick = 0;
	/* true once there is no candidate chunk left to load/generate in range */
	bool all_loaded = false;
	const char* chunk_loop_break = "entered";
	ptime_t chunk_load_start = time_get();
	int load_i = 0;
	for(; ; load_i++) {
		if(load_i >= 24 && load_i <= 26) {
			WORLD_GEN_LOG("[WORLD_GEN_LOOP_TOP] load_i=%d pending=%d\n",
				load_i,
				server_world_pending_chunk(&s->worlds[0], NULL, NULL) ? 1 : 0);
		}
		int32_t elapsed_ms = time_diff_ms(chunk_load_start, time_get());
		if(elapsed_ms >= chunk_budget_ms) {
			chunk_loop_break = "time_budget";
			WORLD_GEN_LOG("[WORLD_GEN_STOP] reason=time_budget elapsed=%d budget=%d load_i=%d\n",
				(int)elapsed_ms, chunk_budget_ms, load_i);
			break;
		}
#ifdef PLATFORM_WII
		/* Harter Lade-Stopp: nie über die Speichergrenze laden, egal was der
		 * (nur sekündlich laufende) Governor gerade als vd gesetzt hat. Ohne
		 * das könnte die Chunk-Zahl zwischen zwei Governor-Ticks über die
		 * Grenze schießen und den Speicher erschöpfen. */
		if(dict_server_chunks_size(s->worlds[0].chunks)
		   >= (size_t)g_chunk_cap) {
			chunk_loop_break = "chunk_cap";
			break;
		}
#endif
		if(generating) {
			/* new-world spawn generation happens on the loading screen -> full
			 * speed, bounded only by the loading time budget above (NOT by the
			 * in-game chunk_build_per_tick setting). */
			if(loaded_this_tick >= 1000000) { /* whole chunks per tick */
				chunk_loop_break = "generation_limit";
				break;
			}
		} else {
			if(load_i >= load_per_tick) { /* steps per tick */
				chunk_loop_break = "step_limit";
				WORLD_GEN_LOG("[WORLD_GEN_STOP] reason=step_limit load_i=%d limit=%d\n",
					load_i, load_per_tick);
				break;
			}
		}

		/* recompute nearest disk candidate each iteration */
		bool c_found = false;
		w_coord_t cand_x = 0, cand_z = 0;
		w_coord_t cand_dist2 = 0;
		if(server_world_pending_chunk(&s->worlds[0], &cand_x, &cand_z)) {
			c_found = true;
			WORLD_GEN_LOG("[WORLD_GEN_PENDING_CANDIDATE] chunk=(%d,%d) load_i=%d\n",
				(int)cand_x, (int)cand_z, load_i);
			goto chunk_candidate_ready;
		} else if(!c_found) {
		int pass_count = 1;
#ifdef SPLITSCREEN
		pass_count = ctr_count;
#endif
		for(int pass = 0; pass < pass_count; pass++) {
			w_coord_t center_x = px;
			w_coord_t center_z = pz;
#ifdef SPLITSCREEN
			center_x = ctr_x[pass];
			center_z = ctr_z[pass];
#endif
			for(w_coord_t z = center_z - vd; z <= center_z + vd; z++) {
				for(w_coord_t x = center_x - vd; x <= center_x + vd; x++) {
					w_coord_t d = CHUNK_DIST2(center_x, x, center_z, z);
				if(d > vd * vd)
					continue;
				if(!server_world_is_chunk_loaded(&s->worlds[0], x, z)
				   && (d < cand_dist2 || !c_found)
				   && !server_world_is_bad_chunk(&s->worlds[0], x, z)) {
					cand_dist2 = d;
					cand_x = x;
					cand_z = z;
					c_found = true;
				}
		}
		}
		}

			if(!c_found) {
			all_loaded = true; /* nothing left in range -> done */
			chunk_loop_break = "no_candidate";
			WORLD_GEN_LOG("[WORLD_GEN_STOP] reason=no_candidate total=%zu vd=%d\n",
				dict_server_chunks_size(s->worlds[0].chunks), vd);
				break;
			}
	chunk_candidate_ready:
		if(load_i == 25 || load_i % 100000 == 0) {
			WORLD_GEN_LOG("[WORLD_GEN_LOOP] load_i=%d candidate=(%d,%d) pending=%d\n",
				load_i, (int)cand_x, (int)cand_z,
				server_world_pending_chunk(&s->worlds[0], NULL, NULL) ? 1 : 0);
		}

		/* Transfer-Puffer ZUERST holen. Nur mit freiem Puffer den Chunk laden
		 * UND senden — sonst würde der Chunk server-seitig als geladen markiert,
		 * aber nie gesendet und nie erneut versucht (fehlender Chunk bis Reload). */
		uint8_t* block = clin_chunk_buf_take();
		if(!block) {
			/* Pool momentan leer (Client hat Puffer noch nicht zurückgegeben) —
			 * Chunk NICHT laden, nächster Tick erneut. Kein vd-- hier: der
			 * RAM-Governor regelt die Sichtweite. */
			chunk_loop_break = "transfer_pool_empty";
			WORLD_GEN_LOG("[WORLD_GEN_STOP] reason=transfer_pool_empty candidate=(%d,%d) "
				"pending=%d total=%zu\n", (int)cand_x, (int)cand_z,
				server_world_pending_chunk(&s->worlds[0], NULL, NULL) ? 1 : 0,
				dict_server_chunks_size(s->worlds[0].chunks));
			break;
		}

		struct server_chunk* sc;
		chunk_loop_break = "load_call";
		bool pending_before = server_world_pending_chunk(&s->worlds[0], NULL, NULL);
		WORLD_GEN_LOG("[WORLD_GEN_CALL] chunk=(%d,%d) pending_before=%d load_i=%d\n",
			(int)cand_x, (int)cand_z, pending_before ? 1 : 0, load_i);
		if(server_world_load_chunk(&s->worlds[0], cand_x, cand_z, &sc)) {
			WORLD_GEN_LOG("[WORLD_GEN_RETURN] result=loaded chunk=(%d,%d)\n",
				(int)cand_x, (int)cand_z);
			size_t sz = CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT;

			uint8_t* ids           = block;
			uint8_t* metadata      = block + sz;
			uint8_t* lighting_sky  = block + sz + sz / 2;
			uint8_t* lighting_torch = block + sz + sz / 2 + sz / 2;

			memcpy(ids, sc->ids, sz);
			memcpy(metadata, sc->metadata, sz / 2);
			memcpy(lighting_sky, sc->lighting_sky, sz / 2);
			memcpy(lighting_torch, sc->lighting_torch, sz / 2);

			svout_rpc_send(&(struct client_rpc) {
				.type = CRPC_CHUNK,
				.payload.chunk.x = cand_x * CHUNK_SIZE,
				.payload.chunk.y = 0,
				.payload.chunk.z = cand_z * CHUNK_SIZE,
				.payload.chunk.sx = CHUNK_SIZE,
				.payload.chunk.sy = WORLD_HEIGHT,
				.payload.chunk.sz = CHUNK_SIZE,
				.payload.chunk.ids = ids,
				.payload.chunk.metadata = metadata,
				.payload.chunk.lighting_sky = lighting_sky,
				.payload.chunk.lighting_torch = lighting_torch,
			.payload.chunk.dimension = WORLD_DIM_OVERWORLD,
			});

			/* Instabiles Wasser des Chunks wecken → fliesst im Hintergrund
			 * ueber das echte onWorldTick-System (begrenzt pro Tick, kein Lag). */
			server_world_wake_chunk_water(s, sc, cand_x, cand_z);

			loaded_this_tick++;
			if(pending_before)
				generated_this_tick++;
		} else if(server_world_pending_chunk(&s->worlds[0], NULL, NULL)) {
			/* Generierung läuft noch (mehrstufig) → Puffer zurückgeben */
			clin_chunk_buf_return(block);
			chunk_loop_break = "pending_step";
			WORLD_GEN_LOG("[WORLD_GEN_RETURN] result=pending progress=%d\n",
				server_world_pending_progress(&s->worlds[0]));
			/* KEIN Fehler: die Chunk-Generierung ist mehrstufig (Terrain ->
			 * Features -> Deko -> Finalize) und liefert pro Schritt false, bis
			 * der Chunk fertig ist. Das ist Fortschritt, NICHT OOM — die Grenze
			 * darf hier NICHT gesenkt werden (sonst spammt "[CAP] OOM" bei vollem
			 * Speicher, und der harte Cap-Stopp würgt die Generierung ab -> die
				 * beobachteten 0-ms-Leerlauf-Ticks während die Welt generiert). Den
				 * nächsten Schritt im nächsten Tick ausführen, damit die Chunk-Mesher-
				 * Queue und die Client-RPCs weiterarbeiten können. */
			continue;
		} else {
			/* Echter Fehlschlag: Allokation (malloc/Pool erschöpft) oder
			 * Archiv-Fehler OHNE laufende Generierung. Die Grenze auf die
			 * aktuell geladene Zahl minus Reserve absenken — so hört das Spiel
			 * auf, gegen eine zu hohe (fest verdrahtete) Grenze anzurennen. */
			clin_chunk_buf_return(block); /* Puffer ungenutzt → zurückgeben */
			if(s->worlds[0].load_error == SCHUNK_CORRUPT) {
				/* not a memory problem: skip this chunk and go on */
				server_stats.chunks.read_failures++;
				server_stats.chunks.bad_x = (int)cand_x;
				server_stats.chunks.bad_z = (int)cand_z;
				server_stats.chunks.bad_reason = region_archive_read_error();
				if(server_world_mark_bad_chunk(&s->worlds[0], cand_x,
											   cand_z)) {
					server_stats.chunks.corrupt++;
					printf("[server] chunk (%d, %d) cannot be read (%s), "
						   "retried in 10 s\n", (int)cand_x, (int)cand_z,
						   region_archive_read_error());
				}
				chunk_loop_break = "corrupt_chunk";
				continue;
			}
			server_stats.chunks.no_memory++;
			size_t now_loaded = dict_server_chunks_size(s->worlds[0].chunks);
			int real_cap = (int)now_loaded - 4;
			if(real_cap < 8) real_cap = 8;
			if(real_cap < g_chunk_cap) {
				g_chunk_cap = real_cap;
				CDBG("[CAP] OOM bei %zu -> harte Grenze auf %d gesenkt\n",
					 now_loaded, g_chunk_cap);
			}
			chunk_loop_break = "load_failed";
			break;
		}
	}
	#if WORLD_GENERATOR_DEBUG && defined(PLATFORM_PC)
	{
		static ptime_t last_generator_log;
		ptime_t now = time_get();
		bool pending = server_world_pending_chunk(&s->worlds[0], NULL, NULL);
		if((pending || !all_loaded || loaded_this_tick > 0)
		   && time_diff_ms(last_generator_log, now) >= 500) {
			int pending_progress = server_world_pending_progress(&s->worlds[0]);
			WORLD_GEN_LOG(
				"[WORLD_GEN] loaded=%d generated=%d total=%zu pending=%d progress=%d "
				"break=%s loop=%d budget=%d elapsed=%d vd=%d cap=%d all_loaded=%d "
				"finished=%d generating=%d limit=%d\n",
				loaded_this_tick, generated_this_tick,
				dict_server_chunks_size(s->worlds[0].chunks), pending ? 1 : 0,
				pending_progress, chunk_loop_break, load_i, chunk_budget_ms,
				(int)time_diff_ms(chunk_load_start, now), vd, g_chunk_cap,
				all_loaded ? 1 : 0, finished_loading ? 1 : 0,
				generating ? 1 : 0, load_per_tick);
			last_generator_log = now;
		}
	}
	#endif
	server_stats.chunks.stop = chunk_loop_break;
	server_stats.chunks.loaded
		= (int)dict_server_chunks_size(s->worlds[0].chunks);
	server_stats.chunks.cap = g_chunk_cap;
	server_stats.chunks.view_distance = vd;

	/* debug overlay: report current chunk generation progress */
	{
		int prog = server_world_pending_progress(&s->worlds[0]);
		if(prog >= 0) {
			w_coord_t pcx = 0, pcz = 0;
			server_world_pending_chunk(&s->worlds[0], &pcx, &pcz);
			server_stats.gen.active = true;
			server_stats.gen.percent = prog;
			server_stats.gen.chunk_x = (int)pcx;
			server_stats.gen.chunk_z = (int)pcz;
		} else {
			server_stats.gen.active = false;
			server_stats.gen.percent = 100;
		}
		server_stats.gen.built += (unsigned long)loaded_this_tick;

		static bool gen_rate_started = false;
		static ptime_t gen_rate_last;
		static unsigned long gen_rate_count = 0;
		ptime_t gen_rate_now = time_get();
		if(!gen_rate_started) {
			gen_rate_last = gen_rate_now;
			gen_rate_started = true;
		}
		if(!server_stats.gen.active && generated_this_tick == 0) {
			/* Do not include idle time in the next sample.  Keep the last
			 * completed rate on screen instead of letting it decay toward 0. */
			gen_rate_count = 0;
			gen_rate_last = gen_rate_now;
		} else {
			gen_rate_count += (unsigned long)generated_this_tick;
			int32_t gen_rate_ms = time_diff_ms(gen_rate_last, gen_rate_now);
			if(gen_rate_ms >= 1000 && gen_rate_count > 0) {
				float inst = (float)gen_rate_count * 1000.0f / (float)gen_rate_ms;
				if(server_stats.gen.chunks_per_sec <= 0.0f)
					server_stats.gen.chunks_per_sec = inst;
				else
					server_stats.gen.chunks_per_sec =
						server_stats.gen.chunks_per_sec * 0.75f + inst * 0.25f;
				gen_rate_count = 0;
				gen_rate_last = gen_rate_now;
				}
			}
		}
	}

	/* When is loading "done"?
	 *  - new world (find_spawn): only once the whole spawn area is generated
	 *    (all_loaded), so the player never starts in ungenerated terrain.
	 *  - existing world: as before -> as soon as a tick loads no more chunks
	 *    from disk (loaded_this_tick == 0). Missing chunks are generated later,
	 *    in-game, while walking. */
	bool load_done = s->find_spawn ? all_loaded : (loaded_this_tick == 0);

#ifdef SPLITSCREEN
	if(load_done && !finished_loading) {
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_TIME_SET,
			.payload.time_set = s->world_time,
		});

		for(int i = 0; i < num_players; i++) {
			struct server_player* player = s->players[i];
			if(player->finished_loading)
				continue;

			/* new world: drop the spawn onto real ground near the centre */
			if(s->find_spawn) {
				w_coord_t sx = (w_coord_t)floor(player->x);
				w_coord_t sz = (w_coord_t)floor(player->z);
				w_coord_t fx, fz;
				int fy;
				if(server_world_find_spawn(&s->worlds[0], sx, sz,
										   (vd > 1 ? vd - 1 : 1) * CHUNK_SIZE,
										   &fx, &fy, &fz)) {
					/* player Y is the eye position (feet + ~1.62) */
					player->x = fx + 0.5;
					player->y = (double)fy + 1.62;
					player->z = fz + 0.5;
					player->spawn_x = fx;
					player->spawn_y = fy + 2;
					player->spawn_z = fz;
				}
			}

			svout_rpc_send(&(struct client_rpc) {
				CRPC_PLAYER_ID(i)
				.type = CRPC_PLAYER_POS,
				.payload.player_pos.position = {player->x, player->y, player->z},
				.payload.player_pos.rotation = {player->rx, player->ry},
				.payload.player_pos.dimension = player->dimension,
				/* teleport=true damit Client player_dims und Entity-Welt
				 * korrekt auf die geladene Dimension setzt. */
				.payload.player_pos.teleport  = true,
			});

#ifdef SRPC_LOAD_WORLD_DEBUG
			CAVEX_DEBUG_PRINTF("[server_local] finished loading for player %d near %d,%d (loaded_chunks=%zu)\n",
				   i, (int)WCOORD_CHUNK_OFFSET(floor(player->x)),
				   (int)WCOORD_CHUNK_OFFSET(floor(player->z)), loaded_chunks);
#endif

			for(size_t k = 0; k < INVENTORY_SIZE; k++) {
				if(player->inventory.items[k].id > 0) {
					svout_rpc_send(&(struct client_rpc) {
						CRPC_PLAYER_ID(i)
						.type = CRPC_INVENTORY_SLOT,
						.payload.inventory_slot.window = WINDOWC_INVENTORY,
						.payload.inventory_slot.slot = k,
						.payload.inventory_slot.item
						= player->inventory.items[k],
					});
				}
			}

			player->finished_loading = true;
		}

		s->find_spawn = false;

		/* dedicated server: the anchor player is not a real player (no
		 * mobs chasing it, not shown to anyone); its position keeps the
		 * spawn area loaded */
		if(s->headless) {
			s->players[0]->active = false;
			s->players[0]->has_pos = false;
		}

		/* spawn area is loaded and the hotbars were sent -> start the game */
		svout_rpc_send(&(struct client_rpc) {
			CRPC_PLAYER_ID(0)
			.type = CRPC_GAMEMODE,
			.payload.gamemode.creative = s->players[0]->creative,
		});
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_SPAWN_POINT,
			.payload.spawn_point.x = s->players[0]->spawn_x,
			.payload.spawn_point.z = s->players[0]->spawn_z,
		});
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_WORLD_LOADED,
		});
	}
#else
	if(load_done && !s->player.finished_loading) {
		struct client_rpc pos;
		pos.type = CRPC_PLAYER_POS;
		if(s->find_spawn) {
			/* new world: drop the spawn onto real ground near the centre */
			w_coord_t sx = (w_coord_t)floor(s->player.x);
			w_coord_t sz = (w_coord_t)floor(s->player.z);
			w_coord_t fx, fz;
			int fy;
			if(server_world_find_spawn(&s->worlds[0], sx, sz,
									   (vd > 1 ? vd - 1 : 1) * CHUNK_SIZE, &fx,
									   &fy, &fz)) {
				/* player Y is the eye position (feet + ~1.62) */
				s->player.x = fx + 0.5;
				s->player.y = (double)fy + 1.62;
				s->player.z = fz + 0.5;
				s->player.spawn_x = fx;
				s->player.spawn_y = fy + 2;
				s->player.spawn_z = fz;
			}
			s->find_spawn = false;

			pos.payload.player_pos.position[0] = s->player.x;
			pos.payload.player_pos.position[1] = s->player.y;
			pos.payload.player_pos.position[2] = s->player.z;
			pos.payload.player_pos.rotation[0] = s->player.rx;
			pos.payload.player_pos.rotation[1] = s->player.ry;
			svout_rpc_send(&pos);
		} else if(level_archive_read_player(&s->level,
										   pos.payload.player_pos.position,
										   pos.payload.player_pos.rotation, NULL,
										   NULL)) {
			svout_rpc_send(&pos);
		}

		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_TIME_SET,
			.payload.time_set = s->world_time,
		});
#ifdef SRPC_LOAD_WORLD_DEBUG
		CAVEX_DEBUG_PRINTF("[server_local] no disk chunk candidate found near player %d,%d (loaded_chunks=%zu)\n",
			   (int)px, (int)pz, loaded_chunks);
#endif

		if(level_archive_read_inventory(&s->level, &s->player.inventory)) {
			for(size_t k = 0; k < INVENTORY_SIZE; k++) {
				if(s->player.inventory.items[k].id > 0) {
					svout_rpc_send(&(struct client_rpc) {
						.type = CRPC_INVENTORY_SLOT,
						.payload.inventory_slot.window = WINDOWC_INVENTORY,
						.payload.inventory_slot.slot = k,
						.payload.inventory_slot.item
						= s->player.inventory.items[k],
					});
				}
			}
		}

		s->player.finished_loading = true;

		/* spawn area is loaded and the hotbar was sent -> start the game */
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_SPAWN_POINT,
			.payload.spawn_point.x = s->player.spawn_x,
			.payload.spawn_point.z = s->player.spawn_z,
		});
		svout_rpc_send(&(struct client_rpc) {
			.type = CRPC_WORLD_LOADED,
		});
	}
#endif

#ifdef SPLITSCREEN


		for (int i = 0; i < s->players_cap; i++) {
			struct server_player* player = s->players[i];
			if(player->has_pos)
				server_local_food_tick(s, i, player);




		// check if player is underwater
		// server side X off by one?
		/* Welt von Spieler i (PWORLD), nicht die des aktiven Spielers (AWORLD),
		 * sonst werden Wasser/Lava/Leiter für Spieler in anderer Dimension
		 * im falschen Welt-Objekt geprüft. */
		struct block_data blk = {.type = BLOCK_AIR};
		server_world_get_block(PWORLD(s, i), player->x-1, player->y, player->z, &blk);
		bool in_water = (blk.type == BLOCK_WATER_STILL || blk.type == BLOCK_WATER_FLOW);
		bool in_lava = (blk.type == BLOCK_LAVA_STILL || blk.type == BLOCK_LAVA_FLOW)
			|| player->y <= WORLD_FALL_BOUNDARY_Y;
		int feet_y = (int)floor(player->y - 1.62);
		struct block_data blk_climb = {.type = BLOCK_AIR};
		struct block_data blk_climb2 = {.type = BLOCK_AIR};
		server_world_get_block(PWORLD(s, i), player->x, feet_y,     player->z, &blk_climb);
		server_world_get_block(PWORLD(s, i), player->x, feet_y + 1, player->z, &blk_climb2);
		bool on_climbable = (blk_climb.type  == BLOCK_LADDER || blk_climb.type  == BLOCK_VINE
		                  || blk_climb2.type == BLOCK_LADDER || blk_climb2.type == BLOCK_VINE);
		if(player->y != 0) {
			server_world_get_block(PWORLD(s, i), player->x-1, player->y-1, player->z, &blk);
			if(blk.type == BLOCK_LAVA_STILL || blk.type == BLOCK_LAVA_FLOW) in_lava = true;
		}

		// landing check first, before fall_distance gets reset
		bool falling = player->vel_y < -0.079f;
		if(player->old_vel_y < -0.079f && player->vel_y >= -0.079f) {
			struct block_data blk_below;
			server_world_get_block(PWORLD(s, i), player->x-1, player->y-1, player->z, &blk_below);
			bool landed_in_water = in_water
				|| blk_below.type == BLOCK_WATER_STILL
				|| blk_below.type == BLOCK_WATER_FLOW;
			int fall_blocks = (int)player->fall_distance;

#ifdef FALL_HEALTH_DEBUG
			if(i == 0) CAVEX_DEBUG_PRINTF("[LAND p%d] fall_dist=%.2f (%d blocks) water=%s -> damage=%d hearts\n",
				i, player->fall_distance, fall_blocks,
				landed_in_water ? "JA" : "nein",
				(fall_blocks >= 4 && !landed_in_water) ? fall_blocks-3 : 0);
#endif

			if(!landed_in_water && !player->creative && !player->flying) {
				if(fall_blocks >= 4) {
					server_local_sound(i, SOUND_EVENT_PCM, pcm_fall_big,
									   NULL, 1.0F);
					if(server_local_damage_enabled(s))
						server_local_set_player_health(s, i,
						    player->health-HEALTH_PER_HEART*(fall_blocks-3));
				} else if(fall_blocks >= 1) {
					server_local_sound(i, SOUND_EVENT_PCM, pcm_fall_small,
									   NULL, 1.0F);
				}
			}
			player->fall_distance = 0.0f;
		}

		// accumulate fall distance
		if(player->creative || player->flying || in_water || on_climbable) {
			player->fall_distance = 0.0f;
		} else if(falling) {
			player->fall_distance -= player->vel_y;
		} else {
			player->fall_distance = 0.0f;
		}

#ifdef FALL_HEALTH_DEBUG
		if(i == 0) CAVEX_DEBUG_PRINTF("[FALL p%d] pos=(%.2f,%.2f,%.2f) feet_y=%d blk=%d/%d vel_y=%.3f fall_dist=%.2f | falling=%s ladder=%s water=%s\n",
			i, player->x, player->y, player->z,
			feet_y, blk_climb.type, blk_climb2.type,
			player->vel_y, player->fall_distance,
			falling ? "JA" : "nein",
			on_climbable ? "JA" : "nein",
			in_water ? "JA" : "nein");
#endif

		if(in_lava) {
			// damage player in lava every 8 ticks
			if((player->oxygen & 7) == 0 && server_local_damage_enabled(s)) {
				server_local_set_player_health(s, i, player->health-HEALTH_PER_HEART*2);
			}
			player->oxygen--;
		} else if(in_water) {
			// damage drowning player every 32 ticks
			if(player->oxygen <= OXYGEN_THRESHOLD && (player->oxygen&31) == 0
			   && server_local_damage_enabled(s)) {
				server_local_set_player_health(s, i, player->health-HEALTH_PER_HEART);
			}
			player->oxygen--;
		} else player->oxygen = MAX_OXYGEN;

		/* Nether-Portal-Timer.
		 * NICHT während eines laufenden Teleports (portal_pending_active) zählen:
		 * dann sitzt der Spieler bereits auf dem Ziel-Portal-Block während die
		 * Chunks laden (Ladescreen), der Cooldown ist noch nicht gesetzt, und der
		 * Timer würde hochzählen und ihn sofort wieder zurück-teleportieren. */
		if(player->has_pos && player->finished_loading
		   && !player->portal_pending_active) {
			struct block_data blk_pt;
			int bpx = (int)floor(player->x);
			int bpy = (int)floor(player->y);
			int bpz = (int)floor(player->z);
			/* WICHTIG: die Welt von Spieler i verwenden (PWORLD), nicht die des
			 * aktiven Spielers (AWORLD) — sonst wird für Spieler im Nether im
			 * Overworld-Block gesucht und der Timer läuft nur zufällig. */
			if(server_world_get_block(PWORLD(s, i), bpx, bpy, bpz, &blk_pt)
			   && blk_pt.type == BLOCK_PORTAL) {
				/* Nach Teleport steht der Spieler im Ziel-Portal: erst wieder
				 * zählen, wenn er einmal draußen war (Cooldown). */
				if(!player->portal_cooldown) {
					player->portal_ticks++;
					server_local_send_portal_ticks(s, i);
#ifdef PORTAL_DEBUG
					/* Jede volle Sekunde (20 Ticks) hochzählen: 1,2,3,4 */
					if(player->portal_ticks % 20 == 0)
						CAVEX_DEBUG_PRINTF("[PORTAL] p%d teleport timer: %d/4 s\n",
						       i, player->portal_ticks / 20);
#endif
					if(player->portal_ticks >= 80) {
#ifdef PORTAL_DEBUG
						CAVEX_DEBUG_PRINTF("[PORTAL] p%d -> teleported!\n", i);
#endif
						server_local_switch_dimension(s, i);
						break;
					}
				}
			} else {
				player->portal_ticks = 0;
				player->portal_cooldown = false; /* draußen → Cooldown aufheben */
				server_local_send_portal_ticks(s, i);
			}
		}
	}
#else
	// check if player is underwater
	if(s->player.has_pos)
		server_local_food_tick(s, 0, &s->player);
	// server side X off by one?
	struct block_data blk = {.type = BLOCK_AIR};
	server_world_get_block(AWORLD(s), s->player.x-1, s->player.y, s->player.z, &blk);
	bool in_water = (blk.type == BLOCK_WATER_STILL || blk.type == BLOCK_WATER_FLOW);
	bool in_lava = (blk.type == BLOCK_LAVA_STILL || blk.type == BLOCK_LAVA_FLOW)
		|| s->player.y <= WORLD_FALL_BOUNDARY_Y;
	int feet_y = (int)floor(s->player.y - 1.62);
	struct block_data blk_climb = {.type = BLOCK_AIR};
	struct block_data blk_climb2 = {.type = BLOCK_AIR};
	server_world_get_block(AWORLD(s), s->player.x, feet_y,     s->player.z, &blk_climb);
	server_world_get_block(AWORLD(s), s->player.x, feet_y + 1, s->player.z, &blk_climb2);
	bool on_climbable = (blk_climb.type  == BLOCK_LADDER || blk_climb.type  == BLOCK_VINE
	                  || blk_climb2.type == BLOCK_LADDER || blk_climb2.type == BLOCK_VINE);
	if(s->player.y != 0) {
		server_world_get_block(AWORLD(s), s->player.x-1, s->player.y-1, s->player.z, &blk);
		if(blk.type == BLOCK_LAVA_STILL || blk.type == BLOCK_LAVA_FLOW) in_lava = true;
	}

	// landing check first, before fall_distance gets reset
	bool falling = s->player.vel_y < -0.079f;
	if(s->player.old_vel_y < -0.079f && s->player.vel_y >= -0.079f) {
		struct block_data blk_below;
		server_world_get_block(AWORLD(s), s->player.x-1, s->player.y-1, s->player.z, &blk_below);
		bool landed_in_water = in_water
			|| blk_below.type == BLOCK_WATER_STILL
			|| blk_below.type == BLOCK_WATER_FLOW;
		int fall_blocks = (int)s->player.fall_distance;

#ifdef FALL_HEALTH_DEBUG
		CAVEX_DEBUG_PRINTF("[LAND] fall_dist=%.2f (%d Bloecke) wasser=%s -> schaden=%d Herzen\n",
			s->player.fall_distance, fall_blocks,
			landed_in_water ? "JA" : "nein",
			(fall_blocks >= 4 && !landed_in_water) ? fall_blocks-3 : 0);
#endif

		if(!landed_in_water && !s->player.creative && !s->player.flying) {
			if(fall_blocks >= 4) {
				server_local_sound(0, SOUND_EVENT_PCM, pcm_fall_big, NULL, 1.0F);
				if(server_local_damage_enabled(s))
					server_local_set_player_health(s, 0,
					    s->player.health-HEALTH_PER_HEART*(fall_blocks-3));
			} else if(fall_blocks >= 1) {
				server_local_sound(0, SOUND_EVENT_PCM, pcm_fall_small, NULL,
								   1.0F);
			}
		}
		s->player.fall_distance = 0.0f;
	}

	// accumulate fall distance
	if(s->player.creative || s->player.flying || in_water || on_climbable) {
		s->player.fall_distance = 0.0f;
	} else if(falling) {
		s->player.fall_distance -= s->player.vel_y;
	} else {
		s->player.fall_distance = 0.0f;
	}

#ifdef FALL_HEALTH_DEBUG
	CAVEX_DEBUG_PRINTF("[FALL] pos=(%.2f,%.2f,%.2f) feet_y=%d blk=%d/%d vel_y=%.3f fall_dist=%.2f | falle=%s leiter=%s wasser=%s\n",
		s->player.x, s->player.y, s->player.z,
		feet_y, blk_climb.type, blk_climb2.type,
		s->player.vel_y, s->player.fall_distance,
		falling ? "JA" : "nein",
		on_climbable ? "JA" : "nein",
		in_water ? "JA" : "nein");
#endif

	if(in_lava) {
		// damage player in lava every 8 ticks
		if((s->player.oxygen & 7) == 0 && server_local_damage_enabled(s)) {
			server_local_set_player_health(s, 0, s->player.health-HEALTH_PER_HEART*2);
		}
		s->player.oxygen--;
	} else if(in_water) {
		// damage drowning player every 32 ticks
		if(s->player.oxygen <= OXYGEN_THRESHOLD && (s->player.oxygen&31) == 0
		   && server_local_damage_enabled(s)) {
			server_local_set_player_health(s, 0, s->player.health-HEALTH_PER_HEART);
		}
		s->player.oxygen--;
	} else s->player.oxygen = MAX_OXYGEN;
#endif

	/* Portal am Ziel platzieren, sobald der Chunk generiert ist (pro Spieler).
	 * Danach Spieler ins Portal setzen und nochmals bestehendes Portal suchen
	 * (könnte in Nachbar-Chunks kurz vorher generiert worden sein). */
#ifdef SPLITSCREEN
	if(s->world_initialized) {
		for(int _pi = 0; _pi < s->players_cap; _pi++) {
			struct server_player* _pp = s->players[_pi];
			if(!_pp->active || !_pp->portal_pending_active) continue;
			struct server_world* _pw = &s->worlds[WDIM_IDX(_pp->dimension)];

			/* Mindest-Anzeigedauer des Ladescreens (~1s bei 20 TPS), damit er
			 * auch bei bereits geladenen Ziel-Chunks sichtbar ist. */
			_pp->portal_pending_ticks++;
			if(_pp->portal_pending_ticks < 20)
				continue;

			/* Mindest-Umkreis um Zielposition geladen?
			 * 2-Chunk-Radius (5x5 = 25 Chunks) damit der Spieler
			 * nicht auf 1 isolierten Chunk erscheint. */
			{
				bool _ready = true;
				struct block_data _blk;
				for(int _dx = -2; _dx <= 2 && _ready; _dx++) {
					for(int _dz = -2; _dz <= 2 && _ready; _dz++) {
						int _cx = _pp->portal_pending_x + _dx * CHUNK_SIZE;
						int _cz = _pp->portal_pending_z + _dz * CHUNK_SIZE;
						if(!server_world_get_block(_pw, _cx, 64, _cz, &_blk))
							_ready = false;
					}
				}
				if(!_ready) continue;
			}

			/* Respawn-Pfad: kein Portal suchen/bauen, direkt zum Spawnpunkt. */
			if(_pp->portal_pending_respawn) {
				_pp->portal_pending_respawn = false;
#ifdef PORTAL_DEBUG
				CAVEX_DEBUG_PRINTF("[RESPAWN] p%d -> Spawnpunkt x=%.1f y=%.1f z=%.1f dim=OW\n",
				       _pi, _pp->x, _pp->y, _pp->z);
#endif
				goto portal_pending_send_pos;
			}

			/* Registry-Suche mit Validierung: kaputte Einträge löschen und
			 * erneut suchen bis ein gültiges Portal oder keines mehr gefunden
			 * wird. Verhindert das Reparieren von kaputten Portalen wenn
			 * noch andere in der Nähe existieren (z.B. N2 statt N1). */
			int search_radius = (_pp->dimension == WORLD_DIM_NETHER)
			                    ? PORTAL_SEARCH_RADIUS_NETHER
			                    : PORTAL_SEARCH_RADIUS_OVERWORLD;
			int found_x = 0, found_y = 0, found_z = 0;
			bool _reg = false;
			/* Maximal 32 Iterationen um stale Einträge aufzuräumen */
			for(int _iter = 0; _iter < 32; _iter++) {
				int _fx, _fy, _fz;
				if(!server_local_find_registered_portal(s,
				       _pp->portal_pending_x, _pp->portal_pending_z,
				       _pp->dimension, search_radius, &_fx, &_fy, &_fz))
					break; /* kein Portal in Registry */

				struct block_data _cv;
				bool _loaded = server_world_get_block(_pw, _fx, _fy, _fz, &_cv);
				if(_loaded && _cv.type == BLOCK_PORTAL) {
					/* Gültiges Portal gefunden */
#ifdef PORTAL_DEBUG
					CAVEX_DEBUG_PRINTF("[PORTAL] verify OK: Portal-Block bei x=%d y=%d z=%d "
					       "vorhanden -> ausgewählt\n", _fx, _fy, _fz);
#endif
					found_x = _fx; found_y = _fy; found_z = _fz;
					_reg = true;
					break;
				}
				if(_loaded) {
					/* Chunk geladen, aber KEIN Portal-Block → wirklich kaputt.
					 * NUR den exakten Registry-Eintrag löschen (nicht per Radius,
					 * sonst würden benachbarte gültige Portale mit entfernt). */
#ifdef PORTAL_DEBUG
					CAVEX_DEBUG_PRINTF("[PORTAL] verify KAPUTT: x=%d y=%d z=%d ist block=%d "
					       "(kein Portal) -> exakten Eintrag löschen, weitersuchen\n",
					       _fx, _fy, _fz, _cv.type);
#endif
					int _di = WDIM_IDX(_pp->dimension);
					for(int _k = 0; _k < MAX_PORTAL_ENTRIES; _k++) {
						if(s->portal_registry[_di][_k].valid
						   && s->portal_registry[_di][_k].x == _fx
						   && s->portal_registry[_di][_k].z == _fz) {
							s->portal_registry[_di][_k].valid = false;
							break;
						}
					}
				} else {
					/* Chunk (noch) nicht geladen → nicht löschen. Koordinaten
					 * trotzdem verwenden; Chunks streamen beim Ankommen nach. */
#ifdef PORTAL_DEBUG
					CAVEX_DEBUG_PRINTF("[PORTAL] verify WARTE: Chunk bei x=%d y=%d z=%d nicht "
					       "geladen -> Koordinaten trotzdem verwenden\n",
					       _fx, _fy, _fz);
#endif
					found_x = _fx; found_y = _fy; found_z = _fz;
					_reg = true;
					break;
				}
			}

			if(_reg) {
				/* Gültiges registriertes Portal gefunden */
#ifdef PORTAL_DEBUG
				CAVEX_DEBUG_PRINTF("[PORTAL] ENTSCHEIDUNG p%d: benutze bestehendes Portal "
				       "x=%d y=%d z=%d\n", _pi, found_x, found_y, found_z);
#endif
				_pp->x = found_x + 0.5;
				_pp->y = found_y + 1.62;
				_pp->z = found_z + 0.5;
			} else {
				/* Kein bekanntes Portal: neues bauen */
#ifdef PORTAL_DEBUG
				CAVEX_DEBUG_PRINTF("[PORTAL] ENTSCHEIDUNG p%d: baue NEUES Portal bei "
				       "x=%d z=%d\n", _pi,
				       _pp->portal_pending_x, _pp->portal_pending_z);
#endif
				uint8_t _old_pid = s->active_player_id;
				s->active_player_id = (uint8_t)_pi;
				int _dest_x = _pp->portal_pending_x;
				int _dest_z = _pp->portal_pending_z;
				int portal_y = server_local_place_destination_portal(
				    s, &_dest_x, &_dest_z, _pp->dimension);
				s->active_player_id = _old_pid;

				_pp->x = _dest_x + 0.5;
				_pp->y = portal_y + 1.62;
				_pp->z = _dest_z + 0.5;
#ifdef PORTAL_DEBUG
				CAVEX_DEBUG_PRINTF("[PORTAL] neues Portal gebaut, Spieler bei "
				       "x=%.1f y=%.1f z=%.1f\n", _pp->x, _pp->y, _pp->z);
#endif
			}

			/* Portal steht / Respawn bereit → jetzt wirklich teleportieren.
			 * teleport=true damit Client Dimension wechselt und Ladescreen
			 * (portal_loading) beendet. */
			portal_pending_send_pos:
			svout_rpc_send(&(struct client_rpc) {
				CRPC_PLAYER_ID(_pi)
				.type = CRPC_PLAYER_POS,
				.payload.player_pos.position = {_pp->x, _pp->y, _pp->z},
				.payload.player_pos.rotation  = {_pp->rx, _pp->ry},
				.payload.player_pos.dimension = _pp->dimension,
				.payload.player_pos.teleport  = true,
			});

			_pp->portal_pending_active = false;
			_pp->portal_ticks = 0;
			/* Spieler steht jetzt im Ziel-Portal → Cooldown setzen, damit er
			 * nicht sofort wieder zurück-teleportiert wird. */
			_pp->portal_cooldown = true;
		}
	}

	/* Nether-Chunk-Loading: einfache Schleife für Spieler im Nether */
	if(s->world_initialized && s->worlds[1].initialized) {
		for(int _pi = 0; _pi < s->players_cap; _pi++) {
			struct server_player* _np = s->players[_pi];
			if(!_np->active || !_np->has_pos
			   || _np->dimension != WORLD_DIM_NETHER) continue;
			w_coord_t ncx = WCOORD_CHUNK_OFFSET(floor(_np->x));
			w_coord_t ncz = WCOORD_CHUNK_OFFSET(floor(_np->z));
			int nvd = g_effective_view_distance;
			/* Portal-Pending: Mindestradius 2 damit die 5x5-Chunk-Prüfung erfüllt
			 * werden kann (braucht Offset ±2 = 5 Chunks pro Achse). */
			if(_np->portal_pending_active && nvd < 2)
				nvd = 2;
			/* Nächsten fehlenden Chunk im Nether finden und laden */
			w_coord_t best_x = 0, best_z = 0, best_d = 0;
			bool n_found = false;
			if(server_world_pending_chunk(&s->worlds[1], &best_x, &best_z))
				n_found = true;
			if(!n_found) {
				for(w_coord_t nz = ncz - nvd; nz <= ncz + nvd; nz++) {
					for(w_coord_t nx = ncx - nvd; nx <= ncx + nvd; nx++) {
						w_coord_t nd = CHUNK_DIST2(ncx, nx, ncz, nz);
						if(nd > (w_coord_t)(nvd * nvd)) continue;
						if(!server_world_is_chunk_loaded(&s->worlds[1], nx, nz)
						   && (!n_found || nd < best_d)) {
							best_d = nd; best_x = nx; best_z = nz;
							n_found = true;
						}
					}
				}
			}
			if(n_found) {
				/* Transfer-Puffer ZUERST holen. Nur wenn einer frei ist, den
				 * Chunk server-seitig laden UND senden — sonst bliebe der Chunk
				 * server-seitig als "geladen" markiert (is_chunk_loaded=true),
				 * würde aber nie an den Client gesendet und nie erneut versucht
				 * → im Nether fehlender Chunk bis zum Welt-Reload. */
				uint8_t* nb = clin_chunk_buf_take();
				if(nb) {
					struct server_chunk* nsc;
					if(server_world_load_chunk(&s->worlds[1], best_x, best_z, &nsc)) {
						size_t nsz = CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT;
						memcpy(nb,            nsc->ids,           nsz);
						memcpy(nb+nsz,        nsc->metadata,      nsz/2);
						memcpy(nb+nsz+nsz/2,  nsc->lighting_sky,  nsz/2);
						memcpy(nb+nsz+nsz,    nsc->lighting_torch, nsz/2);
						svout_rpc_send(&(struct client_rpc) {
							.type = CRPC_CHUNK,
							.payload.chunk.x = best_x * CHUNK_SIZE,
							.payload.chunk.y = 0,
							.payload.chunk.z = best_z * CHUNK_SIZE,
							.payload.chunk.sx = CHUNK_SIZE,
							.payload.chunk.sy = WORLD_HEIGHT,
							.payload.chunk.sz = CHUNK_SIZE,
							.payload.chunk.ids = nb,
							.payload.chunk.metadata = nb + nsz,
							.payload.chunk.lighting_sky = nb + nsz + nsz/2,
							.payload.chunk.lighting_torch = nb + nsz + nsz,
							.payload.chunk.dimension = WORLD_DIM_NETHER,
						});
					} else {
						/* Laden fehlgeschlagen/noch nicht fertig → Puffer zurück */
						clin_chunk_buf_return(nb);
					}
				}
				/* Nether-Eviction: zu weit entfernte Chunks entladen */
				static w_coord_t nevict_x[MAX_CHUNKS], nevict_z[MAX_CHUNKS];
				int nevict_count = 0;
				dict_server_chunks_it_t nit;
				dict_server_chunks_it(nit, s->worlds[1].chunks);
				while(!dict_server_chunks_end_p(nit) && nevict_count < 8) {
					int64_t nid = dict_server_chunks_ref(nit)->key;
					w_coord_t ucx = S_CHUNK_X(nid), ucz = S_CHUNK_Z(nid);
					if(CHUNK_DIST2(ncx, ucx, ncz, ucz) > (w_coord_t)(nvd * nvd)) {
						nevict_x[nevict_count] = ucx;
						nevict_z[nevict_count] = ucz;
						nevict_count++;
					}
					dict_server_chunks_next(nit);
				}
				for(int _ei = 0; _ei < nevict_count; _ei++) {
					server_world_save_chunk(&s->worlds[1], true,
					                        nevict_x[_ei], nevict_z[_ei]);
					svout_rpc_send(&(struct client_rpc) {
						.type = CRPC_UNLOAD_CHUNK,
						.payload.unload_chunk.x = nevict_x[_ei],
						.payload.unload_chunk.z = nevict_z[_ei],
						.payload.unload_chunk.dimension = WORLD_DIM_NETHER,
					});
				}
				break; /* 1 Chunk pro Tick: erst hier abbrechen wenn was geladen */
			}
			/* n_found=false: für diesen Spieler nichts zu laden → nächsten prüfen */
		}
	}
#endif
}

static void* server_local_thread(void* user) {
	struct server_local* s = user;
	ptime_t last_start = time_get();
	server_stats.tps = 20.0f; /* sensible initial reading */
	while(1) {
		ptime_t tick_start = time_get();

		/* effective tick period incl. sleep -> real ticks/second. Lightly
		 * smoothed so the debug number is readable. A value clearly below 20
		 * means the server thread can't keep up and the game runs slow. */
		int32_t period_ms = time_diff_ms(last_start, tick_start);
		last_start = tick_start;
		if(period_ms > 0) {
			float inst_tps = 1000.0f / (float)period_ms;
			server_stats.tps
				= server_stats.tps * 0.9f + inst_tps * 0.1f;
		}

		server_local_update(s);
		if(s->world_initialized && s->remote_count > 0)
			server_local_replicate(s);
		else
			server_stats.remote_chunks_in_flight = 0;
		if(s->world_initialized)
			server_local_sync_players(s);

		/* console snapshot of the player list (dedicated server) */
		static unsigned list_ticks = 0;
		if(++list_ticks >= 20) {
			list_ticks = 0;
			char list[sizeof(server_stats.player_list)];
			size_t len = 0;
			int count = 0;
			list[0] = 0;
			for(int i = 0; i < s->players_cap; i++) {
				struct server_player* lp = s->players[i];
				if(!lp->active || !lp->has_pos)
					continue;
				int n = snprintf(list + len, sizeof(list) - len, "%s%s",
								 count ? ", " : "",
								 lp->name[0] ? lp->name : "Player");
				if(n > 0 && len + (size_t)n < sizeof(list))
					len += (size_t)n;
				count++;
			}
			memcpy(server_stats.player_list, list, sizeof(list));
			server_stats.player_count = count;
			server_stats.world_ready
				= s->world_initialized && s->players[0]->finished_loading;
		}
		/* chests of deleted players, once their area is loaded */
		static unsigned chest_ticks = 0;
		if(s->world_initialized && s->pending_chest_count > 0
		   && ++chest_ticks >= 20) {
			chest_ticks = 0;
			server_local_place_pending_chests(s);
		}

		/* autosave remote players once a minute (crash / power loss) */
		static unsigned save_ticks = 0;
		if(s->world_initialized && s->remote_count > 0
		   && ++save_ticks >= 1200) {
			save_ticks = 0;
			for(int i = SVOUT_LOCAL_SLOTS; i < s->players_cap; i++) {
				struct server_player* rp = s->players[i];
				if(rp->active && rp->remote && rp->finished_loading)
					player_save_store(string_get_cstr(s->level_name),
									  rp->save_key, rp);
			}
		}

		/* pure work time of one tick (world tick + fluids + chunk gen). If this
		 * exceeds 50ms the 20 TPS target can't be met -> water/mobs slow down. */
		server_stats.tick_ms
			= (float)time_diff_ms(tick_start, time_get());

		if(s->loading) {
			/* loading screen: no game logic to pace, tick back-to-back */
			thread_msleep(1);
		} else {
			/* keep a steady ~50ms game tick, but only sleep the part of it that
			 * was NOT already spent generating chunks -> the formerly idle time
			 * is used for generation without slowing the game tick. */
			int sleep_ms = 50 - (int)time_diff_ms(tick_start, time_get());
			thread_msleep(sleep_ms < 1 ? 1 : sleep_ms);
		}
	}
	return NULL;
}

static void server_player_init(struct server_local* s, struct server_player* p) {
	memset(p, 0, sizeof(*p));
	p->has_pos = false;
	p->finished_loading = false;
	p->dimension = WORLD_DIM_OVERWORLD;
	p->rx = 0.0f;
	p->ry = 0.0f;
	p->x = 0.0;
	p->y = 0.0;
	p->z = 0.0;
	p->vel_y = 0.0f;
	p->old_vel_y = 0.0f;
	p->fall_distance = 0.0f;
	p->oxygen = MAX_OXYGEN;
	p->health = MAX_PLAYER_HEALTH;
	p->food = MAX_PLAYER_FOOD;
	p->saturation = MAX_PLAYER_FOOD;
	p->exhaustion = 0.0F;
	p->food_tick = 0;
	p->sprinting = false;
	p->portal_ticks = 0;
	p->portal_pending_active = false;
	p->portal_pending_x = 0;
	p->portal_pending_z = 0;
	p->portal_pending_respawn = false;
	p->portal_cooldown = false;
	p->spawn_x = 0;
	p->spawn_y = 80;
	p->spawn_z = 0;
	memset(p->ender_chest_items, 0,
		   sizeof(p->ender_chest_items));

	inventory_create(&p->inventory, &inventory_logic_player, s,
					 INVENTORY_SIZE, 0, 0, 0);
	p->active_inventory = &p->inventory;
	p->portal_ticks_sent = 0;
}

void server_local_set_local_players(struct server_local* s, int n) {
	if(n < 1)
		n = 1;
	if(n > SERVER_INITIAL_PLAYER_SLOTS)
		n = SERVER_INITIAL_PLAYER_SLOTS;
	server_local_ensure_players(s, SERVER_INITIAL_PLAYER_SLOTS);
	s->num_players = n;
	for(int i = 0; i < SERVER_INITIAL_PLAYER_SLOTS; i++)
		s->players[i]->active = i < n;
}

void server_local_ensure_players(struct server_local* s, int n) {
	assert(s);
	if(n <= s->players_cap)
		return;

	struct server_player** table
		= realloc(s->players, sizeof(*table) * (size_t)n);
	assert(table);
	s->players = table;
	for(int i = s->players_cap; i < n; i++) {
		s->players[i] = malloc(sizeof(struct server_player));
		assert(s->players[i]);
		server_player_init(s, s->players[i]);
	}
	s->players_cap = n;
}

void server_local_create(struct server_local* s) {
	assert(s);
	memset(&s->worlds[0], 0, sizeof(s->worlds[0]));
	memset(&s->worlds[1], 0, sizeof(s->worlds[1]));
	rand_gen_seed(&s->rand_src);
	s->paused = false;
	s->world_time = 0;
	s->active_player_id = 0;
	s->num_players = 1;
	s->headless = create_headless;
	s->remote_clients = NULL;
	s->remote_count = 0;
	s->remote_cap = 0;
	s->debug_no_damage = false;
	s->chunk_build_per_tick = 1000;
	s->chunk_build_budget_ms = 40;
	s->world_initialized = false;
	s->loading = false;
	s->find_spawn = false;
	s->last_tick = time_get();
	s->fluid_change_count = 0;
	s->fluid_sched_count = 0;
	memset(s->fluid_hash, 0, sizeof(s->fluid_hash));

	string_init(s->level_name);

	dict_entity_init(s->entities);
	memset(s->chest_pos, -1, MAX_CHESTS * 3 * sizeof(int));
	memset(s->dispenser_pos, -1, MAX_DISPENSERS * 3 * sizeof(int));
	memset(s->dispenser_items, 0, sizeof(s->dispenser_items));
	memset(s->dispenser_powered, 0, sizeof(s->dispenser_powered));
	memset(s->buttons, -1, sizeof(s->buttons));
	memset(s->repeaters, -1, sizeof(s->repeaters));
	memset(s->noteblocks, -1, sizeof(s->noteblocks));
	memset(s->redstone_openables, -1, sizeof(s->redstone_openables));
	memset(s->sign_pos, -1, MAX_SIGNS * 3 * sizeof(int));
	memset(s->brewing_stands, 0, sizeof(s->brewing_stands));
	memset(s->enchanting_tables, 0, sizeof(s->enchanting_tables));
	for(int i = 0; i < MAX_BREWING_STANDS; i++) {
		s->brewing_stands[i].pos.x = -1;
		s->brewing_stands[i].pos.y = -1;
		s->brewing_stands[i].pos.z = -1;
		s->brewing_stands[i].brew_time = 0;
		s->brewing_stands[i].brew_total = 0;
	}
	for(int i = 0; i < MAX_ENCHANTING_TABLES; i++) {
		s->enchanting_tables[i].pos.x = -1;
		s->enchanting_tables[i].pos.y = -1;
		s->enchanting_tables[i].pos.z = -1;
	}

#ifdef SPLITSCREEN
	s->players = NULL;
	s->players_cap = 0;
	server_local_ensure_players(s, SERVER_INITIAL_PLAYER_SLOTS);
	server_local_set_local_players(s, 1);
#endif
	interest_server = s;
	svout_set_fanout(server_local_fanout);

	struct thread t;
	/* Großer Stack (128 KB): der Server-Tick hat die tiefste Aufrufkette
	 * (Weltgenerierung, RPC-Dispatch, Block-Drops mit VLA). Der libogc-Default
	 * ist zu klein und lief bei intensiver Nutzung in einen Stack-Overflow. */
	thread_create_stack(&t, server_local_thread, s, 8, 128 * 1024);
}
