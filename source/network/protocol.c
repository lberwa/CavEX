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

#include <assert.h>
#include <string.h>
#include <zlib.h>

#include "protocol.h"

/* ---------------------------------------------------------------- frames */

size_t proto_frame_begin(struct wire_buf* b, enum proto_msg type) {
	size_t start = b->len;
	wire_u32(b, 0); /* patched in proto_frame_end */
	wire_u8(b, (uint8_t)type);
	return start;
}

void proto_frame_end(struct wire_buf* b, size_t frame_start) {
	if(b->oom)
		return;
	uint32_t len = (uint32_t)(b->len - frame_start - 4);
	wire_put_u32_at(b->data + frame_start, len);
}

int proto_frame_peek(const uint8_t* data, size_t len, uint8_t* type,
					 const uint8_t** payload, size_t* payload_len,
					 size_t* frame_len) {
	if(len < 4)
		return 0;
	uint32_t n = wire_peek_u32(data);
	if(n < 1 || n > PROTO_MAX_FRAME)
		return -1;
	if(len < 4 + (size_t)n)
		return 0;
	*type = data[4];
	*payload = data + PROTO_FRAME_HEADER;
	*payload_len = n - 1;
	*frame_len = 4 + (size_t)n;
	return 1;
}

/* ------------------------------------------------------------- handshake */

void proto_write_hello(struct wire_buf* b, const struct proto_hello* h) {
	wire_u32(b, PROTO_MAGIC);
	wire_u16(b, h->version);
	wire_str(b, h->game_version);
	wire_u8(b, h->num_local);
	for(int i = 0; i < h->num_local && i < PROTO_MAX_LOCAL_PLAYERS; i++)
		wire_str(b, h->names[i]);
	wire_str(b, h->console_id);
	for(int i = 0; i < h->num_local && i < PROTO_MAX_LOCAL_PLAYERS; i++)
		wire_str(b, h->profile_ids[i]);
}

bool proto_read_hello(struct wire_reader* r, struct proto_hello* h) {
	memset(h, 0, sizeof(*h));
	if(wire_get_u32(r) != PROTO_MAGIC)
		return false;
	h->version = wire_get_u16(r);
	wire_get_str(r, h->game_version, sizeof(h->game_version));
	h->num_local = wire_get_u8(r);
	if(h->num_local < 1 || h->num_local > PROTO_MAX_LOCAL_PLAYERS)
		return false;
	for(int i = 0; i < h->num_local; i++)
		wire_get_str(r, h->names[i], sizeof(h->names[i]));
	wire_get_str(r, h->console_id, sizeof(h->console_id));
	/* newer field: clients without accounts do not send it */
	for(int i = 0; i < h->num_local && wire_remaining(r) > 0; i++)
		wire_get_str(r, h->profile_ids[i], sizeof(h->profile_ids[i]));
	return !r->err;
}

void proto_write_welcome(struct wire_buf* b, const struct proto_welcome* w) {
	wire_u8(b, w->num_local);
	for(int i = 0; i < w->num_local && i < PROTO_MAX_LOCAL_PLAYERS; i++)
		wire_u16(b, w->net_ids[i]);
}

bool proto_read_welcome(struct wire_reader* r, struct proto_welcome* w) {
	memset(w, 0, sizeof(*w));
	w->num_local = wire_get_u8(r);
	if(w->num_local < 1 || w->num_local > PROTO_MAX_LOCAL_PLAYERS)
		return false;
	for(int i = 0; i < w->num_local; i++)
		w->net_ids[i] = wire_get_u16(r);
	return !r->err;
}

void proto_write_reject(struct wire_buf* b, const struct proto_reject* j) {
	wire_u8(b, j->reason);
	wire_str(b, j->message);
}

bool proto_read_reject(struct wire_reader* r, struct proto_reject* j) {
	memset(j, 0, sizeof(*j));
	j->reason = wire_get_u8(r);
	wire_get_str(r, j->message, sizeof(j->message));
	return !r->err;
}

/* ---------------------------------------------------------- shared types */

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

static void w_vec3(struct wire_buf* b, const float* v) {
	wire_f32(b, v[0]);
	wire_f32(b, v[1]);
	wire_f32(b, v[2]);
}

static void r_vec3(struct wire_reader* r, float* v) {
	v[0] = wire_get_f32(r);
	v[1] = wire_get_f32(r);
	v[2] = wire_get_f32(r);
}

static void w_dim(struct wire_buf* b, enum world_dim d) {
	wire_i8(b, (int8_t)d);
}

static enum world_dim r_dim(struct wire_reader* r) {
	return wire_get_i8(r) == WORLD_DIM_NETHER ? WORLD_DIM_NETHER
											   : WORLD_DIM_OVERWORLD;
}

static void w_block(struct wire_buf* b, const struct block_data* blk) {
	wire_u8(b, blk->type);
	wire_u8(b, (uint8_t)(blk->metadata | (blk->sky_light << 4)));
	wire_u8(b, blk->torch_light);
}

