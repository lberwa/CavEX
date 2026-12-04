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

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#include "deleted_players.h"

/* "p_<16 hex digits>.dat" -> the id */
static bool save_name_id(const char* name, char id[LOBBY_ID_LEN + 1]) {
	if(strncmp(name, "p_", 2) || strlen(name) != 2 + LOBBY_ID_LEN + 4
	   || strcmp(name + 2 + LOBBY_ID_LEN, ".dat"))
		return false;
	for(int i = 0; i < LOBBY_ID_LEN; i++) {
		char c = name[2 + i];
		if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return false;
		id[i] = c;
	}
	id[LOBBY_ID_LEN] = 0;
	return true;
}

int deleted_players_scan(const char* world_dir,
						 char ids[][LOBBY_ID_LEN + 1], int max) {
	char dir_path[600];
	snprintf(dir_path, sizeof(dir_path), "%s/players", world_dir);
	DIR* d = opendir(dir_path);
	if(!d)
		return 0;
	int n = 0;
	struct dirent* e;
	while(n < max && (e = readdir(d)))
		if(save_name_id(e->d_name, ids[n]))
			n++;
	closedir(d);
	return n;
}

enum deleted_action deleted_players_decide(bool live_here,
										   bool local_tombstone,
										   const struct lobby_deleted* lobby_hit,
										   bool former_account_linked) {
	if(live_here)
		return DELETED_KEEP;
	if(local_tombstone)
		return DELETED_CHEST;
	if(lobby_hit)
		return former_account_linked ? DELETED_CHEST : DELETED_DROP_FILE;
	return DELETED_KEEP;
}

static bool pending_has(const char* path, const char* key) {
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	char line[64];
	bool found = false;
	while(!found && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		found = !strcmp(line, key);
	}
	fclose(f);
	return found;
}

bool deleted_players_apply(const char* world_dir, int count,
						   const char ids[][LOBBY_ID_LEN + 1],
						   const enum deleted_action* actions) {
	char pending[600];
	snprintf(pending, sizeof(pending), "%s/players/%s", world_dir,
			 DELETED_PENDING_FILE);
	bool ok = true;
	for(int i = 0; i < count; i++) {
		char key[LOBBY_ID_LEN + 3];
		snprintf(key, sizeof(key), "p_%s", ids[i]);
		if(actions[i] == DELETED_CHEST && !pending_has(pending, key)) {
			FILE* f = fopen(pending, "ab");
			ok = f && fprintf(f, "%s\n", key) > 0 && ok;
			if(f)
				fclose(f);
		} else if(actions[i] == DELETED_DROP_FILE) {
			char save[700];
			snprintf(save, sizeof(save), "%s/players/%s.dat", world_dir, key);
			remove(save);
		}
	}
	return ok;
}

static bool is_stack(struct item_data it) {
	return it.id > 0 && it.count > 0;
}

int deleted_players_chest_items(const struct item_data inventory[INVENTORY_SIZE],
								struct item_data picked, struct item_data* out,
								int max) {
	int n = 0;
	for(int i = 0; i < INVENTORY_SIZE && n < max; i++)
		if(i != INVENTORY_SLOT_OUTPUT && is_stack(inventory[i]))
			out[n++] = inventory[i];
	if(n < max && is_stack(picked))
		out[n++] = picked;
	return n;
}
