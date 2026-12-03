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

/* Tests of the console's player list: defaults, local players, tombstones,
 * reconciling with the account list from the lobby, and re-keying saves. */

/* built only as the test_players program (the Wii build takes every .c
 * file of this directory) */
#ifdef PLAYERS_TESTING

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../parson/parson.h"
#include "../platform/device_id.h"
#include "players.h"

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

/* the game takes this from the platform layer; the test needs no more than
 * different bytes on every call */
void platform_random_bytes(uint8_t* out, size_t len) {
	for(size_t i = 0; i < len; i++)
		out[i] = (uint8_t)rand();
}

static JSON_Value* config;
static int saves = 0;

static void count_save(void) {
	saves++;
}

static void fresh(void) {
	json_value_free(config);
	config = json_value_init_object();
	static struct lobby_accounts none;
	players_init(json_object(config), count_save, &none);
}

static bool is_hex_id(const char* id) {
	if(strlen(id) != LOBBY_ID_LEN)
		return false;
	for(const char* c = id; *c; c++)
		if(!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f')))
			return false;
	return true;
}

/* an account list with one account and the given players */
static void make_accounts(struct lobby_accounts* a, const char* acc_id,
						  const char* acc_name, int n, const char* ids[],
						  const char* names[]) {
	memset(a, 0, sizeof(*a));
	a->count = 1;
	snprintf(a->entries[0].id, sizeof(a->entries[0].id), "%s", acc_id);
	snprintf(a->entries[0].name, sizeof(a->entries[0].name), "%s", acc_name);
	a->entries[0].player_count = (uint8_t)n;
	for(int i = 0; i < n; i++) {
		snprintf(a->entries[0].players[i].id,
				 sizeof(a->entries[0].players[i].id), "%s", ids[i]);
		snprintf(a->entries[0].players[i].name,
				 sizeof(a->entries[0].players[i].name), "%s", names[i]);
	}
}

static void test_defaults(void) {
	fresh();
	players_ensure_defaults();
	CHECK(players_count() == 2, "two default players (%d)", players_count());
	const struct player_entry* a = players_get(0);
	const struct player_entry* b = players_get(1);
	CHECK(a && b && !strcmp(a->name, "Player1") && !strcmp(b->name, "Player2"),
		  "named Player1 and Player2");
	CHECK(a && b && a->kind == PLAYER_LOCAL && is_hex_id(a->id)
			  && is_hex_id(b->id) && strcmp(a->id, b->id),
		  "local, with two different ids");
	players_ensure_defaults();
	CHECK(players_count() == 2, "defaults only when there are no players");

	/* the list survives in the config */
	static struct lobby_accounts none;
	players_init(json_object(config), count_save, &none);
	CHECK(players_count() == 2 && players_find(a->id),
		  "local players are kept in the config");
}

static void test_local_names(void) {
	fresh();
	players_ensure_defaults();
	char id[LOBBY_ID_LEN + 1];
	CHECK(!players_create_local("player1", id),
		  "local names are unique (any case)");
	CHECK(!players_create_local("12345678901234567", id),
		  "17 characters are too long");
	CHECK(players_create_local("Max Mustermann12", id),
		  "16 characters with a space are fine");
	CHECK(players_rename_local(id, "Max"), "rename");
	CHECK(!strcmp(players_find(id)->name, "Max"), "renamed, same id");
	CHECK(!players_rename_local(id, "PLAYER2"), "rename to a taken name");
	CHECK(players_rename_local(id, "MAX"), "own name in other case");
}

static void test_delete_local(void) {
	fresh();
	players_ensure_defaults();
	char id[LOBBY_ID_LEN + 1];
	snprintf(id, sizeof(id), "%s", players_get(0)->id);
	CHECK(players_delete_local(id), "delete");
	CHECK(players_find(id) == NULL, "gone from the list");
	CHECK(players_is_deleted_local(id), "a local tombstone remains");
	CHECK(!players_is_deleted_local(players_get(0)->id),
		  "others have no tombstone");
	/* a slot that had picked it finds nothing and counts as not picked */
	CHECK(players_find(id) == NULL, "a picked but deleted player is no more");
}

static void test_unlinked_account_becomes_local(void) {
	fresh();
	static struct lobby_accounts with, without;
	const char* ids[] = {"aaaaaaaaaaaaaaa1"};
	const char* names[] = {"Lew"};
	make_accounts(&with, "1111111111111111", "lew", 1, ids, names);
	memset(&without, 0, sizeof(without));
	players_accounts_changed(&with);
	const struct player_entry* p = players_find(ids[0]);
	CHECK(p && p->kind == PLAYER_ACCOUNT && !strcmp(p->account_name, "lew"),
		  "account player listed");
	players_accounts_changed(&without);
	p = players_find(ids[0]);
	CHECK(p && p->kind == PLAYER_LOCAL && !strcmp(p->name, "Lew"),
		  "unlinked: the player stays as a local one with the same id");
}

static void test_vanished_from_linked_account(void) {
	fresh();
	static struct lobby_accounts both, one;
	const char* ids[] = {"aaaaaaaaaaaaaaa1", "aaaaaaaaaaaaaaa2"};
	const char* names[] = {"Lew", "Anna"};
	make_accounts(&both, "1111111111111111", "lew", 2, ids, names);
	make_accounts(&one, "1111111111111111", "lew", 1, ids, names);
	players_accounts_changed(&both);
	players_accounts_changed(&one);
	CHECK(players_find(ids[0]) != NULL, "Lew stays");
	CHECK(players_find(ids[1]) == NULL,
		  "Anna (deleted or decoupled elsewhere) is gone, not made local");
}

static void test_account_wins(void) {
	fresh();
	char id[LOBBY_ID_LEN + 1];
	CHECK(players_create_local("Max", id), "local Max");
	static struct lobby_accounts acc;
	const char* ids[] = {id};
	const char* names[] = {"Maximilian"};
	make_accounts(&acc, "1111111111111111", "lew", 1, ids, names);
	players_accounts_changed(&acc);
	int same = 0;
	for(int i = 0; i < players_count(); i++)
		if(!strcmp(players_get(i)->id, id))
			same++;
	const struct player_entry* p = players_find(id);
	CHECK(same == 1, "one entry for the id (%d)", same);
	CHECK(p && p->kind == PLAYER_ACCOUNT && !strcmp(p->name, "Maximilian"),
		  "the account's version wins");
}

static void test_make_local(void) {
	fresh();
	static struct lobby_accounts acc, after;
	const char* ids[] = {"aaaaaaaaaaaaaaa1", "aaaaaaaaaaaaaaa2"};
	const char* names[] = {"Lew", "Anna"};
	make_accounts(&acc, "1111111111111111", "lew", 2, ids, names);
	make_accounts(&after, "1111111111111111", "lew", 1, ids, names);
	players_accounts_changed(&acc);
	CHECK(players_make_local(ids[1]), "decoupled here");
	players_accounts_changed(&after);
	const struct player_entry* p = players_find(ids[1]);
	CHECK(p && p->kind == PLAYER_LOCAL && !strcmp(p->name, "Anna"),
		  "this console keeps the decoupled player as a local one");
}

static void write_file(const char* path) {
	FILE* f = fopen(path, "wb");
	if(f) {
		fputs("save", f);
		fclose(f);
	}
}

static bool exists(const char* path) {
	struct stat st;
	return stat(path, &st) == 0;
}

static void test_rekey(void) {
	fresh();
	char id[LOBBY_ID_LEN + 1];
	players_create_local("Max", id);

	char dir[] = "test_players_XXXXXX"; /* in the current directory */
	CHECK(mkdtemp(dir) != NULL, "temp dir");
	char path[512], old_save[512];
	snprintf(path, sizeof(path), "%s/w1", dir);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/w1/players", dir);
	mkdir(path, 0755);
	snprintf(old_save, sizeof(old_save), "%s/w1/players/p_%s.dat", dir, id);
	write_file(old_save);

	char new_id[LOBBY_ID_LEN + 1];
	CHECK(players_rekey(id, new_id, dir), "rekey");
	char new_save[512];
	snprintf(new_save, sizeof(new_save), "%s/w1/players/p_%s.dat", dir,
			 new_id);
	CHECK(strcmp(id, new_id) && is_hex_id(new_id), "a new id");
	CHECK(!exists(old_save) && exists(new_save), "the save moved along");
	CHECK(players_find(new_id) && !players_find(id)
			  && !strcmp(players_find(new_id)->name, "Max"),
		  "the player has the new id");

	remove(new_save);
	snprintf(path, sizeof(path), "%s/w1/players", dir);
	rmdir(path);
	snprintf(path, sizeof(path), "%s/w1", dir);
	rmdir(path);
	rmdir(dir);
}

int main(void) {
	srand(1);
	test_defaults();
	test_local_names();
	test_delete_local();
	test_unlinked_account_becomes_local();
	test_vanished_from_linked_account();
	test_account_wins();
	test_make_local();
	test_rekey();
	json_value_free(config);
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}

#endif /* PLAYERS_TESTING */