static void r_block(struct wire_reader* r, struct block_data* blk) {
	blk->type = wire_get_u8(r);
	uint8_t packed = wire_get_u8(r);
	blk->metadata = packed & 0x0F;
	blk->sky_light = packed >> 4;
	blk->torch_light = wire_get_u8(r) & 0x0F;
}

/* ----------------------------------------------------------- server RPCs */

bool proto_write_server_rpc(struct wire_buf* b, const struct server_rpc* c,
							uint16_t net_player_id) {
	wire_u8(b, (uint8_t)c->type);
	wire_u16(b, net_player_id);

	switch(c->type) {
		case SRPC_PLAYER_POS:
			wire_f64(b, c->payload.player_pos.x);
			wire_f64(b, c->payload.player_pos.y);
			wire_f64(b, c->payload.player_pos.z);
			wire_f32(b, c->payload.player_pos.rx);
			wire_f32(b, c->payload.player_pos.ry);
			wire_f32(b, c->payload.player_pos.vel_y);
			wire_bool(b, c->payload.player_pos.sprinting);
			wire_bool(b, c->payload.player_pos.flying);
			break;
		case SRPC_LOAD_WORLD:
			wire_str(b, string_get_cstr(c->payload.load_world.name));
			wire_bool(b, c->payload.load_world.find_spawn);
			wire_u8(b, c->payload.load_world.num_players);
			for(int i = 0; i < SRPC_LOCAL_SLOTS; i++)
				wire_str(b, c->payload.load_world.player_keys[i]);
			break;
		case SRPC_ENTITY_ATTACK:
			wire_u32(b, c->payload.entity_attack.entity_id);
			w_vec3(b, c->payload.entity_attack.pos);
			break;
		case SRPC_PLAYER_ATTACK:
			wire_u16(b, c->payload.player_attack.target_player_id);
			wire_bool(b, c->payload.player_attack.by_slot);
			break;
		case SRPC_HOTBAR_SLOT:
			wire_u16(b, (uint16_t)c->payload.hotbar_slot.slot);
			break;
		case SRPC_BLOCK_PLACE:
			wire_i32(b, c->payload.block_place.x);
			wire_i32(b, c->payload.block_place.y);
			wire_i32(b, c->payload.block_place.z);
			wire_u8(b, (uint8_t)c->payload.block_place.side);
			wire_f64(b, c->payload.block_place.player_x);
			wire_f64(b, c->payload.block_place.player_y);
			wire_f64(b, c->payload.block_place.player_z);
			wire_f32(b, c->payload.block_place.hit_x);
			wire_f32(b, c->payload.block_place.hit_y);
			wire_f32(b, c->payload.block_place.hit_z);
			wire_u32(b, c->payload.block_place.placement_id);
			break;
		case SRPC_BLOCK_PLACE_REJECT:
			wire_i32(b, c->payload.block_place_reject.x);
			wire_i32(b, c->payload.block_place_reject.y);
			wire_i32(b, c->payload.block_place_reject.z);
			wire_u32(b, c->payload.block_place_reject.placement_id);
			break;
		case SRPC_BLOCK_DIG:
			wire_bool(b, c->payload.block_dig.finished);
			wire_i32(b, c->payload.block_dig.x);
			wire_i32(b, c->payload.block_dig.y);
			wire_i32(b, c->payload.block_dig.z);
			wire_u8(b, (uint8_t)c->payload.block_dig.side);
			break;
		case SRPC_WINDOW_CLICK:
			wire_u8(b, c->payload.window_click.window);
			wire_u8(b, c->payload.window_click.slot);
			wire_bool(b, c->payload.window_click.right_click);
			wire_u16(b, c->payload.window_click.action_id);
			break;
		case SRPC_WINDOW_CLOSE:
			wire_u8(b, c->payload.window_close.window);
			break;
		case SRPC_SET_GAMEMODE:
			wire_bool(b, c->payload.set_gamemode.toggle);
			break;
		case SRPC_CREATIVE_PICK_BLOCK:
			wire_u16(b, c->payload.creative_pick_block.block_id);
			break;
		case SRPC_CREATIVE_SET_PICKED:
			wire_u16(b, c->payload.creative_set_picked.item_id);
			break;
		case SRPC_CREATIVE_SET_PICKED_STACK:
			w_item(b, &c->payload.creative_set_picked_stack.item);
			break;
		case SRPC_CREATIVE_SAVED_SLOT:
			wire_u8(b, c->payload.creative_saved_slot.slot);
			w_item(b, &c->payload.creative_saved_slot.item);
			break;
		case SRPC_CREATIVE_HOTBAR_PRESET:
			wire_u8(b, c->payload.creative_hotbar_preset.row);
			wire_bool(b, c->payload.creative_hotbar_preset.save);
			break;
		case SRPC_BOAT_CONTROL:
			wire_u32(b, c->payload.boat_control.entity_id);
			wire_i8(b, (int8_t)c->payload.boat_control.forward);
			wire_i8(b, (int8_t)c->payload.boat_control.turn);
			wire_bool(b, c->payload.boat_control.dismount);
			wire_bool(b, c->payload.boat_control.powered);
			break;
		case SRPC_PLAYER_ANIMATION:
			wire_bool(b, c->payload.player_animation.digging);
			break;
		case SRPC_ENTITY_IGNITE:
			wire_u32(b, c->payload.entity_ignite.entity_id);
			break;
		case SRPC_CLIENT_SETTINGS:
			wire_u8(b, c->payload.client_settings.view_distance);
			wire_u8(b, c->payload.client_settings.num_local_players);
			wire_bool(b, c->payload.client_settings.no_damage);
			wire_str(b, c->payload.client_settings.name);
			break;
		case SRPC_SERVER_CONFIG:
			wire_i32(b, c->payload.server_config.chunk_build_per_tick);
			wire_i32(b, c->payload.server_config.chunk_build_budget_ms);
			break;
		case SRPC_CHUNK_ACK:
			wire_u16(b, c->payload.chunk_ack.count);
			break;
		case SRPC_VEHICLE_STATE:
			wire_u32(b, c->payload.vehicle_state.entity_id);
			w_vec3(b, c->payload.vehicle_state.pos);
			wire_f32(b, c->payload.vehicle_state.yaw);
			wire_bool(b, c->payload.vehicle_state.ridden);
			w_vec3(b, c->payload.vehicle_state.rider_off);
			break;
		/* no payload */
		case SRPC_UNLOAD_WORLD:
		case SRPC_TOGGLE_PAUSE:
		case SRPC_CREATIVE_SAVED_REQUEST:
		case SRPC_ITEM_USE:
			break;
		/* internal only, never sent over the network */
		case SRPC_PLAYER_JOIN:
		case SRPC_PLAYER_LEAVE:
			return false;
	}

	return !b->oom;
}

