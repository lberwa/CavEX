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

#include <string.h>

#include "lobby_proto.h"

#define LOBBY_SECRET_LEN 32

void lobby_write_login(struct wire_buf* b, const char* device_id,
					   const char* secret) {
	wire_u16(b, LOBBY_PROTO_VERSION);
	wire_str(b, device_id);
	wire_str(b, secret);
}

bool lobby_read_login(struct wire_reader* r, uint16_t* version,
					  char* device_id, char* secret) {
	*version = wire_get_u16(r);
	wire_get_str(r, device_id, LOBBY_ID_LEN + 1);
	wire_get_str(r, secret, LOBBY_SECRET_LEN + 1);
	return !r->err;
}

void lobby_write_text(struct wire_buf* b, const char* text) {
	wire_str(b, text);
}

bool lobby_read_text(struct wire_reader* r, char* out, size_t size) {
	wire_get_str(r, out, size);
	return !r->err;
}

void lobby_write_id(struct wire_buf* b, const char* id) {
	wire_str(b, id);
}

bool lobby_read_id(struct wire_reader* r, char* id) {
	wire_get_str(r, id, LOBBY_ID_LEN + 1);
	return !r->err;
}

void lobby_write_accounts(struct wire_buf* b, const struct lobby_accounts* a) {
	uint8_t n = a->count > LOBBY_MAX_ACCOUNTS ? LOBBY_MAX_ACCOUNTS : a->count;
	wire_u8(b, n);
	for(uint8_t i = 0; i < n; i++) {
		const struct lobby_account* acc = a->entries + i;
		wire_str(b, acc->id);
		wire_str(b, acc->name);
		uint8_t np = acc->player_count > LOBBY_MAX_PLAYERS ? LOBBY_MAX_PLAYERS
														   : acc->player_count;
		wire_u8(b, np);
		for(uint8_t k = 0; k < np; k++) {
			wire_str(b, acc->players[k].id);
			wire_str(b, acc->players[k].name);
		}
	}
}

bool lobby_read_accounts(struct wire_reader* r, struct lobby_accounts* a) {
	memset(a, 0, sizeof(*a));
	uint8_t n = wire_get_u8(r);
	if(n > LOBBY_MAX_ACCOUNTS)
		return false;
	for(uint8_t i = 0; i < n; i++) {
		struct lobby_account* acc = a->entries + i;
		wire_get_str(r, acc->id, sizeof(acc->id));
		wire_get_str(r, acc->name, sizeof(acc->name));
		uint8_t np = wire_get_u8(r);
		if(np > LOBBY_MAX_PLAYERS)
			return false;
		for(uint8_t k = 0; k < np; k++) {
			wire_get_str(r, acc->players[k].id, sizeof(acc->players[k].id));
			wire_get_str(r, acc->players[k].name,
						 sizeof(acc->players[k].name));
		}
		acc->player_count = np;
	}
	a->count = n;
	return !r->err;
}

void lobby_write_link_code(struct wire_buf* b, const char* code,
						   uint16_t seconds) {
	wire_str(b, code);
	wire_u16(b, seconds);
}

bool lobby_read_link_code(struct wire_reader* r, char* code, size_t size,
						  uint16_t* seconds) {
	wire_get_str(r, code, size);
	*seconds = wire_get_u16(r);
	return !r->err;
}

void lobby_write_activate(struct wire_buf* b, int count,
						  const char ids[][LOBBY_ID_LEN + 1]) {
	if(count < 0)
		count = 0;
	if(count > LOBBY_MAX_ACTIVE)
		count = LOBBY_MAX_ACTIVE;
	wire_u8(b, (uint8_t)count);
	for(int i = 0; i < count; i++)
		wire_str(b, ids[i]);
}

bool lobby_read_activate(struct wire_reader* r, int* count,
						 char ids[][LOBBY_ID_LEN + 1]) {
	uint8_t n = wire_get_u8(r);
	if(n > LOBBY_MAX_ACTIVE)
		return false;
	for(uint8_t i = 0; i < n; i++)
		wire_get_str(r, ids[i], LOBBY_ID_LEN + 1);
	*count = n;
	return !r->err;
}

