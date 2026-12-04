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

/* Tests of cleaning up the saves of deleted players in a world. */

/* built only as the test_deleted program (the Wii build takes every .c
 * file of this directory) */
#ifdef DELETED_TESTING

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "deleted_players.h"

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

static void test_decide(void) {
	struct lobby_deleted hit = {.id = "aaaaaaaaaaaaaaa1",
								.account = "1111111111111111"};
	CHECK(deleted_players_decide(true, false, &hit, true) == DELETED_KEEP,
		  "a player living here wins over a tombstone");
	CHECK(deleted_players_decide(true, true, NULL, false) == DELETED_KEEP,
		  "and over a local tombstone");
	CHECK(deleted_players_decide(false, true, NULL, false) == DELETED_CHEST,
		  "deleted local player: chest");
	CHECK(deleted_players_decide(false, false, &hit, true) == DELETED_CHEST,
		  "deleted player of a linked account: chest");
	CHECK(deleted_players_decide(false, false, &hit, false)
			  == DELETED_DROP_FILE,
		  "someone else's deleted player: the save goes, no chest");
	CHECK(deleted_players_decide(false, false, NULL, false) == DELETED_KEEP,
		  "a friend who is just not known here stays");
}

static char world[64];

static void touch(const char* name) {
	char path[256];
	snprintf(path, sizeof(path), "%s/players/%s", world, name);
	FILE* f = fopen(path, "wb");
	if(f) {
		fputs("x", f);
		fclose(f);
	}
}

static bool exists(const char* name) {
	char path[256];
	snprintf(path, sizeof(path), "%s/players/%s", world, name);
	struct stat st;
	return stat(path, &st) == 0;
}

static int count_lines(const char* name, const char* text) {
	char path[256];
	snprintf(path, sizeof(path), "%s/players/%s", world, name);
	FILE* f = fopen(path, "rb");
	int n = 0;
	char line[64];
	while(f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if(!strcmp(line, text))
			n++;
	}
	if(f)
		fclose(f);
	return n;
}

static void test_scan_and_apply(void) {
	snprintf(world, sizeof(world), "test_deleted_XXXXXX");
	if(!mkdtemp(world))
		return;
	char path[256];
	snprintf(path, sizeof(path), "%s/players", world);
	mkdir(path, 0755);
	touch("p_aaaaaaaaaaaaaaa1.dat");
	touch("p_aaaaaaaaaaaaaaa2.dat");
	touch("p_aaaaaaaaaaaaaaa3.dat");
	touch("Steve.dat");             /* an old name-keyed save: not ours */
	touch("p_short.dat");           /* not an id */
	touch(".migrated");

	char ids[8][LOBBY_ID_LEN + 1];
	int n = deleted_players_scan(world, ids, 8);
	CHECK(n == 3, "three player saves (%d)", n);

	const char apply_ids[3][LOBBY_ID_LEN + 1]
		= {"aaaaaaaaaaaaaaa1", "aaaaaaaaaaaaaaa2", "aaaaaaaaaaaaaaa3"};
	enum deleted_action actions[3]
		= {DELETED_CHEST, DELETED_DROP_FILE, DELETED_KEEP};
	CHECK(deleted_players_apply(world, 3, apply_ids, actions), "apply");
	CHECK(exists("p_aaaaaaaaaaaaaaa1.dat"),
		  "a chest player's save stays for the world server");
	CHECK(count_lines(DELETED_PENDING_FILE, "p_aaaaaaaaaaaaaaa1") == 1,
		  "its key is in the pending file");
	CHECK(!exists("p_aaaaaaaaaaaaaaa2.dat"), "a dropped save is gone");
	CHECK(exists("p_aaaaaaaaaaaaaaa3.dat"), "a kept save stays");
	CHECK(count_lines(DELETED_PENDING_FILE, "p_aaaaaaaaaaaaaaa3") == 0,
		  "and is not pending");

	deleted_players_apply(world, 3, apply_ids, actions);
	CHECK(count_lines(DELETED_PENDING_FILE, "p_aaaaaaaaaaaaaaa1") == 1,
		  "applying twice does not add the chest twice");

	char cmd[128];
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", world);
	if(system(cmd) != 0)
		printf("could not remove %s\n", world);
}

/* what goes into the chest: the inventory without the crafting output (a
 * preview, not an item) plus the item held on the cursor */
static void test_chest_items(void) {
	struct item_data inv[INVENTORY_SIZE];
	memset(inv, 0, sizeof(inv));
	inv[INVENTORY_SLOT_OUTPUT] = (struct item_data) {.id = 58, .count = 1};
	inv[INVENTORY_SLOT_CRAFTING] = (struct item_data) {.id = 5, .count = 4};
	inv[INVENTORY_SLOT_HOTBAR] = (struct item_data) {.id = 3, .count = 10};
	struct item_data picked = {.id = 4, .count = 2};
	struct item_data out[MAX_CHEST_ITEMS];
	int n = deleted_players_chest_items(inv, picked, out, MAX_CHEST_ITEMS);
	bool output = false, crafting = false, hotbar = false, cursor = false;
	for(int i = 0; i < n; i++) {
		output = output || out[i].id == 58;
		crafting = crafting || (out[i].id == 5 && out[i].count == 4);
		hotbar = hotbar || (out[i].id == 3 && out[i].count == 10);
		cursor = cursor || (out[i].id == 4 && out[i].count == 2);
	}
	CHECK(n == 3, "three stacks (%d)", n);
	CHECK(!output, "the crafting output is no item");
	CHECK(crafting && hotbar, "crafting grid and hotbar items go in");
	CHECK(cursor, "the item on the cursor goes in");
}

int main(void) {
	test_decide();
	test_scan_and_apply();
	test_chest_items();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}

#endif /* DELETED_TESTING */