enum proto_result proto_read_server_rpc(struct wire_reader* r,
										struct server_rpc* c,
										uint16_t* net_player_id) {
	memset(c, 0, sizeof(*c));
	uint8_t type = wire_get_u8(r);
	*net_player_id = wire_get_u16(r);
	c->type = (enum server_rpc_type)type;

	switch(c->type) {
		case SRPC_PLAYER_POS:
			c->payload.player_pos.x = wire_get_f64(r);
			c->payload.player_pos.y = wire_get_f64(r);
			c->payload.player_pos.z = wire_get_f64(r);
			c->payload.player_pos.rx = wire_get_f32(r);
			c->payload.player_pos.ry = wire_get_f32(r);
			c->payload.player_pos.vel_y = wire_get_f32(r);
			c->payload.player_pos.sprinting = wire_get_bool(r);
			c->payload.player_pos.flying = wire_get_bool(r);
			break;
		case SRPC_LOAD_WORLD: {
			char name[512];
			wire_get_str(r, name, sizeof(name));
			c->payload.load_world.find_spawn = wire_get_bool(r);
			c->payload.load_world.num_players = wire_get_u8(r);
			/* newer field, all or nothing: older senders do not have it */
			bool has_keys = wire_remaining(r) > 0;
			for(int i = 0; i < SRPC_LOCAL_SLOTS; i++) {
				c->payload.load_world.player_keys[i][0] = 0;
				if(has_keys)
					wire_get_str(r, c->payload.load_world.player_keys[i],
								 SRPC_PLAYER_KEY_LEN);
			}
			if(r->err)
				return PROTO_ERROR;
			string_init_set_str(c->payload.load_world.name, name);
		} break;
		case SRPC_ENTITY_ATTACK:
			c->payload.entity_attack.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.entity_attack.pos);
			break;
		case SRPC_PLAYER_ATTACK: {
			uint16_t target = wire_get_u16(r);
			/* TODO(network): map the net id to a server player id */
			c->payload.player_attack.target_player_id
				= target > 0xFF ? 0xFF : (uint8_t)target;
			c->payload.player_attack.by_slot = wire_get_bool(r);
		} break;
		case SRPC_HOTBAR_SLOT:
			c->payload.hotbar_slot.slot = wire_get_u16(r);
			break;
		case SRPC_BLOCK_PLACE:
			c->payload.block_place.x = wire_get_i32(r);
			c->payload.block_place.y = wire_get_i32(r);
			c->payload.block_place.z = wire_get_i32(r);
			c->payload.block_place.side = (enum side)wire_get_u8(r);
			c->payload.block_place.player_x = wire_get_f64(r);
			c->payload.block_place.player_y = wire_get_f64(r);
			c->payload.block_place.player_z = wire_get_f64(r);
			c->payload.block_place.hit_x = wire_get_f32(r);
			c->payload.block_place.hit_y = wire_get_f32(r);
			c->payload.block_place.hit_z = wire_get_f32(r);
			c->payload.block_place.placement_id = wire_get_u32(r);
			break;
		case SRPC_BLOCK_PLACE_REJECT:
			c->payload.block_place_reject.x = wire_get_i32(r);
			c->payload.block_place_reject.y = wire_get_i32(r);
			c->payload.block_place_reject.z = wire_get_i32(r);
			c->payload.block_place_reject.placement_id = wire_get_u32(r);
			break;
		case SRPC_BLOCK_DIG:
			c->payload.block_dig.finished = wire_get_bool(r);
			c->payload.block_dig.x = wire_get_i32(r);
			c->payload.block_dig.y = wire_get_i32(r);
			c->payload.block_dig.z = wire_get_i32(r);
			c->payload.block_dig.side = (enum side)wire_get_u8(r);
			break;
		case SRPC_WINDOW_CLICK:
			c->payload.window_click.window = wire_get_u8(r);
			c->payload.window_click.slot = wire_get_u8(r);
			c->payload.window_click.right_click = wire_get_bool(r);
			c->payload.window_click.action_id = wire_get_u16(r);
			break;
		case SRPC_WINDOW_CLOSE:
			c->payload.window_close.window = wire_get_u8(r);
			break;
		case SRPC_SET_GAMEMODE:
			c->payload.set_gamemode.toggle = wire_get_bool(r);
			break;
		case SRPC_CREATIVE_PICK_BLOCK:
			c->payload.creative_pick_block.block_id = wire_get_u16(r);
			break;
		case SRPC_CREATIVE_SET_PICKED:
			c->payload.creative_set_picked.item_id = wire_get_u16(r);
			break;
		case SRPC_CREATIVE_SET_PICKED_STACK:
			r_item(r, &c->payload.creative_set_picked_stack.item);
			break;
		case SRPC_CREATIVE_SAVED_SLOT:
			c->payload.creative_saved_slot.slot = wire_get_u8(r);
			r_item(r, &c->payload.creative_saved_slot.item);
			break;
		case SRPC_CREATIVE_HOTBAR_PRESET:
			c->payload.creative_hotbar_preset.row = wire_get_u8(r);
			c->payload.creative_hotbar_preset.save = wire_get_bool(r);
			break;
		case SRPC_BOAT_CONTROL:
			c->payload.boat_control.entity_id = wire_get_u32(r);
			c->payload.boat_control.forward = wire_get_i8(r);
			c->payload.boat_control.turn = wire_get_i8(r);
			c->payload.boat_control.dismount = wire_get_bool(r);
			c->payload.boat_control.powered = wire_get_bool(r);
			break;
		case SRPC_PLAYER_ANIMATION:
			c->payload.player_animation.digging = wire_get_bool(r);
			break;
		case SRPC_ENTITY_IGNITE:
			c->payload.entity_ignite.entity_id = wire_get_u32(r);
			break;
		case SRPC_CLIENT_SETTINGS:
			c->payload.client_settings.view_distance = wire_get_u8(r);
			c->payload.client_settings.num_local_players = wire_get_u8(r);
			c->payload.client_settings.no_damage = wire_get_bool(r);
			wire_get_str(r, c->payload.client_settings.name,
						 sizeof(c->payload.client_settings.name));
			break;
		case SRPC_SERVER_CONFIG:
			c->payload.server_config.chunk_build_per_tick = wire_get_i32(r);
			c->payload.server_config.chunk_build_budget_ms = wire_get_i32(r);
			break;
		case SRPC_CHUNK_ACK:
			c->payload.chunk_ack.count = wire_get_u16(r);
			break;
		case SRPC_VEHICLE_STATE:
			c->payload.vehicle_state.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.vehicle_state.pos);
			c->payload.vehicle_state.yaw = wire_get_f32(r);
			c->payload.vehicle_state.ridden = wire_get_bool(r);
			r_vec3(r, c->payload.vehicle_state.rider_off);
			break;
		case SRPC_UNLOAD_WORLD:
		case SRPC_TOGGLE_PAUSE:
		case SRPC_CREATIVE_SAVED_REQUEST:
		case SRPC_ITEM_USE:
			break;
		default:
			return PROTO_ERROR;
	}

	return r->err ? PROTO_ERROR : PROTO_OK;
}