void lobby_write_friends(struct wire_buf* b, const char* for_player,
						 const struct lobby_list* list) {
	wire_str(b, for_player);
	uint16_t n = list->count > LOBBY_MAX_LIST ? LOBBY_MAX_LIST : list->count;
	wire_u16(b, n);
	for(uint16_t i = 0; i < n; i++) {
		const struct lobby_player* p = list->entries + i;
		wire_str(b, p->id);
		wire_str(b, p->name);
		wire_str(b, p->account);
		wire_bool(b, p->online);
		wire_bool(b, p->hosting);
		wire_str(b, p->world);
		wire_u16(b, p->players);
		wire_u16(b, p->game_version);
	}
}

bool lobby_read_friends(struct wire_reader* r, char* for_player,
						struct lobby_list* list) {
	memset(list, 0, sizeof(*list));
	wire_get_str(r, for_player, LOBBY_ID_LEN + 1);
	uint16_t n = wire_get_u16(r);
	if(n > LOBBY_MAX_LIST)
		return false;
	for(uint16_t i = 0; i < n; i++) {
		struct lobby_player* p = list->entries + i;
		wire_get_str(r, p->id, sizeof(p->id));
		wire_get_str(r, p->name, sizeof(p->name));
		wire_get_str(r, p->account, sizeof(p->account));
		p->online = wire_get_bool(r);
		p->hosting = wire_get_bool(r);
		wire_get_str(r, p->world, sizeof(p->world));
		p->players = wire_get_u16(r);
		p->game_version = wire_get_u16(r);
	}
	list->count = n;
	return !r->err;
}

void lobby_write_host_start(struct wire_buf* b, const char* host_player,
							const char* world, uint16_t players,
							uint16_t game_version) {
	wire_str(b, host_player);
	wire_str(b, world);
	wire_u16(b, players);
	wire_u16(b, game_version);
}

bool lobby_read_host_start(struct wire_reader* r, char* host_player,
						   char* world, size_t size, uint16_t* players,
						   uint16_t* game_version) {
	wire_get_str(r, host_player, LOBBY_ID_LEN + 1);
	wire_get_str(r, world, size);
	*players = wire_get_u16(r);
	*game_version = wire_get_u16(r);
	return !r->err;
}

void lobby_write_join(struct wire_buf* b, int count,
					  const char players[][LOBBY_ID_LEN + 1],
					  const char* host_player) {
	if(count < 1)
		count = 1;
	if(count > LOBBY_MAX_ACTIVE)
		count = LOBBY_MAX_ACTIVE;
	wire_u8(b, (uint8_t)count);
	for(int i = 0; i < count; i++)
		wire_str(b, players[i]);
	wire_str(b, host_player);
}

bool lobby_read_join(struct wire_reader* r, int* count,
					 char players[][LOBBY_ID_LEN + 1], char* host_player) {
	uint8_t n = wire_get_u8(r);
	if(n < 1 || n > LOBBY_MAX_ACTIVE)
		return false;
	for(uint8_t i = 0; i < n; i++)
		wire_get_str(r, players[i], LOBBY_ID_LEN + 1);
	wire_get_str(r, host_player, LOBBY_ID_LEN + 1);
	*count = n;
	return !r->err;
}

void lobby_write_session(struct wire_buf* b, uint32_t session,
						 const char* other_name) {
	wire_u32(b, session);
	wire_str(b, other_name);
}

bool lobby_read_session(struct wire_reader* r, uint32_t* session,
						char* other_name, size_t size) {
	*session = wire_get_u32(r);
	wire_get_str(r, other_name, size);
	return !r->err;
}

void lobby_write_attach(struct wire_buf* b, uint32_t session,
						enum lobby_role role, const char* device_id,
						const char* secret) {
	wire_u32(b, session);
	wire_u8(b, (uint8_t)role);
	wire_str(b, device_id);
	wire_str(b, secret);
}

