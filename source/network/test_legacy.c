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

/* Tests of taking over the player data of release worlds.
 *   test_legacy [template level.dat]   (default: ../saves/world/level.dat) */

/* built only as the test_legacy program (the Wii build takes every .c file
 * of this directory) */
#ifdef LEGACY_TESTING

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "legacy_players.h"
#include "level_archive.h"
#include "player_save.h"
#include "server_local.h"

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                                                       \
	do {                                                                       \
		checks++;                                                              \
		if(!(cond)) {                                                          \
			failures++;                                                        \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
			printf(__VA_ARGS__);                                               \
			printf("\n");                                                      \
		}                                                                      \
	} while(0)

static const char* template_path = "../saves/world/level.dat";
static char world[64];

static bool copy_file(const char* from, const char* to) {
	FILE* in = fopen(from, "rb");
	FILE* out = in ? fopen(to, "wb") : NULL;
	bool ok = in && out;
	char buf[4096];
	size_t n;
	while(ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	if(in)
		fclose(in);
	if(out)
		fclose(out);
	return ok;
}

static bool exists(const char* path) {
	struct stat st;
	return stat(path, &st) == 0;
}

/* a release world: player 1 at (10, 70, 20) with 5 of item 1 in the first
 * hotbar slot (slot 0 is the crafting output, which level.dat does not keep),
 * player 2 at (-3, 65, 8) with 7 of item 4 in slot 2 */
static void make_release_world(bool with_player2) {
	snprintf(world, sizeof(world), "test_legacy_XXXXXX");
	if(!mkdtemp(world)) {
		printf("cannot create a temp dir\n");
		exit(1);
	}
	char path[256];
	snprintf(path, sizeof(path), "%s/level.dat", world);
	CHECK(copy_file(template_path, path), "template %s", template_path);

	string_t name;
	string_init_set_str(name, world);
	struct level_archive la;
	CHECK(level_archive_create(&la, name), "open level.dat");
	struct item_data items[INVENTORY_SIZE];
	memset(items, 0, sizeof(items));
	items[INVENTORY_SLOT_HOTBAR]
		= (struct item_data) {.id = 1, .durability = 0, .count = 5};
	struct inventory inv = {.items = items, .capacity = INVENTORY_SIZE};
	level_archive_write_player(&la, (vec3) {10.0F, 70.0F, 20.0F},
							   (vec2) {0.0F, 0.0F}, NULL, WORLD_DIM_OVERWORLD);
	level_archive_write_inventory(&la, &inv);
	level_archive_destroy(&la); /* writes the file */
	string_clear(name);

	if(with_player2) {
		struct legacy_player2 p2;
		memset(&p2, 0, sizeof(p2));
		p2.magic = LEGACY_PLAYER2_MAGIC;
		p2.version = LEGACY_PLAYER2_VERSION;
		p2.x = -3.0;
		p2.y = 65.0;
		p2.z = 8.0;
		p2.health = 100;
		p2.has_pos = true;
		p2.items[2] = (struct item_data) {.id = 4, .durability = 0, .count = 7};
		snprintf(path, sizeof(path), "%s/player2.dat", world);
		FILE* f = fopen(path, "wb");
		if(f) {
			fwrite(&p2, sizeof(p2), 1, f);
			fclose(f);
		}
	}
}

static void remove_world(void) {
	char cmd[128];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", world);
	if(system(cmd) != 0)
		printf("could not remove %s\n", world);
}

/* load a per-player save into a fresh player */
static bool load_save(const char* key, struct server_player* p,
					  struct item_data* items) {
	memset(p, 0, sizeof(*p));
	memset(items, 0, sizeof(struct item_data) * INVENTORY_SIZE);
	p->inventory.items = items;
	p->inventory.capacity = INVENTORY_SIZE;
	return player_save_load(world, key, p);
}

static void test_detects_release_world(void) {
	make_release_world(true);
	bool present[LEGACY_SOURCES];
	CHECK(legacy_players_pending(world, present) && present[LEGACY_PLAYER1]
			  && present[LEGACY_PLAYER2],
		  "detects player 1 and player 2");
	remove_world();
}

static void test_assign_both(void) {
	make_release_world(true);
	const char* keys[LEGACY_SOURCES] = {"p_aaaaaaaaaaaaaaa1",
										"p_aaaaaaaaaaaaaaa2"};
	CHECK(legacy_players_assign(world, keys), "assign both");

	static struct server_player p;
	struct item_data items[INVENTORY_SIZE];
	CHECK(load_save(keys[0], &p, items) && p.x > 9.9 && p.x < 10.1
			  && p.y > 69.9 && p.z > 19.9 && items[INVENTORY_SLOT_HOTBAR].id == 1
			  && items[INVENTORY_SLOT_HOTBAR].count == 5,
		  "player 1 has its position and inventory");
	CHECK(load_save(keys[1], &p, items) && p.x < -2.9 && p.x > -3.1
			  && items[2].id == 4 && items[2].count == 7,
		  "player 2 has its position and inventory");
	bool present[LEGACY_SOURCES];
	CHECK(!legacy_players_pending(world, present), "migrated");
	remove_world();
}

static void test_leave_one_unassigned(void) {
	make_release_world(true);
	const char* keys[LEGACY_SOURCES] = {"p_aaaaaaaaaaaaaaa1", ""};
	CHECK(legacy_players_assign(world, keys), "assign player 1 only");
	bool present[LEGACY_SOURCES];
	CHECK(legacy_players_pending(world, present) && !present[LEGACY_PLAYER1]
			  && present[LEGACY_PLAYER2],
		  "player 2 is still waiting, player 1 is done");
	remove_world();
}

static void test_no_overwrite(void) {
	make_release_world(false);
	const char* keys[LEGACY_SOURCES] = {"p_aaaaaaaaaaaaaaa1", ""};
	char path[256];
	snprintf(path, sizeof(path), "%s/players", world);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/players/p_aaaaaaaaaaaaaaa1.dat", world);
	FILE* f = fopen(path, "wb");
	if(f) {
		fputs("mine", f);
		fclose(f);
	}
	CHECK(!legacy_players_assign(world, keys), "refuses to overwrite");
	f = fopen(path, "rb");
	char buf[8] = "";
	if(f) {
		if(!fgets(buf, sizeof(buf), f))
			buf[0] = 0;
		fclose(f);
	}
	CHECK(!strcmp(buf, "mine"), "the existing save is untouched");
	snprintf(path, sizeof(path), "%s/players/.migrated", world);
	CHECK(!exists(path), "not marked as migrated");
	remove_world();
}

static void test_world_without_old_data(void) {
	snprintf(world, sizeof(world), "test_legacy_XXXXXX");
	if(!mkdtemp(world))
		return;
	bool present[LEGACY_SOURCES];
	CHECK(!legacy_players_pending(world, present) && !present[LEGACY_PLAYER1]
			  && !present[LEGACY_PLAYER2],
		  "a world without level.dat player or player2.dat has nothing");
	remove_world();
}

/* a world made by this version has a Player in level.dat too: it must not
 * look like a release world */
static void test_new_world_not_legacy(void) {
	make_release_world(false);
	legacy_players_mark_new(world);
	bool present[LEGACY_SOURCES];
	CHECK(!legacy_players_pending(world, present),
		  "a new world is no release world");
	CHECK(legacy_players_level_dat_free(world),
		  "and its level.dat player may be written");
	remove_world();
}

/* the release's player 1 in level.dat is not overwritten before it was
 * taken over */
static void test_level_dat_kept_until_taken(void) {
	make_release_world(true);
	CHECK(!legacy_players_level_dat_free(world),
		  "release world: level.dat player is kept");
	const char* keys[LEGACY_SOURCES] = {"", "p_aaaaaaaaaaaaaaa2"};
	legacy_players_assign(world, keys);
	CHECK(!legacy_players_level_dat_free(world),
		  "still kept while player 1 is unassigned");
	const char* keys1[LEGACY_SOURCES] = {"p_aaaaaaaaaaaaaaa1", ""};
	legacy_players_assign(world, keys1);
	CHECK(legacy_players_level_dat_free(world),
		  "free once player 1 is taken over");
	remove_world();
}

int main(int argc, char** argv) {
	if(argc > 1)
		template_path = argv[1];
	test_detects_release_world();
	test_assign_both();
	test_leave_one_unassigned();
	test_no_overwrite();
	test_world_without_old_data();
	test_new_world_not_legacy();
	test_level_dat_kept_until_taken();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}

#endif /* LEGACY_TESTING */