/* ----------------------------------------------------------- client RPCs */

static bool w_chunk(struct wire_buf* b, const struct client_rpc* c) {
	w_dim(b, c->payload.chunk.dimension);
	wire_i32(b, c->payload.chunk.x);
	wire_i32(b, c->payload.chunk.y);
	wire_i32(b, c->payload.chunk.z);
	wire_i32(b, c->payload.chunk.sx);
	wire_i32(b, c->payload.chunk.sy);
	wire_i32(b, c->payload.chunk.sz);

	size_t n = (size_t)c->payload.chunk.sx * (size_t)c->payload.chunk.sy
		* (size_t)c->payload.chunk.sz;
	size_t raw_len = n * 5 / 2;
	if(raw_len > PROTO_CHUNK_MAX_RAW)
		return false;

	/* The four arrays usually share one transfer block, but copy them into a
	 * contiguous scratch block so separate allocations work too. */
	static uint8_t raw[PROTO_CHUNK_MAX_RAW];
	memcpy(raw, c->payload.chunk.ids, n);
	memcpy(raw + n, c->payload.chunk.metadata, n / 2);
	memcpy(raw + n + n / 2, c->payload.chunk.lighting_sky, n / 2);
	memcpy(raw + n * 2, c->payload.chunk.lighting_torch, n / 2);

	uLongf comp_len = compressBound((uLong)raw_len);
	wire_u32(b, (uint32_t)raw_len);
	size_t len_pos = b->len;
	wire_u32(b, 0); /* compressed size, patched below */
	uint8_t* out = wire_reserve(b, comp_len);
	if(!out)
		return false;
	if(compress2(out, &comp_len, raw, (uLong)raw_len, Z_BEST_SPEED) != Z_OK)
		return false;
	b->len = (size_t)(out - b->data) + comp_len; /* trim unused bound */

	wire_put_u32_at(b->data + len_pos, (uint32_t)comp_len);
	return true;
}

