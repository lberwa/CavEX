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

#ifndef SERVER_INTERFACE_H
#define SERVER_INTERFACE_H

#include "../world.h"
#include "../m-lib/m-string.h"
#include <stdbool.h>
#include <stdint.h>

/* local slots of one client (= SVOUT_LOCAL_SLOTS) and the save key of each
 * ("p_" + player id) */
#define SRPC_LOCAL_SLOTS 4
#define SRPC_PLAYER_KEY_LEN 20

#define MAX_PLAYER_HEALTH 160
#define HEALTH_PER_HEART 16
#define MAX_PLAYER_FOOD 20

enum server_rpc_type {
	SRPC_PLAYER_POS,
	SRPC_LOAD_WORLD,
	SRPC_ENTITY_ATTACK,
	SRPC_PLAYER_ATTACK,
	SRPC_UNLOAD_WORLD,
	SRPC_HOTBAR_SLOT,
	SRPC_BLOCK_PLACE,
	SRPC_BLOCK_PLACE_REJECT,
	SRPC_BLOCK_DIG,
	SRPC_WINDOW_CLICK,
	SRPC_WINDOW_CLOSE,
	SRPC_TOGGLE_PAUSE,
	SRPC_SET_GAMEMODE,
	SRPC_CREATIVE_PICK_BLOCK,
	SRPC_CREATIVE_SET_PICKED,
	SRPC_CREATIVE_SET_PICKED_STACK,
	SRPC_CREATIVE_SAVED_REQUEST,
	SRPC_CREATIVE_SAVED_SLOT,
	SRPC_CREATIVE_HOTBAR_PRESET,
	SRPC_BOAT_CONTROL,
	SRPC_ITEM_USE, /* right-click use with no block/entity target (e.g. milk) */
	SRPC_PLAYER_ANIMATION,
	SRPC_ENTITY_IGNITE, /* light a creeper's fuse with flint and steel */
	SRPC_CLIENT_SETTINGS, /* per-player client settings, sent on change */
	SRPC_SERVER_CONFIG,   /* host-only server tuning (ignored from remote) */
	SRPC_VEHICLE_STATE,   /* rider reports its boat/minecart (10 Hz) */
	SRPC_CHUNK_ACK,       /* remote client imported N chunks (flow control) */
	/* internal, sent by the network host thread only (never on the wire) */
	SRPC_PLAYER_JOIN,  /* remote player got slot player_id */
	SRPC_PLAYER_LEAVE, /* remote player in slot player_id disconnected */
};

#ifdef SPLITSCREEN
#define RPC_PLAYER_ID(pid) .player_id = (uint8_t)(pid),
#else
#define RPC_PLAYER_ID(pid)
#endif

struct server_rpc {
	enum server_rpc_type type;
#ifdef SPLITSCREEN
	uint8_t player_id;
#endif
	union {
		struct {
			double x, y, z;
			float rx, ry;
			float vel_y;
			bool sprinting;
			bool flying;
		} player_pos;
		struct {
			// Server-authoritative boat control, sent each tick by the riding
			// client. forward/turn are -1/0/+1; dismount clears the rider;
			// powered latches the motor (rider holds the motor item).
			uint32_t entity_id;
			int forward;
			int turn;
			bool dismount;
			bool powered;
		} boat_control;
		struct {
			string_t name;
			bool find_spawn; /* new world: place spawn on solid ground */
			uint8_t num_players; /* local players of this client (0 = keep) */
			/* save key per local slot, "" = nothing is saved for it */
			char player_keys[SRPC_LOCAL_SLOTS][SRPC_PLAYER_KEY_LEN];
		} load_world;
		struct {
			uint8_t view_distance;     /* requested view distance in chunks */
			uint8_t num_local_players; /* split-screen players of this client */
			bool no_damage;            /* debug fast-move: disable damage */
			char name[17];             /* player name (local players only) */
		} client_settings;
		struct {
			int chunk_build_per_tick;
			int chunk_build_budget_ms;
		} server_config;
		struct {
			uint16_t count;
		} chunk_ack;
		struct {
			uint32_t entity_id;
			float pos[3];
			float yaw;
			bool ridden; /* false: the rider just got off */
			float rider_off[3]; /* rider eye position - vehicle position */
		} vehicle_state;
		struct {
			uint32_t conn_id; /* players of one connection share chunks */
			char name[17];
			char key[24]; /* save file key (console id [+ "_2" ...]) */
		} player_join;
		struct {
			w_coord_t x, y, z;
			enum side side;
			/* Position at the moment the client pressed place. */
			double player_x, player_y, player_z;
			/* Exact ray/block intersection, used for quadrant-sensitive blocks. */
			float hit_x, hit_y, hit_z;
			uint32_t placement_id;
		} block_place;
		struct {
			w_coord_t x, y, z;
			uint32_t placement_id;
		} block_place_reject;
		struct {
			bool finished;
			w_coord_t x, y, z;
			enum side side;
		} block_dig;
		struct {
			size_t slot;
		} hotbar_slot;
		struct {
			uint8_t window;
			uint8_t slot;
			bool right_click;
			uint16_t action_id;
		} window_click;
		struct {
			uint8_t window;
		} window_close;
		struct {
			uint32_t entity_id;
			/* Client-side position of the entity. Minecarts and boats are
			 * simulated on the client (no server->client entity sync yet), so
			 * the server uses this for the drop position. */
			float pos[3];
		} entity_attack;
		struct {
			uint32_t entity_id;
		} entity_ignite;
		struct {
			uint8_t target_player_id;
			/* false: target is a local split-screen index of the sender,
			 * true: target is a server slot (remote player entity) */
			bool by_slot;
		} player_attack;
		struct {
			bool toggle;
		} set_gamemode;
		struct {
			uint16_t block_id;
		} creative_pick_block;
		struct {
			uint16_t item_id;
		} creative_set_picked;
		struct {
			struct item_data item;
		} creative_set_picked_stack;
		struct {
			uint8_t slot;
			struct item_data item;
		} creative_saved_slot;
		struct {
			uint8_t row;
			bool save;
		} creative_hotbar_preset;
		struct {
			bool digging;
		} player_animation;
	} payload;
};

void svin_init(void);
void svin_process_messages(void (*process)(struct server_rpc*, void*),
						   void* user, bool block);
bool svin_rpc_try_send(struct server_rpc* call);
void svin_rpc_send(struct server_rpc* call);

/* Always into the in-process server inbox, ignoring a redirect (used by the
 * network host thread to feed remote players' RPCs to the local server). */
bool svin_local_try_send(struct server_rpc* call);
void svin_local_send(struct server_rpc* call);

/* While connected to a remote server, every svin_rpc_* call goes to fn
 * instead of the local server (NULL = back to the local server). fn must
 * copy the call. */
typedef bool (*svin_redirect_fn)(const struct server_rpc* call, bool block);
void svin_set_redirect(svin_redirect_fn fn);

#endif