bool lobby_read_attach(struct wire_reader* r, uint32_t* session,
					   enum lobby_role* role, char* device_id, char* secret) {
	*session = wire_get_u32(r);
	uint8_t rl = wire_get_u8(r);
	wire_get_str(r, device_id, LOBBY_ID_LEN + 1);
	wire_get_str(r, secret, LOBBY_SECRET_LEN + 1);
	if(rl > LOBBY_ROLE_CLIENT)
		return false;
	*role = (enum lobby_role)rl;
	return !r->err;
}

void lobby_write_ids(struct wire_buf* b, int count,
					 const char ids[][LOBBY_ID_LEN + 1]) {
	if(count < 0)
		count = 0;
	if(count > LOBBY_MAX_QUERY)
		count = LOBBY_MAX_QUERY;
	wire_u8(b, (uint8_t)count);
	for(int i = 0; i < count; i++)
		wire_str(b, ids[i]);
}

bool lobby_read_ids(struct wire_reader* r, int* count,
					char ids[][LOBBY_ID_LEN + 1], int max) {
	uint8_t n = wire_get_u8(r);
	if(n > max)
		return false;
	for(uint8_t i = 0; i < n; i++)
		wire_get_str(r, ids[i], LOBBY_ID_LEN + 1);
	*count = n;
	return !r->err;
}

void lobby_write_deleted(struct wire_buf* b, int count,
						 const struct lobby_deleted* deleted) {
	if(count < 0)
		count = 0;
	if(count > LOBBY_MAX_QUERY)
		count = LOBBY_MAX_QUERY;
	wire_u8(b, (uint8_t)count);
	for(int i = 0; i < count; i++) {
		wire_str(b, deleted[i].id);
		wire_str(b, deleted[i].account);
	}
}

bool lobby_read_deleted(struct wire_reader* r, int* count,
						struct lobby_deleted* deleted, int max) {
	uint8_t n = wire_get_u8(r);
	if(n > max)
		return false;
	for(uint8_t i = 0; i < n; i++) {
		wire_get_str(r, deleted[i].id, sizeof(deleted[i].id));
		wire_get_str(r, deleted[i].account, sizeof(deleted[i].account));
	}
	*count = n;
	return !r->err;
}

/* name buffers are LOBBY_NAME_LEN + 1; one more byte is read so that a too
 * long name arrives as too long instead of silently cut */
void lobby_write_player_create(struct wire_buf* b, const char* account,
							   const char* id, const char* name) {
	wire_str(b, account);
	wire_str(b, id);
	wire_str(b, name);
}

bool lobby_read_player_create(struct wire_reader* r, char* account, char* id,
							  char* name) {
	wire_get_str(r, account, LOBBY_ID_LEN + 1);
	wire_get_str(r, id, LOBBY_ID_LEN + 2);
	wire_get_str(r, name, LOBBY_NAME_LEN + 2);
	return !r->err;
}

void lobby_write_player_rename(struct wire_buf* b, const char* id,
							   const char* name) {
	wire_str(b, id);
	wire_str(b, name);
}

bool lobby_read_player_rename(struct wire_reader* r, char* id, char* name) {
	wire_get_str(r, id, LOBBY_ID_LEN + 1);
	wire_get_str(r, name, LOBBY_NAME_LEN + 2);
	return !r->err;
}

void lobby_write_player_result(struct wire_buf* b, uint8_t request,
							   const char* id, uint8_t result) {
	wire_u8(b, request);
	wire_str(b, id);
	wire_u8(b, result);
}

bool lobby_read_player_result(struct wire_reader* r, uint8_t* request,
							  char* id, uint8_t* result) {
	*request = wire_get_u8(r);
	wire_get_str(r, id, LOBBY_ID_LEN + 1);
	*result = wire_get_u8(r);
	return !r->err;
}