static enum proto_result r_chunk(struct wire_reader* r, struct client_rpc* c,
								 uint8_t* (*alloc)(void),
								 void (*release)(uint8_t*)) {
	c->payload.chunk.dimension = r_dim(r);
	c->payload.chunk.x = wire_get_i32(r);
	c->payload.chunk.y = wire_get_i32(r);
	c->payload.chunk.z = wire_get_i32(r);
	c->payload.chunk.sx = wire_get_i32(r);
	c->payload.chunk.sy = wire_get_i32(r);
	c->payload.chunk.sz = wire_get_i32(r);
	uint32_t raw_len = wire_get_u32(r);
	uint32_t comp_len = wire_get_u32(r);
	const uint8_t* comp = wire_get_view(r, comp_len);
	if(r->err || !comp)
		return PROTO_ERROR;

	int32_t sx = c->payload.chunk.sx, sy = c->payload.chunk.sy,
			sz = c->payload.chunk.sz;
	if(sx <= 0 || sy <= 0 || sz <= 0 || sx > 16 || sy > 128 || sz > 16)
		return PROTO_ERROR;
	size_t n = (size_t)sx * (size_t)sy * (size_t)sz;
	if(n % 2 || raw_len != n * 5 / 2 || raw_len > PROTO_CHUNK_MAX_RAW)
		return PROTO_ERROR;

	uint8_t* buf = alloc ? alloc() : NULL;
	if(!buf)
		return PROTO_RETRY;

	uLongf out_len = raw_len;
	if(uncompress(buf, &out_len, comp, comp_len) != Z_OK
	   || out_len != raw_len) {
		if(release)
			release(buf);
		return PROTO_ERROR;
	}

	c->payload.chunk.ids = buf;
	c->payload.chunk.metadata = buf + n;
	c->payload.chunk.lighting_sky = buf + n + n / 2;
	c->payload.chunk.lighting_torch = buf + n * 2;
	return PROTO_OK;
}

