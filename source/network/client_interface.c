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

#ifdef PLATFORM_PC
#include "../particle.h"
#endif

#include <stdio.h>


#include "client_interface.h"

#ifdef BLOCK_LAT_DEBUG
#define BLOCK_LAT_PRINTF(...) printf(__VA_ARGS__)
#else
#define BLOCK_LAT_PRINTF(...)
#endif
#ifdef CAVEX_DEBUG_BLOCK_PLACEMENT
#define BLOCK_PLACE_CLIENT_PRINTF(...) printf(__VA_ARGS__)
#else
#define BLOCK_PLACE_CLIENT_PRINTF(...) ((void)0)
#endif
#include "../game/game_state.h"
#include "../game/gui/screen_inventory_creative.h"
#include "../particle.h"
#include "../platform/thread.h"
#include "../sound/sound.h"
#include "../sound/block_sound.h"
#include "server_interface.h"
#include "server_local.h"
#include "identity.h"
#include "net_client.h"
#include "server_out.h"

#define CHUNK_STREAM_LOG(...) ((void)0)

#define RPC_INBOX_SIZE 256
static struct client_rpc rpc_msg[RPC_INBOX_SIZE];
static struct thread_channel clin_inbox;
static struct thread_channel clin_empty_msg;

/* ---- Chunk-Transfer-Puffer-Pool --------------------------------------------
 * Pro geladenem Chunk fuellt der SERVER-Thread 4 Puffer (ids 32K | metadata 16K
 * | sky 16K | torch 16K = 80K) und der CLIENT-Thread gibt sie nach dem Import
 * frei. Frueher malloc/free -> cross-thread Churn, der den newlib-Heap
 * fragmentiert (MEM2 blutet beim Laufen, obwohl der Working-Set konstant ist).
 * Jetzt ein fester Satz 80K-Bloecke, thread-sicher ueber einen tchannel
 * vergeben/zurueckgegeben -> null Churn. Ein Block ist zusammenhaengend, ids
 * liegt am Blockanfang -> der Client gibt ueber den ids-Zeiger zurueck. */
#define CHUNK_XFER_IDS (CHUNK_SIZE * CHUNK_SIZE * WORLD_HEIGHT) /* 32K */
#define CHUNK_XFER_BYTES (CHUNK_XFER_IDS * 5 / 2)               /* 80K */
#define CHUNK_XFER_POOL 64                                      /* 64 * 80K = 5 MB */
static struct thread_channel clin_xfer_free;
static bool clin_xfer_ready = false;

static ptime_t last_pos_update;
#ifdef SPLITSCREEN
static bool splitscreen_p2_spawned = false;
#endif

static inline uint8_t clin_player_id(const struct client_rpc* call) {
#ifdef SPLITSCREEN
	if(!call)
		return 0;
	uint8_t pid = call->player_id;
	return (pid < 4) ? pid : 0;
#else
	(void)call;
	return 0;
#endif
}

static void clin_windows_destroy_table(struct window_container** table) {
	if(!table)
		return;
	for(size_t k = 0; k < 256; k++) {
		if(table[k]) {
			windowc_destroy(table[k]);
			free(table[k]);
			table[k] = NULL;
		}
	}
}


static struct world* world_for_dim(enum world_dim dim) {
	return (dim == WORLD_DIM_NETHER) ? &gstate.world_nether : &gstate.world;
}

static bool clin_is_redstone_visual_block(uint8_t type) {
	return type == BLOCK_REDSTONE_WIRE || type == BLOCK_REDSTONE_TORCH
		   || type == BLOCK_REDSTONE_TORCH_LIT || type == BLOCK_REPEATER_OFF
		   || type == BLOCK_REPEATER_ON;
}

void clin_chunk(w_coord_t x, w_coord_t y, w_coord_t z, w_coord_t sx,
				w_coord_t sy, w_coord_t sz, uint8_t* ids, uint8_t* metadata,
				uint8_t* lighting_sky, uint8_t* lighting_torch,
				enum world_dim dim) {
	assert(sx > 0 && sz > 0 && y >= 0 && y + sy <= WORLD_HEIGHT);
	assert(ids && metadata && lighting_sky && lighting_torch);
	struct world* tw = world_for_dim(dim);

	bool imported = world_import_chunk_column(tw, x, y, z, sx, sy, sz, ids,
								 metadata, lighting_sky, lighting_torch);
	CHUNK_STREAM_LOG("[CHUNK_CLIENT] rpc=(%d,%d,%d) size=(%d,%d,%d) imported=%d\n",
		(int)x, (int)y, (int)z, (int)sx, (int)sy, (int)sz, imported ? 1 : 0);
	if(imported) {
		/* ids == Blockanfang des Transfer-Puffers -> in den Pool zurueck. */
		clin_chunk_buf_return(ids);
		return;
	}

	uint8_t* ids_t = ids;
	uint8_t* metadata_t = metadata;
	uint8_t* lighting_s_t = lighting_sky;
	uint8_t* lighting_t_t = lighting_torch;
	bool flip = true;

	for(w_coord_t ox = x; ox < x + sx; ox++) {
		for(w_coord_t oz = z; oz < z + sz; oz++) {
			for(w_coord_t oy = y; oy < y + sy; oy++) {
				uint8_t md = flip ? (*metadata_t) & 0xF : (*metadata_t) >> 4;
				uint8_t sky
					= flip ? (*lighting_s_t) & 0xF : (*lighting_s_t) >> 4;
				uint8_t torch
					= flip ? (*lighting_t_t) & 0xF : (*lighting_t_t) >> 4;

				world_set_block(tw, ox, oy, oz,
								(struct block_data) {
									.type = *ids_t,
									.metadata = md,
									.sky_light = sky,
									.torch_light = torch,
								},
								false);
				ids_t++;

				flip = !flip;
				if(flip) {
					lighting_s_t++;
					lighting_t_t++;
					metadata_t++;
				}
			}
		}
	}

	/* ids == Blockanfang des Transfer-Puffers -> in den Pool zurueck. */
	clin_chunk_buf_return(ids);
}

