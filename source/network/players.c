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
#include <strings.h>

#include "../platform/device_id.h"
#include "players.h"

#define LOCAL_KEY "local_players"
#define DELETED_KEY "deleted_players"
#define MAX_DELETED 256 /* local tombstones kept; the oldest go first */

struct local_player {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
};

static JSON_Object* config;
static void (*save_config)(void);

static struct local_player locals[PLAYERS_MAX_LOCAL];
static int local_count;
static char deleted[MAX_DELETED][LOBBY_ID_LEN + 1];
static int deleted_count;
/* the account list the lobby sent last */
static struct lobby_accounts known;

/* the combined list handed out by players_get, rebuilt after each change */
static struct player_entry list[PLAYERS_MAX];
static int list_count;

/* ------------------------------------------------------------- helpers */

static void random_player_id(char out[LOBBY_ID_LEN + 1]) {
	static const char digits[] = "0123456789abcdef";
	uint8_t raw[LOBBY_ID_LEN / 2];
	platform_random_bytes(raw, sizeof(raw));
	for(size_t i = 0; i < sizeof(raw); i++) {
		out[i * 2] = digits[raw[i] >> 4];
		out[i * 2 + 1] = digits[raw[i] & 0x0F];
	}
	out[LOBBY_ID_LEN] = 0;
}

static int find_local(const char* id) {
	for(int i = 0; i < local_count; i++)
		if(!strcmp(locals[i].id, id))
			return i;
	return -1;
}

static bool in_accounts(const struct lobby_accounts* a, const char* id) {
	for(int i = 0; i < a->count; i++)
		for(int k = 0; k < a->entries[i].player_count; k++)
			if(!strcmp(a->entries[i].players[k].id, id))
				return true;
	return false;
}

static bool has_account(const struct lobby_accounts* a, const char* acc_id) {
	for(int i = 0; i < a->count; i++)
		if(!strcmp(a->entries[i].id, acc_id))
			return true;
	return false;
}

static void remove_local(int index) {
	memmove(locals + index, locals + index + 1,
			sizeof(*locals) * (size_t)(local_count - index - 1));
	local_count--;
}

/* a free local name based on name: "Lew", else "Lew2", "Lew3" ... */
static void free_local_name(const char* name, char out[LOBBY_NAME_LEN + 1]) {
	snprintf(out, LOBBY_NAME_LEN + 1, "%s", name);
	for(int n = 2; !players_name_free_local(out, NULL) && n < 100; n++) {
		char suffix[4];
		snprintf(suffix, sizeof(suffix), "%d", n);
		int keep = LOBBY_NAME_LEN - (int)strlen(suffix);
		snprintf(out, LOBBY_NAME_LEN + 1, "%.*s%s", keep, name, suffix);
	}
}

static bool add_local(const char* id, const char* name) {
	if(local_count >= PLAYERS_MAX_LOCAL)
		return false;
	/* pick the name before the entry counts, or it would clash with itself */
	char free_name[LOBBY_NAME_LEN + 1];
	free_local_name(name, free_name);
	struct local_player* p = locals + local_count++;
	snprintf(p->id, sizeof(p->id), "%s", id);
	snprintf(p->name, sizeof(p->name), "%s", free_name);
	return true;
}

static void rebuild(void) {
	list_count = 0;
	for(int a = 0; a < known.count; a++) {
		const struct lobby_account* acc = known.entries + a;
		for(int k = 0; k < acc->player_count && list_count < PLAYERS_MAX; k++) {
			struct player_entry* e = list + list_count++;
			snprintf(e->id, sizeof(e->id), "%s", acc->players[k].id);
			snprintf(e->name, sizeof(e->name), "%s", acc->players[k].name);
			e->kind = PLAYER_ACCOUNT;
			snprintf(e->account_id, sizeof(e->account_id), "%s", acc->id);
			snprintf(e->account_name, sizeof(e->account_name), "%s",
					 acc->name);
		}
	}
	for(int i = 0; i < local_count && list_count < PLAYERS_MAX; i++) {
		struct player_entry* e = list + list_count++;
		snprintf(e->id, sizeof(e->id), "%s", locals[i].id);
		snprintf(e->name, sizeof(e->name), "%s", locals[i].name);
		e->kind = PLAYER_LOCAL;
		e->account_id[0] = 0;
		e->account_name[0] = 0;
	}
}

