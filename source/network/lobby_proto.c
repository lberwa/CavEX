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

void lobby_write_login(struct wire_buf* b, const char* id, const char* secret,
					   const char* name) {
	wire_u16(b, LOBBY_PROTO_VERSION);
	wire_str(b, id);
	wire_str(b, secret);
	wire_str(b, name);
}

bool lobby_read_login(struct wire_reader* r, uint16_t* version, char* id,
					  char* secret, char* name) {
	*version = wire_get_u16(r);
	wire_get_str(r, id, LOBBY_ID_LEN + 1);
	wire_get_str(r, secret, LOBBY_SECRET_LEN + 1);
	wire_get_str(r, name, LOBBY_NAME_LEN + 1);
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

void lobby_write_respond(struct wire_buf* b, const char* id, bool accept) {
	wire_str(b, id);
	wire_bool(b, accept);
}

bool lobby_read_respond(struct wire_reader* r, char* id, bool* accept) {
	wire_get_str(r, id, LOBBY_ID_LEN + 1);
	*accept = wire_get_bool(r);
	return !r->err;
}

void lobby_write_list(struct wire_buf* b, const struct lobby_list* list) {
	uint16_t n = list->count > LOBBY_MAX_LIST ? LOBBY_MAX_LIST : list->count;
	wire_u16(b, n);
	for(uint16_t i = 0; i < n; i++) {
		const struct lobby_player* p = list->entries + i;
		wire_str(b, p->id);
		wire_str(b, p->name);
		wire_bool(b, p->online);
		wire_bool(b, p->hosting);
		wire_str(b, p->world);
		wire_u16(b, p->players);
		wire_u16(b, p->game_version);
	}
}

bool lobby_read_list(struct wire_reader* r, struct lobby_list* list) {
	memset(list, 0, sizeof(*list));
	uint16_t n = wire_get_u16(r);
	if(n > LOBBY_MAX_LIST)
		return false;
	for(uint16_t i = 0; i < n; i++) {
		struct lobby_player* p = list->entries + i;
		wire_get_str(r, p->id, sizeof(p->id));
		wire_get_str(r, p->name, sizeof(p->name));
		p->online = wire_get_bool(r);
		p->hosting = wire_get_bool(r);
		wire_get_str(r, p->world, sizeof(p->world));
		p->players = wire_get_u16(r);
		p->game_version = wire_get_u16(r);
	}
	list->count = n;
	return !r->err;
}

void lobby_write_host_start(struct wire_buf* b, const char* world,
							uint16_t players, uint16_t game_version) {
	wire_str(b, world);
	wire_u16(b, players);
	wire_u16(b, game_version);
}

bool lobby_read_host_start(struct wire_reader* r, char* world, size_t size,
						   uint16_t* players, uint16_t* game_version) {
	wire_get_str(r, world, size);
	*players = wire_get_u16(r);
	*game_version = wire_get_u16(r);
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
						enum lobby_role role, const char* id,
						const char* secret) {
	wire_u32(b, session);
	wire_u8(b, (uint8_t)role);
	wire_str(b, id);
	wire_str(b, secret);
}

bool lobby_read_attach(struct wire_reader* r, uint32_t* session,
					   enum lobby_role* role, char* id, char* secret) {
	*session = wire_get_u32(r);
	uint8_t rl = wire_get_u8(r);
	wire_get_str(r, id, LOBBY_ID_LEN + 1);
	wire_get_str(r, secret, LOBBY_SECRET_LEN + 1);
	if(rl > LOBBY_ROLE_CLIENT)
		return false;
	*role = (enum lobby_role)rl;
	return !r->err;
}