/* vehicle (boat/minecart) ridden by local player lp, or NULL */
static struct entity* clin_ridden_vehicle(const struct entity* lp) {
	if(!lp)
		return NULL;
	dict_entity_it_t it;
	for(dict_entity_it(it, gstate.entities); !dict_entity_end_p(it);
		dict_entity_next(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e->type == ENTITY_BOAT && e->data.boat.passenger_id == lp->id + 1)
			return e;
		if(e->type == ENTITY_MINECART && e->data.minecart.occupied
		   && e->data.minecart.occupant_id == (uint8_t)lp->id)
			return e;
	}
	return NULL;
}

static bool clin_is_local_rider(const struct entity* vehicle) {
#ifdef SPLITSCREEN
	for(int i = 0; i < 4; i++)
		if(gstate.local_players[i]
		   && clin_ridden_vehicle(gstate.local_players[i]) == vehicle)
			return true;
	return false;
#else
	return clin_ridden_vehicle(gstate.local_player) == vehicle;
#endif
}

/* The rider is authoritative for its vehicle: report it so other consoles
 * can show it moving (they cannot simulate it without the rider's input). */
static void clin_send_vehicle(int player_index, struct entity* lp) {
	static uint32_t last_vehicle[4];
	if(player_index < 0 || player_index >= 4)
		return;
	struct entity* v = clin_ridden_vehicle(lp);
	if(v) {
		svin_rpc_try_send(&(struct server_rpc) {
			RPC_PLAYER_ID(player_index)
			.type = SRPC_VEHICLE_STATE,
			.payload.vehicle_state.entity_id = v->id,
			.payload.vehicle_state.pos = {v->pos[0], v->pos[1], v->pos[2]},
			.payload.vehicle_state.yaw
				= v->type == ENTITY_BOAT ? v->data.boat.yaw : v->orient[0],
			.payload.vehicle_state.ridden = true,
			.payload.vehicle_state.rider_off = {lp->pos[0] - v->pos[0],
												lp->pos[1] - v->pos[1],
												lp->pos[2] - v->pos[2]},
		});
		last_vehicle[player_index] = v->id + 1;
	} else if(last_vehicle[player_index]) {
		/* just got off: tell the others where it stopped */
		struct entity** eptr = dict_entity_get(gstate.entities,
											   last_vehicle[player_index] - 1);
		if(eptr && *eptr) {
			struct entity* e = *eptr;
			svin_rpc_try_send(&(struct server_rpc) {
				RPC_PLAYER_ID(player_index)
				.type = SRPC_VEHICLE_STATE,
				.payload.vehicle_state.entity_id = e->id,
				.payload.vehicle_state.pos = {e->pos[0], e->pos[1], e->pos[2]},
				.payload.vehicle_state.yaw = e->type == ENTITY_BOAT
					? e->data.boat.yaw
					: e->orient[0],
				.payload.vehicle_state.ridden = false,
			});
		}
		last_vehicle[player_index] = 0;
	}
}

/* local split-screen slot of a server slot, 0xFF = another console's */
static uint8_t clin_local_index(uint16_t slot) {
	if(net_client_active())
		return net_client_local_index(slot);
	return slot < SVOUT_LOCAL_SLOTS ? (uint8_t)slot : 0xFF;
}

/* arm swing of another player's model */
static void clin_remote_punch(uint16_t slot, bool place) {
	struct entity** eptr = dict_entity_get(gstate.entities,
										   PLAYER_ENTITY_ID(slot));
	if(eptr && *eptr && (*eptr)->type == ENTITY_REMOTE_PLAYER) {
		(*eptr)->data.remote_player.punch_start = time_get();
		(*eptr)->data.remote_player.punch_active = true;
		(*eptr)->data.remote_player.punch_place = place;
	}
}

/* server look angles (degrees, see SRPC_PLAYER_POS) -> entity orientation */
static void clin_remote_look(struct entity* e, float yaw, float pitch) {
	e->data.remote_player.network_orient[0] = glm_rad(-yaw);
	e->data.remote_player.network_orient[1]
		= glm_rad(glm_clamp(pitch + 90.0F, 0.0F, 180.0F));
}

