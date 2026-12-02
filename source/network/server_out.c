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

#include "server_out.h"

static volatile svout_remote_fn remote_send = NULL;
static volatile svout_fanout_fn fanout = NULL;
static volatile bool local_enabled = true;

void svout_set_local(bool enabled) {
	local_enabled = enabled;
}

void svout_set_fanout(svout_fanout_fn fn) {
	fanout = fn;
}

void svout_set_remote(svout_remote_fn fn) {
	remote_send = fn;
}

enum svout_route svout_route_of(const struct client_rpc* call) {
	switch(call->type) {
		/* the host's own chunk stream; remote clients get theirs from the
		 * per-connection replication */
		case CRPC_CHUNK:
		case CRPC_UNLOAD_CHUNK:
			return SVOUT_ROUTE_LOCAL;

		/* state of one player */
		case CRPC_INVENTORY_SLOT:
		case CRPC_PLAYER_POS:
		case CRPC_WORLD_RESET:
		case CRPC_WINDOW_TRANSACTION:
		case CRPC_OPEN_WINDOW:
		case CRPC_FURNACE_STATE:
		case CRPC_PLAYER_SET_HEALTH:
		case CRPC_PLAYER_SET_FOOD:
		case CRPC_SPAWN_POINT:
		case CRPC_WORLD_LOADED:
		case CRPC_GAMEMODE:
		case CRPC_CREATIVE_SAVED_SLOT:
		case CRPC_PORTAL_LOADING:
		case CRPC_PLAYER_KNOCKBACK:
		case CRPC_PORTAL_TICKS:
			return SVOUT_ROUTE_PLAYER;

		case CRPC_PLAY_SOUND:
			return call->payload.play_sound.positional ? SVOUT_ROUTE_ALL
													   : SVOUT_ROUTE_PLAYER;

		/* shared world state */
		case CRPC_TIME_SET:
		case CRPC_SET_BLOCK:
		case CRPC_SPAWN_ITEM:
		case CRPC_PICKUP_ITEM:
		case CRPC_ENTITY_DESTROY:
		case CRPC_ENTITY_MOVE:
		case CRPC_SPAWN_MONSTER:
		case CRPC_SPAWN_MINECART:
		case CRPC_SPAWN_BOAT:
		case CRPC_SPAWN_FISHING_HOOK:
		case CRPC_FISHING_BITE: /* matched by hook entity id */
		case CRPC_PLAYER_ANIMATION:
		case CRPC_ENTITY_HURT:
		case CRPC_ENTITY_DEATH:
		case CRPC_PARTICLES:
		case CRPC_SPAWN_PLAYER:
		case CRPC_PLAYER_MOVE:
		case CRPC_PLAYER_EQUIP:
		case CRPC_VEHICLE_STATE:
			return SVOUT_ROUTE_ALL;
	}
	return SVOUT_ROUTE_ALL;
}

static uint16_t svout_target(const struct client_rpc* call) {
#ifdef SPLITSCREEN
	return call->player_id;
#else
	(void)call;
	return 0;
#endif
}

static bool svout_deliver(struct client_rpc* call, bool block) {
	enum svout_route route = svout_route_of(call);
	uint16_t slot = svout_target(call);
	svout_remote_fn remote = remote_send;
	bool ok = true;

	bool to_local = route != SVOUT_ROUTE_PLAYER || slot < SVOUT_LOCAL_SLOTS;
	if(to_local && !local_enabled) {
		/* no local client: give the chunk transfer block back */
		if(call->type == CRPC_CHUNK)
			clin_chunk_buf_return(call->payload.chunk.ids);
	} else if(to_local) {
		if(block)
			clin_rpc_send(call);
		else
			ok = clin_rpc_try_send(call);
	}

	if(remote) {
		svout_fanout_fn fan = fanout;
		if(route == SVOUT_ROUTE_ALL && !(fan && fan(call, block)))
			remote(SVOUT_BROADCAST, call, block);
		else if(route == SVOUT_ROUTE_PLAYER && slot >= SVOUT_LOCAL_SLOTS)
			ok = remote(slot, call, block);
	}

	return ok;
}

void svout_rpc_send(struct client_rpc* call) {
	assert(call);
	svout_deliver(call, true);
}

bool svout_rpc_try_send(struct client_rpc* call) {
	assert(call);
	return svout_deliver(call, false);
}