bool proto_write_client_rpc(struct wire_buf* b, const struct client_rpc* c,
							uint16_t net_player_id) {
	wire_u8(b, (uint8_t)c->type);
	wire_u16(b, net_player_id);

	switch(c->type) {
		case CRPC_CHUNK:
			if(!w_chunk(b, c))
				return false;
			break;
		case CRPC_UNLOAD_CHUNK:
			w_dim(b, c->payload.unload_chunk.dimension);
			wire_i32(b, c->payload.unload_chunk.x);
			wire_i32(b, c->payload.unload_chunk.z);
			break;
		case CRPC_INVENTORY_SLOT:
			wire_u8(b, c->payload.inventory_slot.window);
			wire_u8(b, c->payload.inventory_slot.slot);
			w_item(b, &c->payload.inventory_slot.item);
			break;
		case CRPC_PLAYER_POS:
			w_vec3(b, c->payload.player_pos.position);
			wire_f32(b, c->payload.player_pos.rotation[0]);
			wire_f32(b, c->payload.player_pos.rotation[1]);
			w_dim(b, c->payload.player_pos.dimension);
			wire_bool(b, c->payload.player_pos.teleport);
			break;
		case CRPC_TIME_SET:
			wire_u64(b, c->payload.time_set);
			break;
		case CRPC_WORLD_RESET:
			w_dim(b, c->payload.world_reset.dimension);
			wire_u32(b, c->payload.world_reset.local_entity);
			break;
		case CRPC_SET_BLOCK:
			wire_i32(b, c->payload.set_block.x);
			wire_i32(b, c->payload.set_block.y);
			wire_i32(b, c->payload.set_block.z);
			w_block(b, &c->payload.set_block.block);
			w_dim(b, c->payload.set_block.dimension);
			wire_u32(b, c->payload.set_block.placement_id);
			wire_u16(b, c->payload.set_block.placement_player_id);
			wire_bool(b, c->payload.set_block.suppress_block_particles);
			break;
		case CRPC_WINDOW_TRANSACTION:
			wire_u8(b, c->payload.window_transaction.window);
			wire_u16(b, c->payload.window_transaction.action_id);
			wire_bool(b, c->payload.window_transaction.accepted);
			break;
		case CRPC_SPAWN_ITEM:
			wire_u32(b, c->payload.spawn_item.entity_id);
			w_item(b, &c->payload.spawn_item.item);
			w_vec3(b, c->payload.spawn_item.pos);
			w_vec3(b, c->payload.spawn_item.vel);
			w_dim(b, c->payload.spawn_item.dimension);
			break;
		case CRPC_PICKUP_ITEM:
			wire_u32(b, c->payload.pickup_item.entity_id);
			wire_u32(b, c->payload.pickup_item.collector_id);
			break;
		case CRPC_ENTITY_DESTROY:
			wire_u32(b, c->payload.entity_destroy.entity_id);
			break;
		case CRPC_ENTITY_MOVE:
			wire_u32(b, c->payload.entity_move.entity_id);
			w_vec3(b, c->payload.entity_move.pos);
			break;
		case CRPC_OPEN_WINDOW:
			wire_u8(b, c->payload.window_open.window);
			wire_u8(b, (uint8_t)c->payload.window_open.type);
			wire_u8(b, c->payload.window_open.slot_count);
			break;
		case CRPC_FURNACE_STATE:
			wire_u8(b, c->payload.furnace_state.window);
			wire_u16(b, c->payload.furnace_state.burn_time);
			wire_u16(b, c->payload.furnace_state.burn_total);
			wire_u16(b, c->payload.furnace_state.cook_time);
			wire_u16(b, c->payload.furnace_state.cook_total);
			break;
		case CRPC_PLAYER_SET_HEALTH:
			wire_i16(b, c->payload.player_set_health.health);
			break;
		case CRPC_PLAYER_SET_FOOD:
			wire_u8(b, c->payload.player_set_food.food);
			wire_f32(b, c->payload.player_set_food.saturation);
			break;
		case CRPC_SPAWN_MONSTER:
			wire_u32(b, c->payload.spawn_monster.entity_id);
			wire_i32(b, c->payload.spawn_monster.monster_id);
			w_vec3(b, c->payload.spawn_monster.pos);
			w_dim(b, c->payload.spawn_monster.dimension);
			break;
		case CRPC_SPAWN_MINECART:
			wire_u32(b, c->payload.spawn_minecart.entity_id);
			w_vec3(b, c->payload.spawn_minecart.pos);
			break;
		case CRPC_SPAWN_BOAT:
			wire_u32(b, c->payload.spawn_boat.entity_id);
			w_vec3(b, c->payload.spawn_boat.pos);
			wire_f32(b, c->payload.spawn_boat.yaw);
			break;
		case CRPC_SPAWN_FISHING_HOOK:
			wire_u32(b, c->payload.spawn_fishing_hook.entity_id);
			wire_u32(b, c->payload.spawn_fishing_hook.owner_id);
			w_vec3(b, c->payload.spawn_fishing_hook.pos);
			wire_f32(b, c->payload.spawn_fishing_hook.vel_x);
			wire_f32(b, c->payload.spawn_fishing_hook.vel_y);
			wire_f32(b, c->payload.spawn_fishing_hook.vel_z);
			break;
		case CRPC_FISHING_BITE:
			wire_u32(b, c->payload.fishing_bite.entity_id);
			break;
		case CRPC_SPAWN_POINT:
			wire_i32(b, c->payload.spawn_point.x);
			wire_i32(b, c->payload.spawn_point.z);
			break;
		case CRPC_GAMEMODE:
			wire_bool(b, c->payload.gamemode.creative);
			break;
		case CRPC_CREATIVE_SAVED_SLOT:
			wire_u8(b, c->payload.creative_saved_slot.slot);
			w_item(b, &c->payload.creative_saved_slot.item);
			break;
		case CRPC_PLAYER_ANIMATION:
			/* TODO(network): this is a server player id -> net id */
			wire_u16(b, c->payload.player_animation.player_id);
			wire_bool(b, c->payload.player_animation.digging);
			break;
		case CRPC_PLAYER_KNOCKBACK:
			w_vec3(b, c->payload.player_knockback.vel);
			break;
		case CRPC_PLAY_SOUND:
			wire_u8(b, c->payload.play_sound.kind);
			wire_u16(b, c->payload.play_sound.id);
			wire_bool(b, c->payload.play_sound.positional);
			w_vec3(b, c->payload.play_sound.pos);
			wire_f32(b, c->payload.play_sound.volume);
			break;
		case CRPC_ENTITY_HURT:
			wire_u32(b, c->payload.entity_hurt.entity_id);
			break;
		case CRPC_PORTAL_TICKS:
			wire_i16(b, c->payload.portal_ticks.ticks);
			break;
		case CRPC_ENTITY_DEATH:
			wire_u32(b, c->payload.entity_death.entity_id);
			break;
		case CRPC_PARTICLES:
			wire_u8(b, c->payload.particles.kind);
			w_vec3(b, c->payload.particles.pos);
			wire_f32(b, c->payload.particles.intensity);
			w_dim(b, c->payload.particles.dimension);
			break;
		case CRPC_SPAWN_PLAYER:
			wire_u32(b, c->payload.spawn_player.entity_id);
			wire_u16(b, c->payload.spawn_player.slot);
			wire_str(b, c->payload.spawn_player.name);
			w_vec3(b, c->payload.spawn_player.pos);
			wire_f32(b, c->payload.spawn_player.yaw);
			wire_f32(b, c->payload.spawn_player.pitch);
			w_dim(b, c->payload.spawn_player.dimension);
			break;
		case CRPC_PLAYER_MOVE:
			wire_u32(b, c->payload.player_move.entity_id);
			w_vec3(b, c->payload.player_move.pos);
			wire_f32(b, c->payload.player_move.yaw);
			wire_f32(b, c->payload.player_move.pitch);
			break;
		case CRPC_PLAYER_EQUIP:
			wire_u32(b, c->payload.player_equip.entity_id);
			w_item(b, &c->payload.player_equip.held);
			for(int i = 0; i < 4; i++)
				w_item(b, &c->payload.player_equip.armor[i]);
			break;
		case CRPC_VEHICLE_STATE:
			wire_u32(b, c->payload.vehicle_state.entity_id);
			w_vec3(b, c->payload.vehicle_state.pos);
			wire_f32(b, c->payload.vehicle_state.yaw);
			wire_bool(b, c->payload.vehicle_state.ridden);
			wire_u16(b, c->payload.vehicle_state.rider_slot);
			w_vec3(b, c->payload.vehicle_state.rider_off);
			break;
		/* no payload */
		case CRPC_WORLD_LOADED:
		case CRPC_PORTAL_LOADING:
			break;
	}

	return !b->oom;
}