void clin_process(struct client_rpc* call) {
	assert(call);

#ifdef SPLITSCREEN
	uint8_t pid = clin_player_id(call);
#else
	uint8_t pid = 0;
#endif

	switch(call->type) {
		case CRPC_CHUNK:
			clin_chunk(call->payload.chunk.x, call->payload.chunk.y,
					   call->payload.chunk.z, call->payload.chunk.sx,
					   call->payload.chunk.sy, call->payload.chunk.sz,
					   call->payload.chunk.ids, call->payload.chunk.metadata,
					   call->payload.chunk.lighting_sky,
					   call->payload.chunk.lighting_torch,
					   call->payload.chunk.dimension);
			if(net_client_active())
				net_client_chunk_imported();
			break;
		case CRPC_UNLOAD_CHUNK:
			world_unload_section(world_for_dim(call->payload.unload_chunk.dimension),
								 call->payload.unload_chunk.x,
								 call->payload.unload_chunk.z);
			break;
		case CRPC_PLAYER_POS:
		{
#ifdef SPLITSCREEN
			struct camera* cam = &gstate.cameras[pid];
			struct entity* lp = gstate.local_players[pid];
#else
			struct camera* cam = &gstate.camera;
			struct entity* lp = gstate.local_player;
#endif

			// Treat CRPC_PLAYER_POS as spawn/teleport. Do not constantly
			// overwrite local camera rotation once the game is running,
			// otherwise local look controls "snap back" if the server resends
			// this message.
			bool was_loaded = gstate.world_loaded;

			vec3 new_pos;
			new_pos[0] = call->payload.player_pos.position[0];
			new_pos[1] = call->payload.player_pos.position[1];
			new_pos[2] = call->payload.player_pos.position[2];

			bool apply_rotation = !was_loaded;
			if(lp) {
				float dist2 = glm_vec3_distance2(lp->pos, new_pos);
				// If the server moved us noticeably, also accept its rotation
				// (respawn, dimension change, etc.).
				if(dist2 > 0.25f)
					apply_rotation = true;
			}

			if(apply_rotation) {
				cam->rx = glm_rad(-call->payload.player_pos.rotation[0]);
				cam->ry = glm_rad(glm_clamp(
					call->payload.player_pos.rotation[1] + 90.0F, 0.0F, 180.0F));
				if(lp) {
					lp->orient[0] = cam->rx;
					lp->orient[1] = cam->ry;
					lp->orient_old[0] = cam->rx;
					lp->orient_old[1] = cam->ry;
				}
			}

			// Ensure the camera position is immediately valid (clin_update may
			// run before camera_attach in the same frame).
			cam->x = new_pos[0];
			cam->y = new_pos[1];
			cam->z = new_pos[2];
			if(lp)
				lp->teleport(lp, (vec3) {new_pos[0], new_pos[1], new_pos[2]});
#ifdef SPLITSCREEN
			// Until we have per-player persistence in `level.dat`, spawn player 2
			// near player 1 when the first spawn pos arrives.
			if(pid == 0 && splitscreen_enabled() && gstate.local_players[1]
			   && !splitscreen_p2_spawned) {
				vec3 p2pos = {
					new_pos[0] + 2.0F,
					new_pos[1],
					new_pos[2] + 2.0F
				};
				gstate.local_players[1]->teleport(gstate.local_players[1], p2pos);
				splitscreen_p2_spawned = true;
			}
#endif
			/* Dimensions-Wechsel: nur wenn der Server teleport=true setzt.
			 * Normale Positions-Updates haben teleport=false und ändern
			 * die Welt nicht (sonst würde das nächste Tick-Update die
			 * Dimension wieder auf Overworld zurücksetzen). */
#ifdef SPLITSCREEN
			if(call->payload.player_pos.teleport) {
				gstate.player_dims[pid] = call->payload.player_pos.dimension;
				if(lp)
					lp->world = gstate_player_world(pid);
				/* Portal-Ladescreen beenden: Chunks sind geladen, Portal steht */
				gstate.portal_loading[pid] = false;
			}
#endif
			/* world_loaded is NOT set here: the initial spawn pos arrives before
			 * the terrain is ready. We only start once the server signals
			 * CRPC_WORLD_LOADED (spawn area chunks loaded + hotbar sent). */
		}
			break;
		case CRPC_WORLD_LOADED:
			gstate.world_loaded = true;
			break;
		case CRPC_PORTAL_LOADING:
			gstate.portal_loading[pid] = true;
			break;
		case CRPC_WORLD_RESET:
			sound_stop_effects();
			world_unload_all(&gstate.world);
			world_unload_all(&gstate.world_nether);

		{
#ifdef SPLITSCREEN
			int player_count = splitscreen_enabled() ? splitscreen_player_count() : 1;
			for(int p = 0; p < player_count; p++)
				clin_windows_destroy_table(gstate.windows_by_player[p]);
#else
			clin_windows_destroy_table(gstate.windows_by_player[0]);
#endif
			// Default active window table to player 0.
			gstate.windows = gstate.windows_by_player[0];
		}

			dict_entity_it_t it;
			dict_entity_it(it, gstate.entities);

			while(!dict_entity_end_p(it)) {
				free(dict_entity_ref(it)->value);
				dict_entity_next(it);
			}

			dict_entity_reset(gstate.entities);

#ifdef SPLITSCREEN
		{
			int player_count = splitscreen_enabled() ? splitscreen_player_count() : 1;
			for(int p = 0; p < player_count; p++) {
				gstate.windows_by_player[p][WINDOWC_INVENTORY]
					= malloc(sizeof(struct window_container));
				assert(gstate.windows_by_player[p][WINDOWC_INVENTORY]);
				windowc_create(gstate.windows_by_player[p][WINDOWC_INVENTORY],
							   WINDOW_TYPE_INVENTORY, INVENTORY_SIZE);
			}
		}
#else
			gstate.windows_by_player[0][WINDOWC_INVENTORY]
				= malloc(sizeof(struct window_container));
			assert(gstate.windows_by_player[0][WINDOWC_INVENTORY]);
			windowc_create(gstate.windows_by_player[0][WINDOWC_INVENTORY],
						   WINDOW_TYPE_INVENTORY, INVENTORY_SIZE);
#endif

			gstate.world_loaded = false;
			gstate.world.dimension = WORLD_DIM_OVERWORLD;
			gstate.world_nether.dimension = WORLD_DIM_NETHER;
#ifdef SPLITSCREEN
			for(int _pi = 0; _pi < 4; _pi++)
				gstate.player_dims[_pi] = WORLD_DIM_OVERWORLD;
#endif

			struct entity** local_player_ptr = dict_entity_safe_get(
				gstate.entities, call->payload.world_reset.local_entity);
			*local_player_ptr = malloc(sizeof(struct entity));
			assert(*local_player_ptr);
			gstate.local_player = *local_player_ptr;
			entity_local_player(call->payload.world_reset.local_entity,
								gstate.local_player, &gstate.world);

			gstate.local_player->health = MAX_PLAYER_HEALTH;
			gstate.local_player->food = MAX_PLAYER_FOOD;
			gstate.local_player->saturation = MAX_PLAYER_FOOD;
			gstate.local_player->data.local_player.capture_input = true;
#ifdef SPLITSCREEN
			gstate.local_player->data.local_player.player_index = 0;
			gstate.local_players[0] = gstate.local_player;
			gstate.oxygen_arr[0] = MAX_OXYGEN;
			splitscreen_p2_spawned = false;

			if(splitscreen_enabled()) {
				uint32_t p2_id = 0xF0000001u;
				if(dict_entity_get(gstate.entities, p2_id))
					p2_id = entity_gen_id(gstate.entities);
				struct entity** p2_ptr = dict_entity_safe_get(gstate.entities,
															 p2_id);
				*p2_ptr = malloc(sizeof(struct entity));
				assert(*p2_ptr);
				gstate.local_players[1] = *p2_ptr;
				entity_local_player(p2_id, gstate.local_players[1],
									&gstate.world);
				gstate.local_players[1]->data.local_player.player_index = 1;
				gstate.local_players[1]->data.local_player.capture_input = true;
				gstate.local_players[1]->health = MAX_PLAYER_HEALTH;
				gstate.local_players[1]->food = MAX_PLAYER_FOOD;
				gstate.local_players[1]->saturation = MAX_PLAYER_FOOD;
				gstate.oxygen_arr[1] = MAX_OXYGEN;
			} else {
				gstate.local_players[1] = NULL;
			}
#endif

			if(gstate.current_screen == &screen_ingame)
				screen_set(&screen_load_world);
			break;
		case CRPC_INVENTORY_SLOT: {
			uint8_t window = call->payload.inventory_slot.window;
			struct window_container* wc =
				gstate.windows_by_player[pid][window];
			if(wc)
				windowc_slot_change(wc, call->payload.inventory_slot.slot,
									call->payload.inventory_slot.item);
			break;
		}
		case CRPC_CREATIVE_SAVED_SLOT:
			creative_inventory_set_saved_item(
				call->payload.creative_saved_slot.slot,
				call->payload.creative_saved_slot.item);
			break;
		case CRPC_WINDOW_TRANSACTION: {
			uint8_t window = call->payload.window_transaction.window;
			struct window_container* wc =
				gstate.windows_by_player[pid][window];
			if(wc)
				windowc_action_apply_result(
					wc, call->payload.window_transaction.action_id,
					call->payload.window_transaction.accepted);
			break;
		}
		case CRPC_OPEN_WINDOW: {
			uint8_t window = call->payload.window_open.window;

			if(gstate.windows_by_player[pid][window]) {
				windowc_destroy(gstate.windows_by_player[pid][window]);
				free(gstate.windows_by_player[pid][window]);
			}

			gstate.windows_by_player[pid][window]
				= malloc(sizeof(struct window_container));

			if(gstate.windows_by_player[pid][window]) {
				windowc_create(gstate.windows_by_player[pid][window],
							   call->payload.window_open.type,
							   call->payload.window_open.slot_count);

					switch(call->payload.window_open.type) {
					case WINDOW_TYPE_DISPENSER:
						screen_dispenser_set_windowc(pid, window);
						screen_set_player(pid, &screen_dispenser);
						break;
					case WINDOW_TYPE_WORKBENCH:
						screen_crafting_set_windowc(pid, window);
						screen_set_player(pid, &screen_crafting);
						break;
					case WINDOW_TYPE_FURNACE:
						screen_furnace_set_windowc(pid, window);
						screen_set_player(pid, &screen_furnace);
						break;
					case WINDOW_TYPE_BREWING_STAND:
						screen_brewing_stand_set_windowc(pid, window);
						screen_set_player(pid, &screen_brewing_stand);
						break;
					case WINDOW_TYPE_CHEST:
						screen_chest_set_windowc(pid, window);
						screen_chest_set_ender(pid, false);
						screen_set_player(pid, &screen_chest);
						break;
					case WINDOW_TYPE_ENDER_CHEST:
						screen_chest_set_windowc(pid, window);
						screen_chest_set_ender(pid, true);
						screen_set_player(pid, &screen_chest);
						break;
					case WINDOW_TYPE_IRON_CHEST:
						screen_iron_chest_set_windowc(pid, window);
						screen_set_player(pid, &screen_iron_chest);
						break;
					case WINDOW_TYPE_ENCHANTING_TABLE:
						screen_enchanting_table_set_windowc(pid, window);
						screen_set_player(pid, &screen_enchanting_table);
						break;
					case WINDOW_TYPE_SIGN:
						screen_sign_set_windowc(pid, window);
						screen_set_player(pid, &screen_sign);
					default: break;
				}
			}

			break;
		}
		case CRPC_FURNACE_STATE:
			screen_furnace_set_state(pid,
									 call->payload.furnace_state.burn_time,
									 call->payload.furnace_state.burn_total,
									 call->payload.furnace_state.cook_time,
									 call->payload.furnace_state.cook_total);
			break;
		case CRPC_TIME_SET:
			gstate.world_time = call->payload.time_set;
			gstate.world_time_start = time_get();
			break;
		case CRPC_SET_BLOCK:
		{
			/* A remote client only holds the chunks near its own players; a
			 * block change elsewhere must not create an empty chunk. */
			if(net_client_active()) {
				struct world* rw = world_for_dim(call->payload.set_block.dimension);
				if(!dict_wsection_get(rw->sections, SECTION_TO_ID(
					   WCOORD_CHUNK_OFFSET(call->payload.set_block.x),
					   WCOORD_CHUNK_OFFSET(call->payload.set_block.z))))
					break;
			}
			/* A successful placement is broadcast with the originating player.
			 * Start that player's third-person arm animation on every client, so
			 * split-screen observers see the same motion as the placing player. */
			if(call->payload.set_block.placement_id != 0
			   && call->payload.set_block.placement_player_id < 4) {
				struct held_anim* anim = &gstate.held_item_animations[
					call->payload.set_block.placement_player_id];
				anim->punch.start = time_get();
				anim->punch.place = true;
			} else if(call->payload.set_block.placement_id != 0
					  && call->payload.set_block.placement_player_id != 0xFF) {
				clin_remote_punch(call->payload.set_block.placement_player_id,
								  true);
			}
			if(call->payload.set_block.placement_id != 0)
				BLOCK_PLACE_CLIENT_PRINTF(
					"[PLACE_CLIENT_APPLY] id=%u player=%u pos=(%d,%d,%d)\n",
				       call->payload.set_block.placement_id,
				       call->payload.set_block.placement_player_id,
				       call->payload.set_block.x,
				       call->payload.set_block.y,
				       call->payload.set_block.z);
			if(call->payload.set_block.placement_id != 0
			   && call->payload.set_block.placement_player_id == pid) {
				struct entity* local_player = NULL;
#ifdef SPLITSCREEN
				local_player = gstate.local_players[pid];
#else
				local_player = gstate.local_player;
#endif
				struct block_info incoming = {
					.block = &call->payload.set_block.block,
					.neighbours = NULL,
					.x = call->payload.set_block.x,
					.y = call->payload.set_block.y,
					.z = call->payload.set_block.z,
				};
				bool current_collision = local_player
					&& entity_local_player_block_collide(local_player->pos,
					                                    &incoming);
				if(local_player)
					BLOCK_PLACE_CLIENT_PRINTF("[PLACE_CLIENT_CHECK] id=%u current=%d "
					       "pos=(%.3f,%.3f,%.3f) block=(%d,%d,%d)\n",
					       call->payload.set_block.placement_id,
					       current_collision,
					       local_player->pos[0], local_player->pos[1],
					       local_player->pos[2], incoming.x, incoming.y,
					       incoming.z);
				if(current_collision) {
					BLOCK_PLACE_CLIENT_PRINTF(
						"[PLACE_CLIENT_REJECT] id=%u pos=(%d,%d,%d) "
					       "player=(%.3f,%.3f,%.3f)\n",
					       call->payload.set_block.placement_id,
					       incoming.x, incoming.y, incoming.z,
					       local_player->pos[0], local_player->pos[1],
					       local_player->pos[2]);
					svin_rpc_try_send(&(struct server_rpc) {
						RPC_PLAYER_ID(pid)
						.type = SRPC_BLOCK_PLACE_REJECT,
						.payload.block_place_reject.x = incoming.x,
						.payload.block_place_reject.y = incoming.y,
						.payload.block_place_reject.z = incoming.z,
						.payload.block_place_reject.placement_id =
							call->payload.set_block.placement_id,
					});
					break;
				}
			}
			struct world* sbw = world_for_dim(call->payload.set_block.dimension);
			struct block_data old_blk = world_get_block(
				sbw, call->payload.set_block.x, call->payload.set_block.y,
				call->payload.set_block.z);
			bool redstone_visual_update
				= clin_is_redstone_visual_block(old_blk.type)
				  && clin_is_redstone_visual_block(
					  call->payload.set_block.block.type);
			if(call->payload.set_block.block.type != BLOCK_REDSTONE_WIRE
			   && call->payload.set_block.block.type != BLOCK_REDSTONE_TORCH
			   && call->payload.set_block.block.type
					  != BLOCK_REDSTONE_TORCH_LIT) {
				BLOCK_LAT_PRINTF("[BLOCK_LAT] CLIENT_APPLY set_block dim=%d pos=%d,%d,%d "
					   "new=%u:%u\n",
					   (int)call->payload.set_block.dimension,
					   (int)call->payload.set_block.x,
					   (int)call->payload.set_block.y,
					   (int)call->payload.set_block.z,
					   call->payload.set_block.block.type,
					   call->payload.set_block.block.metadata);
			}
			if(redstone_visual_update) {
				world_set_block(sbw, call->payload.set_block.x,
								call->payload.set_block.y,
								call->payload.set_block.z,
								call->payload.set_block.block, false);
				break;
			}
			if(call->payload.set_block.block.type == BLOCK_AIR
			   && !call->payload.set_block.suppress_block_particles) {
				struct block_data blk = world_get_block(
					sbw, call->payload.set_block.x,
					call->payload.set_block.y, call->payload.set_block.z);
				struct block_data neighbours[6];

				for(int k = 0; k < SIDE_MAX; k++) {
					int ox, oy, oz;
					blocks_side_offset((enum side)k, &ox, &oy, &oz);

					neighbours[k] = world_get_block(
						sbw, call->payload.set_block.x + ox,
						call->payload.set_block.y + oy,
						call->payload.set_block.z + oz);
				}

				particle_spawn_dim = call->payload.set_block.dimension;
			particle_generate_block(&(struct block_info) {
					.block = &blk,
					.neighbours = neighbours,
					.x = call->payload.set_block.x,
					.y = call->payload.set_block.y,
					.z = call->payload.set_block.z,
				});
			}

			world_set_block_immediate(sbw, call->payload.set_block.x,
							call->payload.set_block.y,
							call->payload.set_block.z,
							call->payload.set_block.block, true);
		}
			break;
		case CRPC_PLAYER_ANIMATION: {
			if(!call->payload.player_animation.digging)
				break;
			uint16_t slot = call->payload.player_animation.player_id;
			uint8_t li = clin_local_index(slot);
			if(li != 0xFF) {
				struct held_anim* anim = &gstate.held_item_animations[li];
				anim->punch.start = time_get();
				anim->punch.place = false;
			} else {
				clin_remote_punch(slot, false);
			}
		} break;
		case CRPC_SPAWN_PLAYER: {
			uint16_t slot = call->payload.spawn_player.slot;
			if(clin_local_index(slot) != 0xFF)
				break; /* one of our own players */
			uint32_t id = call->payload.spawn_player.entity_id;
			struct world* w = world_for_dim(call->payload.spawn_player.dimension);
			struct entity** eptr = dict_entity_get(gstate.entities, id);
			struct entity* e = eptr ? *eptr : NULL;
			if(!e) {
				e = malloc(sizeof(struct entity));
				if(!e)
					break;
				entity_remote_player(id, e, w, slot,
									 call->payload.spawn_player.name);
				dict_entity_set_at(gstate.entities, id, e);
			}
			e->world = w; /* also handles a dimension change */
			e->teleport(e, call->payload.spawn_player.pos);
			clin_remote_look(e, call->payload.spawn_player.yaw,
							 call->payload.spawn_player.pitch);
			glm_vec2_copy(e->data.remote_player.network_orient, e->orient);
			glm_vec2_copy(e->orient, e->orient_old);
			e->data.remote_player.body_yaw = e->orient[0];
			e->data.remote_player.body_yaw_old = e->orient[0];
		} break;
		case CRPC_PLAYER_MOVE: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.player_move.entity_id);
			struct entity* e = eptr ? *eptr : NULL;
			if(e && e->type == ENTITY_REMOTE_PLAYER) {
				/* while riding, the position comes from the vehicle */
				if(!e->data.remote_player.vehicle_id)
					glm_vec3_copy(call->payload.player_move.pos, e->network_pos);
				clin_remote_look(e, call->payload.player_move.yaw,
								 call->payload.player_move.pitch);
			}
		} break;
		case CRPC_VEHICLE_STATE: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.vehicle_state.entity_id);
			struct entity* e = eptr ? *eptr : NULL;
			if(!e || (e->type != ENTITY_BOAT && e->type != ENTITY_MINECART)
			   || clin_is_local_rider(e))
				break;
			glm_vec3_copy(call->payload.vehicle_state.pos, e->network_pos);
			if(e->type == ENTITY_BOAT)
				e->data.boat.yaw = call->payload.vehicle_state.yaw;
			else
				e->orient[0] = call->payload.vehicle_state.yaw;
			/* keep following a bit longer than the 10 Hz update interval;
			 * after the rider got off, glide in and simulate again */
			e->net_follow = call->payload.vehicle_state.ridden ? 10 : 4;

			/* glue the rider's model to the vehicle (player positions arrive
			 * on a slower path and would trail behind) */
			uint16_t rs = call->payload.vehicle_state.rider_slot;
			if(clin_local_index(rs) == 0xFF) {
				struct entity** rptr
					= dict_entity_get(gstate.entities, PLAYER_ENTITY_ID(rs));
				struct entity* rider = rptr ? *rptr : NULL;
				if(rider && rider->type == ENTITY_REMOTE_PLAYER) {
					if(call->payload.vehicle_state.ridden) {
						rider->data.remote_player.vehicle_id = e->id + 1;
						glm_vec3_copy(call->payload.vehicle_state.rider_off,
									  rider->data.remote_player.rider_off);
					} else {
						rider->data.remote_player.vehicle_id = 0;
					}
				}
			}
		} break;
		case CRPC_PLAYER_EQUIP: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.player_equip.entity_id);
			struct entity* e = eptr ? *eptr : NULL;
			if(e && e->type == ENTITY_REMOTE_PLAYER) {
				e->data.remote_player.held = call->payload.player_equip.held;
				memcpy(e->data.remote_player.armor,
					   call->payload.player_equip.armor,
					   sizeof(e->data.remote_player.armor));
			}
		} break;
		case CRPC_PLAYER_KNOCKBACK: {
#ifdef SPLITSCREEN
			struct entity* lp = gstate.local_players[pid];
#else
			struct entity* lp = gstate.local_player;
#endif
			if(lp) {
				lp->vel[0] += call->payload.player_knockback.vel[0];
				lp->vel[1] = fmaxf(lp->vel[1],
								   call->payload.player_knockback.vel[1]);
				lp->vel[2] += call->payload.player_knockback.vel[2];
				lp->on_ground = false;
			}
		} break;
		case CRPC_PLAY_SOUND: {
			float* sp = call->payload.play_sound.pos;
			float vol = call->payload.play_sound.volume;
			enum block_type bt = (enum block_type)call->payload.play_sound.id;
			switch(call->payload.play_sound.kind) {
				case SOUND_EVENT_PCM:
					if(call->payload.play_sound.positional)
						sound_play_at_vol(
							(enum pcm_sound)call->payload.play_sound.id,
							sp[0], sp[1], sp[2], vol);
					else
						sound_play((enum pcm_sound)call->payload.play_sound.id);
					break;
				case SOUND_EVENT_BLOCK_DIG:
					play_dig_sound_at(bt, sp[0], sp[1], sp[2], vol);
					break;
				case SOUND_EVENT_BLOCK_PLACE:
					play_place_sound_at(bt, sp[0], sp[1], sp[2], vol);
					break;
				case SOUND_EVENT_BLOCK_STEP:
					play_step_sound_at(bt, sp[0], sp[1], sp[2], vol);
					break;
			}
		} break;
		case CRPC_PORTAL_TICKS:
			if(pid < 4)
				gstate.portal_ticks_display[pid]
					= call->payload.portal_ticks.ticks;
			break;
		case CRPC_ENTITY_DEATH: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.entity_death.entity_id);
			if(eptr && *eptr && (*eptr)->type == ENTITY_MONSTER)
				(*eptr)->data.monster.death_time = DEATH_TOTAL_TICKS;
		} break;
		case CRPC_PARTICLES:
			particle_spawn_dim = call->payload.particles.dimension;
			switch(call->payload.particles.kind) {
				case PARTICLE_EVENT_SMOKE:
					particle_generate_smoke(call->payload.particles.pos,
											call->payload.particles.intensity);
					break;
				case PARTICLE_EVENT_EXPLOSION_SMOKE:
					particle_generate_explosion_smoke(
						call->payload.particles.pos,
						call->payload.particles.intensity);
					break;
				case PARTICLE_EVENT_EXPLOSION_FLASH:
					particle_generate_explosion_flash(
						call->payload.particles.pos,
						call->payload.particles.intensity);
					break;
			}
			break;
		case CRPC_ENTITY_HURT: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.entity_hurt.entity_id);
			if(eptr && *eptr && (*eptr)->type == ENTITY_MONSTER)
				(*eptr)->data.monster.hurt_time = HURT_FLASH_TICKS;
		} break;
		case CRPC_SPAWN_ITEM: {
			struct entity** e_ptr = dict_entity_safe_get(
				gstate.entities, call->payload.spawn_item.entity_id);
			*e_ptr = malloc(sizeof(struct entity));
			struct entity* e = *e_ptr;
			assert(e);
			entity_item(call->payload.spawn_item.entity_id, e, false,
						world_for_dim(call->payload.spawn_item.dimension),
						call->payload.spawn_item.item);
			e->teleport(e, call->payload.spawn_item.pos);
			glm_vec3_copy(call->payload.spawn_item.vel, e->vel);
		} break;
		case CRPC_SPAWN_MONSTER: {
			struct entity** e_ptr = dict_entity_safe_get(
				gstate.entities, call->payload.spawn_monster.entity_id);
			*e_ptr = malloc(sizeof(struct entity));
			struct entity* e = *e_ptr;
			assert(e);
			entity_monster(call->payload.spawn_monster.entity_id, e, false,
						world_for_dim(call->payload.spawn_monster.dimension),
						call->payload.spawn_monster.monster_id);
			e->teleport(e, call->payload.spawn_monster.pos);
		} break;

		case CRPC_SPAWN_MINECART: {
		    struct entity** e_ptr = dict_entity_safe_get(
		        gstate.entities,
		        call->payload.spawn_minecart.entity_id
		    );
		    *e_ptr = malloc(sizeof(struct entity));
		    struct entity* e = *e_ptr;
		    assert(e);

		    entity_minecart(call->payload.spawn_minecart.entity_id,
		                    e,
		                    false,
		                    &gstate.world);
		    e->teleport(e, call->payload.spawn_minecart.pos);
		} break;

		case CRPC_SPAWN_BOAT: {
		    struct entity** e_ptr = dict_entity_safe_get(
		        gstate.entities,
		        call->payload.spawn_boat.entity_id
		    );
		    *e_ptr = malloc(sizeof(struct entity));
		    struct entity* e = *e_ptr;
		    assert(e);

		    entity_boat(call->payload.spawn_boat.entity_id,
		                e,
		                false,
		                &gstate.world);
		    e->teleport(e, call->payload.spawn_boat.pos);
		    e->data.boat.yaw = call->payload.spawn_boat.yaw;
		    e->orient[0] = call->payload.spawn_boat.yaw;
		} break;

		case CRPC_FISHING_BITE: {
		    // Spawn water-splash particles at the hook position and play
		    // a sound so the player knows a fish has bitten.
		    struct entity** ep = dict_entity_get(
		        gstate.entities,
		        call->payload.fishing_bite.entity_id);
		    if(ep && *ep && (*ep)->type == ENTITY_FISHING_HOOK) {
		        vec3 hpos;
		        glm_vec3_copy((*ep)->pos, hpos);

		        // A few upward splash particles around the bobber.
		        for(int k = 0; k < 6; k++) {
		            float ox = ((float)(k % 3) - 1.0f) * 0.15f;
		            float oz = ((float)(k / 3) - 0.5f) * 0.25f;
		            vec3 ppos = {hpos[0] + ox, hpos[1], hpos[2] + oz};
		            vec3 pvel = {ox * 0.5f,
		                         0.08f + (float)(k & 1) * 0.06f,
		                         oz * 0.5f};
		            particle_add(ppos, pvel,
		                         tex_atlas_lookup_particle(
		                             (k & 1) ? TEXAT_PARTICLE_SPLASH_1
		                                     : TEXAT_PARTICLE_SPLASH_0),
		                         0.08f, 12.0f, true,
		                         200, 220, 255, false,
		                         TEXTURE_ATLAS_PARTICLES);
		        }
		        // Bubble rising from just below the surface.
		        vec3 bpos = {hpos[0], hpos[1] - 0.1f, hpos[2]};
		        vec3 bvel = {0.0f, 0.1f, 0.0f};
		        particle_add(bpos, bvel,
		                     tex_atlas_lookup_particle(TEXAT_PARTICLE_BUBBLE),
		                     0.06f, 8.0f, false,
		                     255, 255, 255, false,
		                     TEXTURE_ATLAS_PARTICLES);

		        sound_play(pcm_drink);
		    }
		} break;

		case CRPC_SPAWN_FISHING_HOOK: {
		    struct entity** e_ptr = dict_entity_safe_get(
		        gstate.entities,
		        call->payload.spawn_fishing_hook.entity_id
		    );
		    *e_ptr = malloc(sizeof(struct entity));
		    struct entity* e = *e_ptr;
		    assert(e);
		    entity_fishing_hook(call->payload.spawn_fishing_hook.entity_id,
		                        e, false, &gstate.world);
		    e->teleport(e, call->payload.spawn_fishing_hook.pos);
		    e->vel[0] = call->payload.spawn_fishing_hook.vel_x;
		    e->vel[1] = call->payload.spawn_fishing_hook.vel_y;
		    e->vel[2] = call->payload.spawn_fishing_hook.vel_z;
		    e->data.fishing_hook.owner_id
		        = call->payload.spawn_fishing_hook.owner_id;
		} break;

		case CRPC_PICKUP_ITEM: {
#ifdef SPLITSCREEN
			struct entity* lp = gstate.local_players[pid];
			struct camera* cam = &gstate.cameras[pid];
#else
			struct entity* lp = gstate.local_player;
			struct camera* cam = &gstate.camera;
#endif
			if(lp && (call->payload.pickup_item.collector_id == 0
					  || call->payload.pickup_item.collector_id == lp->id)) {
				sound_play(pcm_pop);
				struct entity** eptr = dict_entity_get(
					gstate.entities, call->payload.pickup_item.entity_id);
				struct entity* e = eptr ? *eptr : NULL;
				if(e)
					glm_vec3_copy((vec3) {cam->x, cam->y - 0.2F, cam->z},
								  e->network_pos);
			}
		} break;
		case CRPC_ENTITY_DESTROY: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.entity_destroy.entity_id);
			if(eptr) free(*eptr);
			dict_entity_erase(gstate.entities,
							  call->payload.entity_destroy.entity_id);
		} break;
		case CRPC_ENTITY_MOVE: {
			struct entity** eptr = dict_entity_get(
				gstate.entities, call->payload.entity_move.entity_id);
			struct entity* e = eptr ? *eptr : NULL;
			if(e)
				glm_vec3_copy(call->payload.entity_move.pos, e->network_pos);
		} break;
		case CRPC_PLAYER_SET_HEALTH:
		{
#ifdef SPLITSCREEN
			struct entity* lp = gstate.local_players[pid];
#else
			struct entity* lp = gstate.local_player;
#endif
			if(lp)
				lp->health = call->payload.player_set_health.health;
		}
		break;
		case CRPC_PLAYER_SET_FOOD:
		{
#ifdef SPLITSCREEN
			struct entity* lp = gstate.local_players[pid];
#else
			struct entity* lp = gstate.local_player;
#endif
			if(lp) {
				lp->food = call->payload.player_set_food.food;
				lp->saturation = call->payload.player_set_food.saturation;
			}
		}
		break;
		case CRPC_GAMEMODE:
		{
#ifdef SPLITSCREEN
			struct entity* lp = gstate.local_players[pid];
#else
			struct entity* lp = gstate.local_player;
#endif
			if(lp)
				lp->data.local_player.creative = call->payload.gamemode.creative;
		}
		break;
		case CRPC_SPAWN_POINT:
			gstate.spawn_x = call->payload.spawn_point.x;
			gstate.spawn_z = call->payload.spawn_point.z;
		break;
	}
}