/* write local players and tombstones to the config, then save it */
static void store(void) {
	rebuild();
	if(!config)
		return;
	JSON_Value* lv = json_value_init_array();
	for(int i = 0; i < local_count; i++) {
		JSON_Value* e = json_value_init_object();
		json_object_set_string(json_object(e), "id", locals[i].id);
		json_object_set_string(json_object(e), "name", locals[i].name);
		json_array_append_value(json_array(lv), e);
	}
	json_object_set_value(config, LOCAL_KEY, lv);

	JSON_Value* dv = json_value_init_array();
	for(int i = 0; i < deleted_count; i++)
		json_array_append_string(json_array(dv), deleted[i]);
	json_object_set_value(config, DELETED_KEY, dv);

	if(save_config)
		save_config();
}

static bool valid_id(const char* id) {
	if(!id || strlen(id) != LOBBY_ID_LEN)
		return false;
	for(const char* c = id; *c; c++)
		if(!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f')))
			return false;
	return true;
}

/* ---------------------------------------------------------------- API */

void players_init(JSON_Object* root, void (*save)(void),
				  const struct lobby_accounts* accounts) {
	config = root;
	save_config = save;
	local_count = 0;
	deleted_count = 0;
	if(accounts)
		known = *accounts;
	else
		memset(&known, 0, sizeof(known));

	JSON_Array* la = root ? json_object_get_array(root, LOCAL_KEY) : NULL;
	for(size_t i = 0; la && i < json_array_get_count(la); i++) {
		JSON_Object* e = json_array_get_object(la, i);
		const char* id = e ? json_object_get_string(e, "id") : NULL;
		const char* name = e ? json_object_get_string(e, "name") : NULL;
		if(valid_id(id) && players_name_valid(name) && find_local(id) < 0
		   && !in_accounts(&known, id))
			add_local(id, name);
	}
	JSON_Array* da = root ? json_object_get_array(root, DELETED_KEY) : NULL;
	for(size_t i = 0;
		da && i < json_array_get_count(da) && deleted_count < MAX_DELETED;
		i++) {
		const char* id = json_array_get_string(da, i);
		if(valid_id(id))
			snprintf(deleted[deleted_count++], LOBBY_ID_LEN + 1, "%s", id);
	}
	rebuild();
}

void players_ensure_defaults(void) {
	if(list_count > 0)
		return;
	char id[LOBBY_ID_LEN + 1];
	players_create_local("Player1", id);
	players_create_local("Player2", id);
}

int players_count(void) {
	return list_count;
}

const struct player_entry* players_get(int index) {
	return index >= 0 && index < list_count ? list + index : NULL;
}

const struct player_entry* players_find(const char* id) {
	if(!id || !id[0])
		return NULL;
	for(int i = 0; i < list_count; i++)
		if(!strcmp(list[i].id, id))
			return list + i;
	return NULL;
}

int players_local_count(void) {
	return local_count;
}

bool players_name_valid(const char* name) {
	if(!name)
		return false;
	size_t n = strlen(name);
	if(n == 0 || n > LOBBY_NAME_LEN)
		return false;
	for(const char* c = name; *c; c++)
		if((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7E)
			return false;
	return true;
}

bool players_name_free_local(const char* name, const char* except_id) {
	for(int i = 0; i < local_count; i++)
		if((!except_id || strcmp(locals[i].id, except_id))
		   && !strcasecmp(locals[i].name, name))
			return false;
	return true;
}

void players_new_id(char out_id[LOBBY_ID_LEN + 1]) {
	do
		random_player_id(out_id);
	while(players_find(out_id) || players_is_deleted_local(out_id));
}

bool players_create_local(const char* name, char out_id[LOBBY_ID_LEN + 1]) {
	if(!players_name_valid(name) || !players_name_free_local(name, NULL)
	   || local_count >= PLAYERS_MAX_LOCAL)
		return false;
	players_new_id(out_id);
	add_local(out_id, name);
	store();
	return true;
}

bool players_rename_local(const char* id, const char* name) {
	int i = find_local(id);
	if(i < 0 || !players_name_valid(name)
	   || !players_name_free_local(name, id))
		return false;
	snprintf(locals[i].name, sizeof(locals[i].name), "%s", name);
	store();
	return true;
}

bool players_delete_local(const char* id) {
	int i = find_local(id);
	if(i < 0)
		return false;
	remove_local(i);
	if(!players_is_deleted_local(id)) {
		if(deleted_count == MAX_DELETED) {
			memmove(deleted, deleted + 1, sizeof(deleted[0]) * (MAX_DELETED - 1));
			deleted_count--;
		}
		snprintf(deleted[deleted_count++], LOBBY_ID_LEN + 1, "%s", id);
	}
	store();
	return true;
}

bool players_is_deleted_local(const char* id) {
	for(int i = 0; i < deleted_count; i++)
		if(!strcmp(deleted[i], id))
			return true;
	return false;
}

void players_accounts_changed(const struct lobby_accounts* accounts) {
	bool locals_changed = false;

	/* accounts no longer linked: their players live on as local players */
	for(int a = 0; a < known.count; a++) {
		const struct lobby_account* acc = known.entries + a;
		if(has_account(accounts, acc->id))
			continue;
		for(int k = 0; k < acc->player_count; k++) {
			const struct lobby_profile* p = acc->players + k;
			if(!in_accounts(accounts, p->id) && find_local(p->id) < 0
			   && add_local(p->id, p->name))
				locals_changed = true;
		}
	}
	/* (players that vanished from a linked account simply drop out with
	 * the old list) */

	/* the account's version of a player wins over a local copy */
	for(int i = local_count - 1; i >= 0; i--) {
		if(in_accounts(accounts, locals[i].id)) {
			remove_local(i);
			locals_changed = true;
		}
	}

	known = *accounts;
	if(locals_changed)
		store();
	else
		rebuild();
}

bool players_make_local(const char* id) {
	for(int a = 0; a < known.count; a++) {
		struct lobby_account* acc = known.entries + a;
		for(int k = 0; k < acc->player_count; k++) {
			if(strcmp(acc->players[k].id, id))
				continue;
			if(!add_local(id, acc->players[k].name))
				return false;
			memmove(acc->players + k, acc->players + k + 1,
					sizeof(acc->players[0]) * (size_t)(acc->player_count - k - 1));
			acc->player_count--;
			store();
			return true;
		}
	}
	return false;
}

/* rename <saves_dir>/<world>/players/p_<old>.dat for every world */
static void rename_saves(const char* saves_dir, const char* old_id,
						 const char* new_id) {
	DIR* d = opendir(saves_dir);
	if(!d)
		return;
	struct dirent* e;
	while((e = readdir(d))) {
		if(e->d_name[0] == '.')
			continue;
		char from[512], to[512];
		snprintf(from, sizeof(from), "%s/%s/players/p_%s.dat", saves_dir,
				 e->d_name, old_id);
		snprintf(to, sizeof(to), "%s/%s/players/p_%s.dat", saves_dir,
				 e->d_name, new_id);
		rename(from, to); /* fails quietly where there is no such save */
	}
	closedir(d);
}

bool players_rekey(const char* old_id, char new_id[LOBBY_ID_LEN + 1],
				   const char* saves_dir) {
	int i = find_local(old_id);
	if(i < 0)
		return false;
	players_new_id(new_id);
	if(saves_dir)
		rename_saves(saves_dir, old_id, new_id);
	snprintf(locals[i].id, sizeof(locals[i].id), "%s", new_id);
	store();
	return true;
}