enum proto_result proto_read_client_rpc(struct wire_reader* r,
										struct client_rpc* c,
										uint16_t* net_player_id,
										uint8_t* (*alloc)(void),
										void (*release)(uint8_t*)) {
	memset(c, 0, sizeof(*c));
	uint8_t type = wire_get_u8(r);
	*net_player_id = wire_get_u16(r);
	c->type = (enum client_rpc_type)type;

	switch(c->type) {
		case CRPC_CHUNK:
			return r_chunk(r, c, alloc, release);
		case CRPC_UNLOAD_CHUNK:
			c->payload.unload_chunk.dimension = r_dim(r);
			c->payload.unload_chunk.x = wire_get_i32(r);
			c->payload.unload_chunk.z = wire_get_i32(r);
			break;
		case CRPC_INVENTORY_SLOT:
			c->payload.inventory_slot.window = wire_get_u8(r);
			c->payload.inventory_slot.slot = wire_get_u8(r);
			r_item(r, &c->payload.inventory_slot.item);
			break;
		case CRPC_PLAYER_POS:
			r_vec3(r, c->payload.player_pos.position);
			c->payload.player_pos.rotation[0] = wire_get_f32(r);
			c->payload.player_pos.rotation[1] = wire_get_f32(r);
			c->payload.player_pos.dimension = r_dim(r);
			c->payload.player_pos.teleport = wire_get_bool(r);
			break;
		case CRPC_TIME_SET:
			c->payload.time_set = wire_get_u64(r);
			break;
		case CRPC_WORLD_RESET:
			c->payload.world_reset.dimension = r_dim(r);
			c->payload.world_reset.local_entity = wire_get_u32(r);
			break;
		case CRPC_SET_BLOCK: {
			c->payload.set_block.x = wire_get_i32(r);
			c->payload.set_block.y = wire_get_i32(r);
			c->payload.set_block.z = wire_get_i32(r);
			r_block(r, &c->payload.set_block.block);
			c->payload.set_block.dimension = r_dim(r);
			c->payload.set_block.placement_id = wire_get_u32(r);
			uint16_t pp = wire_get_u16(r);
			c->payload.set_block.placement_player_id
				= pp > 0xFF ? 0xFF : (uint8_t)pp;
			c->payload.set_block.suppress_block_particles = wire_get_bool(r);
		} break;
		case CRPC_WINDOW_TRANSACTION:
			c->payload.window_transaction.window = wire_get_u8(r);
			c->payload.window_transaction.action_id = wire_get_u16(r);
			c->payload.window_transaction.accepted = wire_get_bool(r);
			break;
		case CRPC_SPAWN_ITEM:
			c->payload.spawn_item.entity_id = wire_get_u32(r);
			r_item(r, &c->payload.spawn_item.item);
			r_vec3(r, c->payload.spawn_item.pos);
			r_vec3(r, c->payload.spawn_item.vel);
			c->payload.spawn_item.dimension = r_dim(r);
			break;
		case CRPC_PICKUP_ITEM:
			c->payload.pickup_item.entity_id = wire_get_u32(r);
			c->payload.pickup_item.collector_id = wire_get_u32(r);
			break;
		case CRPC_ENTITY_DESTROY:
			c->payload.entity_destroy.entity_id = wire_get_u32(r);
			break;
		case CRPC_ENTITY_MOVE:
			c->payload.entity_move.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.entity_move.pos);
			break;
		case CRPC_OPEN_WINDOW:
			c->payload.window_open.window = wire_get_u8(r);
			c->payload.window_open.type = (enum window_type)wire_get_u8(r);
			c->payload.window_open.slot_count = wire_get_u8(r);
			break;
		case CRPC_FURNACE_STATE:
			c->payload.furnace_state.window = wire_get_u8(r);
			c->payload.furnace_state.burn_time = wire_get_u16(r);
			c->payload.furnace_state.burn_total = wire_get_u16(r);
			c->payload.furnace_state.cook_time = wire_get_u16(r);
			c->payload.furnace_state.cook_total = wire_get_u16(r);
			break;
		case CRPC_PLAYER_SET_HEALTH:
			c->payload.player_set_health.health = wire_get_i16(r);
			break;
		case CRPC_PLAYER_SET_FOOD:
			c->payload.player_set_food.food = wire_get_u8(r);
			c->payload.player_set_food.saturation = wire_get_f32(r);
			break;
		case CRPC_SPAWN_MONSTER:
			c->payload.spawn_monster.entity_id = wire_get_u32(r);
			c->payload.spawn_monster.monster_id = wire_get_i32(r);
			r_vec3(r, c->payload.spawn_monster.pos);
			c->payload.spawn_monster.dimension = r_dim(r);
			break;
		case CRPC_SPAWN_MINECART:
			c->payload.spawn_minecart.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.spawn_minecart.pos);
			break;
		case CRPC_SPAWN_BOAT:
			c->payload.spawn_boat.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.spawn_boat.pos);
			c->payload.spawn_boat.yaw = wire_get_f32(r);
			break;
		case CRPC_SPAWN_FISHING_HOOK:
			c->payload.spawn_fishing_hook.entity_id = wire_get_u32(r);
			c->payload.spawn_fishing_hook.owner_id = wire_get_u32(r);
			r_vec3(r, c->payload.spawn_fishing_hook.pos);
			c->payload.spawn_fishing_hook.vel_x = wire_get_f32(r);
			c->payload.spawn_fishing_hook.vel_y = wire_get_f32(r);
			c->payload.spawn_fishing_hook.vel_z = wire_get_f32(r);
			break;
		case CRPC_FISHING_BITE:
			c->payload.fishing_bite.entity_id = wire_get_u32(r);
			break;
		case CRPC_SPAWN_POINT:
			c->payload.spawn_point.x = wire_get_i32(r);
			c->payload.spawn_point.z = wire_get_i32(r);
			break;
		case CRPC_GAMEMODE:
			c->payload.gamemode.creative = wire_get_bool(r);
			break;
		case CRPC_CREATIVE_SAVED_SLOT:
			c->payload.creative_saved_slot.slot = wire_get_u8(r);
			r_item(r, &c->payload.creative_saved_slot.item);
			break;
		case CRPC_PLAYER_ANIMATION: {
			uint16_t p = wire_get_u16(r);
			c->payload.player_animation.player_id = p > 0xFF ? 0xFF : (uint8_t)p;
			c->payload.player_animation.digging = wire_get_bool(r);
		} break;
		case CRPC_PLAYER_KNOCKBACK:
			r_vec3(r, c->payload.player_knockback.vel);
			break;
		case CRPC_PLAY_SOUND:
			c->payload.play_sound.kind = wire_get_u8(r);
			c->payload.play_sound.id = wire_get_u16(r);
			c->payload.play_sound.positional = wire_get_bool(r);
			r_vec3(r, c->payload.play_sound.pos);
			c->payload.play_sound.volume = wire_get_f32(r);
			break;
		case CRPC_ENTITY_HURT:
			c->payload.entity_hurt.entity_id = wire_get_u32(r);
			break;
		case CRPC_PORTAL_TICKS:
			c->payload.portal_ticks.ticks = wire_get_i16(r);
			break;
		case CRPC_ENTITY_DEATH:
			c->payload.entity_death.entity_id = wire_get_u32(r);
			break;
		case CRPC_PARTICLES:
			c->payload.particles.kind = wire_get_u8(r);
			r_vec3(r, c->payload.particles.pos);
			c->payload.particles.intensity = wire_get_f32(r);
			c->payload.particles.dimension = r_dim(r);
			break;
		case CRPC_SPAWN_PLAYER:
			c->payload.spawn_player.entity_id = wire_get_u32(r);
			c->payload.spawn_player.slot = wire_get_u16(r);
			wire_get_str(r, c->payload.spawn_player.name,
						 sizeof(c->payload.spawn_player.name));
			r_vec3(r, c->payload.spawn_player.pos);
			c->payload.spawn_player.yaw = wire_get_f32(r);
			c->payload.spawn_player.pitch = wire_get_f32(r);
			c->payload.spawn_player.dimension = r_dim(r);
			break;
		case CRPC_PLAYER_MOVE:
			c->payload.player_move.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.player_move.pos);
			c->payload.player_move.yaw = wire_get_f32(r);
			c->payload.player_move.pitch = wire_get_f32(r);
			break;
		case CRPC_PLAYER_EQUIP:
			c->payload.player_equip.entity_id = wire_get_u32(r);
			r_item(r, &c->payload.player_equip.held);
			for(int i = 0; i < 4; i++)
				r_item(r, &c->payload.player_equip.armor[i]);
			break;
		case CRPC_VEHICLE_STATE:
			c->payload.vehicle_state.entity_id = wire_get_u32(r);
			r_vec3(r, c->payload.vehicle_state.pos);
			c->payload.vehicle_state.yaw = wire_get_f32(r);
			c->payload.vehicle_state.ridden = wire_get_bool(r);
			c->payload.vehicle_state.rider_slot = wire_get_u16(r);
			r_vec3(r, c->payload.vehicle_state.rider_off);
			break;
		case CRPC_WORLD_LOADED:
		case CRPC_PORTAL_LOADING:
			break;
		default:
			return PROTO_ERROR;
	}

	return r->err ? PROTO_ERROR : PROTO_OK;
}