void clin_chunk_pool_init(void) {
	if(clin_xfer_ready)
		return; /* ueber Weltwechsel hinweg nur einmal allozieren */
	tchannel_init(&clin_xfer_free, CHUNK_XFER_POOL);
	for(int k = 0; k < CHUNK_XFER_POOL; k++) {
		uint8_t* b = malloc(CHUNK_XFER_BYTES);
		if(!b)
			break; /* weniger Slots -> nur langsameres Streaming, kein Fehler */
		tchannel_send(&clin_xfer_free, b, true);
	}
	clin_xfer_ready = true;
}

uint8_t* clin_chunk_buf_take(void) {
	void* b;
	if(!clin_xfer_ready || !tchannel_receive(&clin_xfer_free, &b, false))
		return NULL; /* Pool leer -> Aufrufer versucht es naechsten Tick erneut */
	return (uint8_t*)b;
}

void clin_chunk_buf_return(uint8_t* b) {
	if(b)
		tchannel_send(&clin_xfer_free, b, true);
}

void clin_init() {
	clin_chunk_pool_init();

	tchannel_init(&clin_inbox, RPC_INBOX_SIZE);
	tchannel_init(&clin_empty_msg, RPC_INBOX_SIZE);

	for(int k = 0; k < RPC_INBOX_SIZE; k++)
		tchannel_send(&clin_empty_msg, rpc_msg + k, true);

	last_pos_update = time_get();
#ifdef SPLITSCREEN
	splitscreen_p2_spawned = false;
#endif
}

/* Report client settings the server needs (view distance, player count, debug
 * flags) whenever they change. Not sent again until something changes; a full
 * queue just retries next frame. */
static int last_vd = -1, last_count = -1;
static bool last_no_damage = false;
static char last_names[4][17];

void clin_settings_invalidate(void) {
	last_vd = -1;
	last_count = -1;
	memset(last_names, 0, sizeof(last_names));
}

static void clin_send_settings(void) {
	int vd = gstate.settings.view_distance;
#ifdef SPLITSCREEN
	int count = splitscreen_player_count();
#else
	int count = 1;
#endif
#ifdef FAST_MOVING
	bool no_damage = gstate.fast_moving;
#else
	bool no_damage = false;
#endif
	/* account player names, or "Name", "Name_2", ... for guests */
	char names[4][17];
	bool names_same = true;
	for(int i = 0; i < 4; i++) {
		identity_local_name(i, names[i], sizeof(names[i]));
		if(strcmp(names[i], last_names[i]))
			names_same = false;
	}
	if(vd == last_vd && count == last_count && no_damage == last_no_damage
	   && names_same)
		return;

	for(int i = 0; i < count; i++) {
		struct server_rpc call = {
			RPC_PLAYER_ID(i)
			.type = SRPC_CLIENT_SETTINGS,
			.payload.client_settings.view_distance = (uint8_t)vd,
			.payload.client_settings.num_local_players = (uint8_t)count,
			.payload.client_settings.no_damage = no_damage,
		};
		/* same naming as the network handshake */
		snprintf(call.payload.client_settings.name,
				 sizeof(call.payload.client_settings.name), "%s",
				 i < 4 ? names[i] : "Player");
		if(!svin_rpc_try_send(&call))
			return; /* retry everything next frame */
	}

	last_vd = vd;
	last_count = count;
	last_no_damage = no_damage;
	memcpy(last_names, names, sizeof(last_names));
}

void clin_update() {
	void* call;
	clin_send_settings();
	ptime_t update_start = time_get();
	bool processed = false;
	while(tchannel_receive(&clin_inbox, &call, false)) {
		clin_process(call);
		tchannel_send(&clin_empty_msg, call, true);
		processed = true;
		/* Chunk-Imports sind absichtlich über mehrere Frames verteilt.  Ohne
		 * dieses Budget konnte eine volle RPC-Warteschlange den Renderthread
		 * mehrere hundert Millisekunden blockieren. Mindestens eine Nachricht
		 * wird immer verarbeitet, damit kleine RPCs nicht verhungern. */
		if(processed && time_diff_ms(update_start, time_get()) >= 8)
			break;
	}

	if(gstate.world_loaded && time_diff_ms(last_pos_update, time_get()) >= 50) {
#ifdef SPLITSCREEN
		if(splitscreen_enabled()) {
			for(int i = 0; i < splitscreen_player_count(); i++) {
				struct camera* cam = &gstate.cameras[i];
				struct entity* player = gstate.local_players[i];
				if(player)
					clin_send_vehicle(i, player);
				if(player) {
					svin_rpc_try_send(&(struct server_rpc) {
						RPC_PLAYER_ID(i)
						.type = SRPC_PLAYER_POS,
						.payload.player_pos.x = player->pos[0],
						.payload.player_pos.y = player->pos[1],
						.payload.player_pos.z = player->pos[2],
						.payload.player_pos.rx = -glm_deg(cam->rx),
						.payload.player_pos.ry = glm_deg(cam->ry) - 90.0F,
						.payload.player_pos.vel_y = player->vel[1],
						.payload.player_pos.sprinting =
							player->data.local_player.sprinting,
						.payload.player_pos.flying =
							player->data.local_player.flying
					});
				}
			}
		} else
#endif
		{
			struct camera* cam = &gstate.camera;
			struct entity* player = gstate.local_player;
			if(player)
				clin_send_vehicle(0, player);
			if(player) {
				svin_rpc_try_send(&(struct server_rpc) {
					RPC_PLAYER_ID(0)
					.type = SRPC_PLAYER_POS,
					.payload.player_pos.x = player->pos[0],
					.payload.player_pos.y = player->pos[1],
					.payload.player_pos.z = player->pos[2],
					.payload.player_pos.rx = -glm_deg(cam->rx),
					.payload.player_pos.ry = glm_deg(cam->ry) - 90.0F,
					.payload.player_pos.vel_y = player->vel[1],
					.payload.player_pos.sprinting =
						player->data.local_player.sprinting,
					.payload.player_pos.flying =
						player->data.local_player.flying
				});
			}
		}
		last_pos_update = time_get();
	}
}

void clin_rpc_send(struct client_rpc* call) {
	struct client_rpc* empty;
	tchannel_receive(&clin_empty_msg, (void**)&empty, true);
	*empty = *call;
	tchannel_send(&clin_inbox, empty, true);
}

bool clin_rpc_try_send(struct client_rpc* call) {
	struct client_rpc* empty;
	if(!tchannel_receive(&clin_empty_msg, (void**)&empty, false))
		return false;

	*empty = *call;
	if(!tchannel_send(&clin_inbox, empty, false)) {
		tchannel_send(&clin_empty_msg, empty, true);
		return false;
	}

	return true;
}
