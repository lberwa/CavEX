/*
	Copyright (c) 2023 ByteBit/xtreme8000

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

#include "../block/blocks_data.h"
#include "../graphics/render_entity.h"
#include "../graphics/render_model.h"
#include "../platform/input.h"
#include "../platform/gfx.h"
#include <stdio.h>

#if 0
#define CAVEX_DEBUG_PRINTF(...) printf(__VA_ARGS__)
#else
#define CAVEX_DEBUG_PRINTF(...) ((void)0)
#endif
#include "../game/game_state.h"
#include "../network/server_local.h"
#include "../network/server_interface.h"
#include "../sound/sound.h"
#include "../sound/block_sound.h"
#include "../item/inventory.h"
#include "entity.h"

#define EYE_HEIGHT 1.62F
#define PLAYER_HITBOX_WIDTH 0.6F
#define PLAYER_HITBOX_HEIGHT 1.8F
#define PLAYER_MODEL_Y_OFFSET 1.125F
#define PLAYER_HEAD_YAW_LIMIT glm_rad(45.0F)
#define PLAYER_BODY_FOLLOW_IDLE 0.18F
#define PLAYER_BODY_FOLLOW_MOVING 0.28F
#define FLY_SPEED 0.4F

static void minecart_rider_slope_offset(const struct entity* cart,
										float* x, float* z) {
	/* The minecart model is 5/16 blocks high at its centre and is rotated
	 * around its bottom edge.  Projecting that centre through a 45 degree
	 * slope gives the exact horizontal midpoint offset. */
	const float centre_offset = 0.3125f * 0.70710678f;
	*x = 0.0f;
	*z = 0.0f;

	switch(cart->data.minecart.rail_meta & 0x07) {
		case 2: *x = -centre_offset; break; /* rises east */
		case 3: *x =  centre_offset; break; /* rises west */
		case 4: *z =  centre_offset; break; /* rises north */
		case 5: *z = -centre_offset; break; /* rises south */
		default: break;
	}
}

bool detect_double_tap(bool pressed, int* window) {
	if(!pressed) {
		if(*window > 0)
			(*window)--;
		return false;
	}
	if(*window > 0) {
		*window = 0;
		return true;
	}
	*window = JUMP_TAP_WINDOW;
	return false;
}

static float angle_normalize(float angle) {
	while(angle > GLM_PI)
		angle -= 2.0F * GLM_PI;
	while(angle < -GLM_PI)
		angle += 2.0F * GLM_PI;
	return angle;
}

static float angle_lerp(float from, float to, float t) {
	return from + angle_normalize(to - from) * t;
}

static size_t getBoundingBox(const struct entity* e, struct AABB* out) {
	assert(e && out);
	aabb_setsize_centered(out, PLAYER_HITBOX_WIDTH, PLAYER_HITBOX_HEIGHT,
	                      PLAYER_HITBOX_WIDTH);
	aabb_translate(out, e->pos[0],
	               e->pos[1] + PLAYER_HITBOX_HEIGHT / 2.0F - EYE_HEIGHT,
				   e->pos[2]);
	return 1;
}

static bool trapdoor_step_ignore_valid;
static int trapdoor_step_ignore_x;
static int trapdoor_step_ignore_y;
static int trapdoor_step_ignore_z;

static bool trapdoor_step_collision(struct AABB* entity,
									 struct block_info* block_info) {
	if(trapdoor_step_ignore_valid
	   && block_info->x == trapdoor_step_ignore_x
	   && block_info->y == trapdoor_step_ignore_y
	   && block_info->z == trapdoor_step_ignore_z)
		return false;

	if(!entity_block_aabb_test(entity, block_info))
		return false;

	return true;
}

static void liquid_aabb(struct AABB* out, struct block_info* blk_info) {
	int block_height = (blk_info->block->metadata & 0x8) ?
		16 :
		(8 - blk_info->block->metadata) * 2 * 7 / 8;
	aabb_setsize(out, 1.0F, (float)block_height / 16.0F, 1.0F);
	aabb_translate(out, blk_info->x, blk_info->y, blk_info->z);
}

static bool test_in_lava(struct AABB* entity, struct block_info* blk_info) {
	if(blk_info->block->type != BLOCK_LAVA_FLOW
	   && blk_info->block->type != BLOCK_LAVA_STILL)
		return false;

	struct AABB bbox;
	liquid_aabb(&bbox, blk_info);
	return aabb_intersection(entity, &bbox);
}

static bool test_in_water(struct AABB* entity, struct block_info* blk_info) {
	if(blk_info->block->type != BLOCK_WATER_FLOW
	   && blk_info->block->type != BLOCK_WATER_STILL)
		return false;

	struct AABB bbox;
	liquid_aabb(&bbox, blk_info);
	return aabb_intersection(entity, &bbox);
}

static bool test_in_liquid(struct AABB* entity, struct block_info* blk_info) {
	return test_in_water(entity, blk_info) || test_in_lava(entity, blk_info);
}

static void entity_render(struct entity* e, mat4 view, float td) {
	assert(e);

	if(e == gstate.local_player)
		return;

	vec3 p;
	glm_vec3_lerp(e->pos_old, e->pos, td, p);

	float model_y = p[1] - EYE_HEIGHT + PLAYER_MODEL_Y_OFFSET;
	struct block_data blk_feet = {0};
	struct block_data blk_body = {0};
	struct block_data blk_head = {0};
	entity_get_block(e, floorf(p[0]), floorf(model_y + 0.2F), floorf(p[2]),
	                 &blk_feet);
	entity_get_block(e, floorf(p[0]), floorf(model_y + 1.0F), floorf(p[2]),
	                 &blk_body);
	entity_get_block(e, floorf(p[0]), floorf(model_y + 1.7F), floorf(p[2]),
	                 &blk_head);
	uint8_t sky_light = blk_feet.sky_light;
	if(blk_body.sky_light > sky_light)
		sky_light = blk_body.sky_light;
	if(blk_head.sky_light > sky_light)
		sky_light = blk_head.sky_light;
	uint8_t torch_light = blk_feet.torch_light;
	if(blk_body.torch_light > torch_light)
		torch_light = blk_body.torch_light;
	if(blk_head.torch_light > torch_light)
		torch_light = blk_head.torch_light;
	render_entity_update_light((torch_light << 4) | sky_light);

	float body_yaw = angle_lerp(e->data.local_player.body_yaw_old,
	                            e->data.local_player.body_yaw, td);
	float head_yaw = angle_normalize(e->orient[0] - body_yaw);
	float head_pitch = glm_deg(e->orient[1]) - 90.0F;

	mat4 model, mv;
	glm_translate_make(model,
	                   (vec3) {p[0], p[1] - EYE_HEIGHT + PLAYER_MODEL_Y_OFFSET,
	                           p[2]});
	glm_rotate_y(model, glm_rad(glm_deg(body_yaw)), model);
	glm_scale_uni(model, 1.0f / 16.0f);
	glm_translate(model, (vec3) {0.0f, 10.0f, 0.0f});
	glm_mat4_mul(view, model, mv);

	float dx = e->pos[0] - e->pos_old[0];
	float dz = e->pos[2] - e->pos_old[2];
	float walk_speed = sqrtf(dx * dx + dz * dz);
	#ifdef SPLITSCREEN
	int player_index = e->data.local_player.player_index;
	#else
	int player_index = 0;
	#endif
	float t = time_diff_s(gstate.world_time_start, time_get());
	float foot_angle
		= walk_speed > 0.001f ? sinf(t * 2.0f * GLM_PI * 2.0f) * 30.0f : 0.0f;
	float arm_angle = foot_angle;
	if(player_index >= 0 && player_index < 4) {
		const struct held_anim* anim
			= &gstate.held_item_animations[player_index];
		float punch_lerp
			= time_diff_s(anim->punch.start, time_get()) / 0.4F;
		if(punch_lerp >= 0.0F && punch_lerp < 1.0F) {
			if(anim->punch.place)
				punch_lerp = 1.0F - glm_clamp(punch_lerp * 4.0F, 0, 1);
			arm_angle += sinf(punch_lerp * GLM_PI) * 30.0F;
		}
	}

	struct item_data held_item, helmet, chestplate, leggings, boots;
	struct item_data *held_ptr = NULL, *helmet_ptr = NULL, *chest_ptr = NULL,
	                 *legs_ptr = NULL, *boots_ptr = NULL;
	struct window_container* wc
		= gstate.windows_by_player[player_index][WINDOWC_INVENTORY];
	if(wc) {
		struct inventory* inv = windowc_get_latest(wc);
		held_ptr = inventory_get_hotbar_item(inv, &held_item) ? &held_item : NULL;
		helmet_ptr = inventory_get_slot(inv, INVENTORY_SLOT_ARMOR + 0, &helmet) ?
			&helmet :
			NULL;
		chest_ptr
			= inventory_get_slot(inv, INVENTORY_SLOT_ARMOR + 1, &chestplate) ?
				  &chestplate :
				  NULL;
		legs_ptr = inventory_get_slot(inv, INVENTORY_SLOT_ARMOR + 2, &leggings) ?
			&leggings :
			NULL;
		boots_ptr = inventory_get_slot(inv, INVENTORY_SLOT_ARMOR + 3, &boots) ?
			&boots :
			NULL;
	}

	gfx_lighting(false);
	render_model_player(mv, head_pitch, glm_deg(head_yaw), foot_angle,
	                    arm_angle, held_ptr, helmet_ptr, chest_ptr, legs_ptr,
	                    boots_ptr);
	gfx_lighting(true);

	struct AABB shadow_bb;
	aabb_setsize_centered(&shadow_bb, 0.25f, 0.25f, 0.25f);
	aabb_translate(&shadow_bb, p[0], p[1] - EYE_HEIGHT + 0.04f, p[2]);
	entity_shadow(e, &shadow_bb, view);
}

static bool onLeftClick(struct entity* e) {
	assert(e);
#ifdef SPLITSCREEN
	svin_rpc_try_send(&(struct server_rpc) {
		RPC_PLAYER_ID(gstate_active_player())
		.type = SRPC_PLAYER_ATTACK,
		.payload.player_attack.target_player_id
			= (uint8_t)e->data.local_player.player_index,
	});
#endif
	return true;
}

static bool entity_tick(struct entity* e) {
	assert(e);
#ifdef SPLITSCREEN
	int player_index = e->data.local_player.player_index;
#else
	int player_index = 0;
#endif

#ifdef TEST_MULTIPLAYER_INPUT
	// Debug: verify per-entity input routing (WASD should only affect player 0,
	// IJKL only player 1).
	static ptime_t last_dbg_by_player[4];
	ptime_t now = time_get();
	if(player_index >= 0 && player_index < 4
	   && time_diff_ms(last_dbg_by_player[player_index], now) >= 250) {
		bool f = input_held(IB_FORWARD, player_index);
		bool b = input_held(IB_BACKWARD, player_index);
		bool l = input_held(IB_LEFT, player_index);
		bool r = input_held(IB_RIGHT, player_index);
		if(f || b || l || r) {
			CAVEX_DEBUG_PRINTF("[entity_local_player tick] ent=%u pidx=%d held F=%d B=%d L=%d R=%d\n",
				   (unsigned)e->id, player_index, (int)f, (int)b, (int)l,
				   (int)r);
		}
		last_dbg_by_player[player_index] = now;
	}
#endif

	// MINECART CONTROL: detect cart by scanning entities for occupant_id == player id
	dict_entity_it_t it;
	dict_entity_it(it, gstate.entities);
	while(!dict_entity_end_p(it)) {
		dict_entity_itref_t *ref = dict_entity_ref(it);      // ref is a pointer to pair { key, value* }
		struct entity* cart = ref->value;                   // value is struct entity*, so deref once
		if(cart && cart->type == ENTITY_MINECART &&
		   cart->data.minecart.occupied &&
		   cart->data.minecart.occupant_id == e->id) {

			// Only allow control if we're really the rider
			bool accelerate = input_held(IB_FORWARD, player_index);
			bool brake_or_reverse = input_held(IB_BACKWARD, player_index);
			if(accelerate)
				cart->data.minecart.speed += 0.01f;
			if(brake_or_reverse)
				cart->data.minecart.speed -= 0.01f;
			if(accelerate || brake_or_reverse)
				cart->data.minecart.slope_restarts = 0;

			// Clamp speed to a safe limit
			if(cart->data.minecart.speed >  0.3f) cart->data.minecart.speed =  0.3f;
			if(cart->data.minecart.speed < -0.3f) cart->data.minecart.speed = -0.3f;

			// Dismount
			if(input_pressed(IB_JUMP, player_index)) {
				cart->data.minecart.occupied   = false;
				cart->data.minecart.occupant_id = 0;
				// Lift player a little to avoid clipping into the cart
				e->pos[1] += 1.2f;
			}

			// Follow both interpolation endpoints so the camera stays centered
			// over the cart instead of jumping once per simulation tick.
			float rider_x, rider_z;
			minecart_rider_slope_offset(cart, &rider_x, &rider_z);
			glm_vec3_copy(cart->pos_old, e->pos_old);
			glm_vec3_copy(cart->pos, e->pos);
			e->pos_old[0] += rider_x;
			e->pos_old[2] += rider_z;
			e->pos[0] += rider_x;
			e->pos[2] += rider_z;
			e->pos_old[1] += 1.0f;
			e->pos[1] += 1.0f;

			return false; // skip walking physics when riding
		}
		dict_entity_next(it);
	}

	// BOAT CONTROL: while mounted (client boat passenger_id == our id), forward
	// the steer intent to the SERVER-authoritative boat via SRPC_BOAT_CONTROL and
	// ride along by snapping the camera onto the (server-synced) hull. The physics
	// run only on the server; the client interpolates -> smooth, correct speed,
	// no client/server tug-of-war (which caused the jitter + slowdown).
	dict_entity_it_t bit;
	dict_entity_it(bit, gstate.entities);
	while(!dict_entity_end_p(bit)) {
		dict_entity_itref_t* bref = dict_entity_ref(bit);
		struct entity* boat = bref->value;
		// Rider is stored as (id + 1); see the note in entity_boat.c onRightClick.
		// This keeps an empty boat (passenger_id == 0) from matching player id 0.
		if(boat && boat->type == ENTITY_BOAT
		   && boat->data.boat.passenger_id == e->id + 1) {

			// Only read steer input when input is captured, i.e. no GUI is open.
			// Otherwise the boat keeps responding to WASD while the inventory or
			// game menu is up.
			int forward = 0, turn = 0;
			bool powered = false, dismount = false;
			if(e->data.local_player.capture_input) {
				if(input_held(IB_FORWARD, player_index))  forward += 1;
				if(input_held(IB_BACKWARD, player_index)) forward -= 1;
				if(input_held(IB_RIGHT, player_index))     turn += 1;
				if(input_held(IB_LEFT, player_index))      turn -= 1;

				// Motor (issue #33): powered while the selected hotbar item is the
				// boat motor. Computed client-side and sent along, so a plain boat
				// and a motorised one are genuinely different in behaviour.
				struct item_data held;
				powered
					= inventory_get_hotbar_item(
						  windowc_get_latest(gstate_windows()[WINDOWC_INVENTORY]),
						  &held)
					&& held.id == ITEM_MOTOR;

				dismount = input_pressed(IB_JUMP, player_index)
						|| input_pressed(IB_SNEAK, player_index);
			}

			// Drive the CLIENT boat (the one that is rendered and runs its own
			// physics client-side, since CRPC_ENTITY_MOVE is disabled here).
			boat->data.boat.control_forward = forward;
			boat->data.boat.control_turn = turn;
			boat->data.boat.powered = powered;

			// Also forward to the server copy so it stays in sync (used e.g. for
			// the item drop position when the hull is destroyed).
			svin_rpc_send(&(struct server_rpc) {
				RPC_PLAYER_ID(player_index)
				.type = SRPC_BOAT_CONTROL,
				.payload.boat_control.entity_id = boat->id,
				.payload.boat_control.forward = forward,
				.payload.boat_control.turn = turn,
				.payload.boat_control.dismount = dismount,
				.payload.boat_control.powered = powered,
			});

			if(dismount) {
				boat->data.boat.passenger_id = 0;
				boat->rightClickText = "Ride";
				e->pos[1] += 1.2f;
			} else {
				// Ride along: copy BOTH pos_old and pos from the hull so the
				// camera interpolates in lockstep with the boat. Setting
				// pos_old = pos instead (no interpolation gap) makes the camera
				// jump in 20 Hz steps while the boat renders at 60 Hz -> jitter.
				glm_vec3_copy(boat->pos_old, e->pos_old);
				glm_vec3_copy(boat->pos, e->pos);
				e->pos_old[1] += 1.0f;
				e->pos[1] += 1.0f;
			}

			return false; // skip walking physics when riding
		}
		dict_entity_next(bit);
	}

	// ---------- normal player physics ----------
	glm_vec3_copy(e->pos, e->pos_old);
	glm_vec2_copy(e->orient, e->orient_old);
	e->data.local_player.walk_bob_old = e->data.local_player.walk_bob;

	for(int k = 0; k < 3; k++)
		if(fabsf(e->vel[k]) < 0.005F)
			e->vel[k] = 0.0F;

	struct AABB bbox;
	aabb_setsize_centered(&bbox, PLAYER_HITBOX_WIDTH, 1.0F,
	                      PLAYER_HITBOX_WIDTH);
	aabb_translate(&bbox, e->pos[0],
	               e->pos[1] + PLAYER_HITBOX_HEIGHT / 2.0F - EYE_HEIGHT,
	               e->pos[2]);

	bool in_water = entity_intersection(e, &bbox, test_in_water);
	bool in_lava  = entity_intersection(e, &bbox, test_in_lava)
		|| e->pos[1] <= WORLD_FALL_BOUNDARY_Y;
	struct block_data climb_blk = {.type = BLOCK_AIR};
	bool on_climbable = entity_get_block(e, floorf(e->pos[0]),
	                                     floorf(e->pos[1] - EYE_HEIGHT),
	                                     floorf(e->pos[2]), &climb_blk)
		&& (climb_blk.type == BLOCK_LADDER || climb_blk.type == BLOCK_VINE);

	float slipperiness = (in_lava || in_water) ? 1.0F : (e->on_ground ? 0.6F : 1.0F);

	int  forward = 0;
	int  strafe  = 0;
	bool jumping = false;

	bool sneaking = false;
	if(e->data.local_player.capture_input) {
		if(input_held(IB_FORWARD, player_index))  forward++;
		if(input_held(IB_BACKWARD, player_index)) forward--;
		if(input_held(IB_RIGHT, player_index))    strafe++;
		if(input_held(IB_LEFT, player_index))     strafe--;
		jumping = input_held(IB_JUMP, player_index);
		sneaking = input_held(IB_SNEAK, player_index);

		bool forward_held = forward > 0;
		bool forward_edge = forward_held
			&& !e->data.local_player.forward_held_prev;
		e->data.local_player.forward_held_prev = forward_held;
		if(detect_double_tap(forward_edge,
		                     &e->data.local_player.sprint_tap_window))
			e->data.local_player.sprinting = true;
		if(!forward_held)
			e->data.local_player.sprinting = false;

		bool jump_edge = jumping && !e->data.local_player.jump_held_prev;
		e->data.local_player.jump_held_prev = jumping;
		if(e->data.local_player.creative
		   && detect_double_tap(jump_edge, &e->data.local_player.jump_tap_window))
			e->data.local_player.flying = !e->data.local_player.flying;
	} else {
		e->data.local_player.jump_tap_window = 0;
		e->data.local_player.jump_held_prev = false;
		e->data.local_player.sprint_tap_window = 0;
		e->data.local_player.forward_held_prev = false;
		e->data.local_player.sprinting = false;
	}

	if(!e->data.local_player.creative)
		e->data.local_player.flying = false;
	if(!e->data.local_player.creative && e->food < 7)
		e->data.local_player.sprinting = false;

#ifdef PLATFORM_PC
#ifdef MOVE_DEBUG
	static ptime_t last_move_dbg[4];
	ptime_t move_dbg_now = time_get();
	if(player_index >= 0 && player_index < 4
	   && time_diff_ms(last_move_dbg[player_index], move_dbg_now) >= 200
	   && (forward != 0 || strafe != 0 || jumping)) {
		CAVEX_DEBUG_PRINTF("[entity_move] pidx=%d capture=%d forward=%d strafe=%d jump=%d orient=(%.3f, %.3f)\n",
			   player_index, (int)e->data.local_player.capture_input, forward,
			   strafe, (int)jumping, e->orient[0], e->orient[1]);
		last_move_dbg[player_index] = move_dbg_now;
	}
#endif
#endif

	e->data.local_player.body_yaw_old = e->data.local_player.body_yaw;

	int dist = forward * forward + strafe * strafe;
	if(dist > 0) {
		float distf = fmaxf(sqrtf(dist), 1.0F);
		float dx = (forward * sinf(e->orient[0]) - strafe * cosf(e->orient[0])) / distf;
		float dy = (strafe  * sinf(e->orient[0]) + forward * cosf(e->orient[0])) / distf;
#ifdef FAST_MOVING
		if (gstate.fast_moving) {
			e->vel[0] += 0.5F * powf(0.6F / slipperiness, 3.0F) * dx;
			e->vel[2] += 0.5F * powf(0.6F / slipperiness, 3.0F) * dy;
		} else {
#endif
			float movement_accel = e->data.local_player.sprinting ? 0.15F : 0.1F;
			e->vel[0] += movement_accel * powf(0.6F / slipperiness, 3.0F) * dx;
			e->vel[2] += movement_accel * powf(0.6F / slipperiness, 3.0F) * dy;
#ifdef FAST_MOVING
		}
#endif

	}

	if(e->data.local_player.jump_ticks > 0)
		e->data.local_player.jump_ticks--;

	bool flying = e->data.local_player.flying;

	if(flying) {
		if(jumping)
			e->vel[1] = FLY_SPEED;
		else if(sneaking)
			e->vel[1] = -FLY_SPEED;
		else
			e->vel[1] = 0.0F;
		e->data.local_player.jump_ticks = 0;
	} else if(jumping) {
		if(in_water || in_lava) {
			e->vel[1] += 0.04F;
		} else if(e->on_ground && e->data.local_player.jump_ticks == 0) {
			e->vel[1] = 0.42F;
			e->data.local_player.jump_ticks = 10;
		}
	} else {
		e->data.local_player.jump_ticks = 0;
	}

	aabb_setsize_centered(&bbox, PLAYER_HITBOX_WIDTH, PLAYER_HITBOX_HEIGHT,
	                      PLAYER_HITBOX_WIDTH);
	aabb_translate(&bbox, 0.0F, PLAYER_HITBOX_HEIGHT / 2.0F - EYE_HEIGHT, 0.0F);

	// Unstuck (cheap vertical nudge)
	struct AABB tmp1 = bbox, tmp2 = bbox;
	float unstuck_move = 0.01F;
	aabb_translate(&tmp1, e->pos[0], e->pos[1], e->pos[2]);
	aabb_translate(&tmp2, e->pos[0], e->pos[1] + unstuck_move, e->pos[2]);
	if(entity_aabb_intersection(e, &tmp1) && !entity_aabb_intersection(e, &tmp2)) {
		e->pos[1] += unstuck_move;
	}

	vec3 new_pos, new_vel;
	glm_vec3_copy(e->pos, new_pos);
	glm_vec3_copy(e->vel, new_vel);

	bool collision_xz = false;
	for(int k = 0; k < 3; k++)
		entity_try_move(e, e->pos, e->vel, &bbox, (size_t[]){1, 0, 2}[k],
		                &collision_xz, &e->on_ground);

	if(e->on_ground) {
		bool collision = false;
		bool ground    = e->on_ground;
		bool stepped   = false;
		const float step_dx = new_vel[0];
		const float step_dz = new_vel[2];

		new_vel[1] = 0.6F;
		entity_try_move(e, new_pos, new_vel, &bbox, 1, &collision, &ground);

		new_vel[1] = 0.0F;
		entity_try_move(e, new_pos, new_vel, &bbox, 0, &collision, &ground);
		entity_try_move(e, new_pos, new_vel, &bbox, 2, &collision, &ground);

		new_vel[1] = -0.6F;
		entity_try_move(e, new_pos, new_vel, &bbox, 1, &collision, &ground);

		if(new_pos[1] > e->pos_old[1]
		   && glm_vec3_distance2(e->pos_old, e->pos) < glm_vec3_distance2(e->pos_old, new_pos)) {
			collision_xz = collision;
			e->on_ground = ground;
			glm_vec3_copy(new_pos, e->pos);
			glm_vec3_copy(new_vel, e->vel);
			stepped = true;
		}

		if(!stepped) {
			const float candidate_x = e->pos[0] + step_dx;
			const float candidate_z = e->pos[2] + step_dz;
			const float feet_y = e->pos[1] - EYE_HEIGHT;
			const int min_x = (int)floorf(candidate_x - PLAYER_HITBOX_WIDTH / 2.0F);
			const int max_x = (int)floorf(candidate_x + PLAYER_HITBOX_WIDTH / 2.0F);
			const int min_z = (int)floorf(candidate_z - PLAYER_HITBOX_WIDTH / 2.0F);
			const int max_z = (int)floorf(candidate_z + PLAYER_HITBOX_WIDTH / 2.0F);
			const int min_y = (int)floorf(feet_y) - 1;
			const int max_y = (int)floorf(feet_y) + 1;
			float trapdoor_step = 1.0F;
			int found_trapdoor_x = 0;
			int found_trapdoor_y = 0;
			int found_trapdoor_z = 0;

			for(int trap_x = min_x; trap_x <= max_x; trap_x++) {
				for(int trap_z = min_z; trap_z <= max_z; trap_z++) {
					for(int trap_y = min_y; trap_y <= max_y; trap_y++) {
						struct block_data trapdoor;
						if(!entity_get_block(e, trap_x, trap_y, trap_z, &trapdoor)
						   || trapdoor.type != BLOCK_TRAP_DOOR
						   || (trapdoor.metadata & 0x04)
						   || (trapdoor.metadata & 0x08))
							continue;

						float step = (float)trap_y + 0.1875F - feet_y;
						if(step > 0.001F && step < trapdoor_step && step <= 0.6F) {
							trapdoor_step = step;
							found_trapdoor_x = trap_x;
							found_trapdoor_y = trap_y;
							found_trapdoor_z = trap_z;
						}
					}
				}
			}

			if(trapdoor_step < 1.0F) {
				vec3 trapdoor_pos = {
					candidate_x,
					e->pos[1] + trapdoor_step,
					candidate_z
				};
				struct AABB trapdoor_bbox = bbox;
				aabb_translate(&trapdoor_bbox, trapdoor_pos[0],
				               trapdoor_pos[1], trapdoor_pos[2]);

				trapdoor_step_ignore_valid = true;
				trapdoor_step_ignore_x = found_trapdoor_x;
				trapdoor_step_ignore_y = found_trapdoor_y;
				trapdoor_step_ignore_z = found_trapdoor_z;
				if(!entity_intersection(e, &trapdoor_bbox,
				                       trapdoor_step_collision)) {
					new_vel[1] = 0.0F;
					collision_xz = true;
					e->on_ground = true;
					glm_vec3_copy(trapdoor_pos, e->pos);
					glm_vec3_copy(new_vel, e->vel);
				}
				trapdoor_step_ignore_valid = false;
			}
		}
	}

	if(flying) {
		e->vel[0] *= slipperiness * 0.91F;
		e->vel[2] *= slipperiness * 0.91F;
	} else if(in_lava) {
		e->vel[0] *= 0.5F;
		e->vel[2] *= 0.5F;
		e->vel[1]  = e->vel[1] * 0.5F - 0.02F;
	} else if(in_water) {
		e->vel[0] *= 0.8F;
		e->vel[2] *= 0.8F;
		e->vel[1]  = e->vel[1] * 0.8F - 0.02F;
	} else {
		e->vel[0] *= slipperiness * 0.91F;
		e->vel[2] *= slipperiness * 0.91F;
		e->vel[1] -= 0.08F;

		struct block_data blk;
		if(entity_get_block(e, floorf(e->pos[0]), floorf(e->pos[1] - EYE_HEIGHT), floorf(e->pos[2]), &blk)
		   && (blk.type == BLOCK_LADDER || blk.type == BLOCK_VINE)) {
			if(collision_xz) e->vel[1] = 0.12F;
			e->vel[0] = fmaxf(fminf(e->vel[0], 0.15F), -0.15F);
			e->vel[1] = fmaxf(e->vel[1], -0.15F);
			e->vel[2] = fmaxf(fminf(e->vel[2], 0.15F), -0.15F);
		}
		e->vel[1] *= 0.98F;
	}

	if(!flying && collision_xz && (in_lava || in_water)) {
		struct AABB tmp;
		aabb_setsize_centered(&tmp, PLAYER_HITBOX_WIDTH, PLAYER_HITBOX_HEIGHT,
		                      PLAYER_HITBOX_WIDTH);
		aabb_translate(&tmp, e->pos[0] + e->vel[0],
		               e->pos[1] + e->vel[1]
		                   + PLAYER_HITBOX_HEIGHT / 2.0F - EYE_HEIGHT + 0.6F,
		               e->pos[2] + e->vel[2]);
		if(!entity_intersection(e, &tmp, test_in_liquid))
			e->vel[1] = 0.3F;
	}

	// update client-side oxygen bar
#ifdef SPLITSCREEN
	if(in_water)
		gstate.oxygen_arr[player_index]--;
	else
		gstate.oxygen_arr[player_index] = MAX_OXYGEN;
#else
	if(gstate.in_water) gstate.oxygen--;
	else gstate.oxygen = MAX_OXYGEN;
#endif

	vec3 movement_delta;
	entity_get_delta(e, movement_delta);
	float walk_speed = sqrtf(movement_delta[0] * movement_delta[0]
	                         + movement_delta[2] * movement_delta[2]);
	bool entered_water = in_water && !e->data.local_player.was_in_water;
	e->data.local_player.was_in_water = in_water;
	if(e->data.local_player.water_splash_cooldown > 0)
		e->data.local_player.water_splash_cooldown--;

	float bob_target = (walk_speed > 0.001f && e->on_ground) ? 1.0f : 0.0f;
	e->data.local_player.walk_bob_speed += (bob_target - e->data.local_player.walk_bob_speed) * 0.1f;
	e->data.local_player.walk_bob += walk_speed * GLM_PI;

	if(gstate.world_loaded && !in_water && !in_lava && e->on_ground
	   && walk_speed > 0.001f
	   && e->data.local_player.walk_bob >= e->data.local_player.step_bob_next) {
		struct block_data step_blk;
		if(entity_get_block(e, floorf(e->pos[0]),
		                    floorf(e->pos[1] - EYE_HEIGHT) - 1,
		                    floorf(e->pos[2]), &step_blk)
		   && step_blk.type != BLOCK_AIR) {
			play_step_sound_at(step_blk.type, e->pos[0],
			                   e->pos[1] - EYE_HEIGHT, e->pos[2],
			                   gstate.settings.step_volume);
		}
		e->data.local_player.step_bob_next
			= e->data.local_player.walk_bob + GLM_PI;
	}
	if(gstate.world_loaded && (entered_water
	   || (in_water && fabsf(movement_delta[1]) > 0.01f))
	   && e->data.local_player.water_splash_cooldown == 0) {
		if(in_water) {
			sound_play_at_vol((enum pcm_sound)(pcm_splash + rand() % 2),
			                  e->pos[0], e->pos[1] - EYE_HEIGHT, e->pos[2],
			                  gstate.settings.step_volume);
			e->data.local_player.water_splash_cooldown = 10;
		}
	}
	if(gstate.world_loaded && on_climbable && !e->on_ground
	   && walk_speed > 0.001f
	   && e->data.local_player.walk_bob >= e->data.local_player.step_bob_next) {
		play_step_sound_at(BLOCK_PLANKS, e->pos[0],
		                   e->pos[1] - EYE_HEIGHT, e->pos[2],
		                   gstate.settings.step_volume);
		e->data.local_player.step_bob_next
			= e->data.local_player.walk_bob + GLM_PI;
	}

	float head_world_yaw = e->orient[0];
	float yaw_diff
		= angle_normalize(head_world_yaw - e->data.local_player.body_yaw);
	float follow_factor = walk_speed > 0.001F ? PLAYER_BODY_FOLLOW_MOVING :
	                                          PLAYER_BODY_FOLLOW_IDLE;
	entity_blend_body_to_head(&e->data.local_player.body_yaw, head_world_yaw,
	                          follow_factor);
	yaw_diff = angle_normalize(head_world_yaw - e->data.local_player.body_yaw);
	if(yaw_diff > PLAYER_HEAD_YAW_LIMIT)
		e->data.local_player.body_yaw
			= angle_normalize(head_world_yaw - PLAYER_HEAD_YAW_LIMIT);
	else if(yaw_diff < -PLAYER_HEAD_YAW_LIMIT)
		e->data.local_player.body_yaw
			= angle_normalize(head_world_yaw + PLAYER_HEAD_YAW_LIMIT);

	return false;
}
bool entity_local_player_block_collide(vec3 pos, struct block_info* blk_info) {
	assert(pos && blk_info);

	struct AABB bbox;
	aabb_setsize_centered(&bbox, PLAYER_HITBOX_WIDTH, PLAYER_HITBOX_HEIGHT,
	                      PLAYER_HITBOX_WIDTH);
	aabb_translate(&bbox, pos[0],
	               PLAYER_HITBOX_HEIGHT / 2.0F - EYE_HEIGHT + pos[1], pos[2]);

	return entity_block_aabb_test(&bbox, blk_info);
}

	void entity_local_player(uint32_t id, struct entity* e, struct world* w) {
		assert(e && w);

	entity_default_init(e, false, w);
	e->id = id;
	e->tick_server = NULL;
	e->tick_client = entity_tick;
	e->render = entity_render;
	e->teleport = entity_default_teleport;
	e->type = ENTITY_LOCAL_PLAYER;
	e->name = "Player";
	e->getBoundingBox = getBoundingBox;
	e->data.local_player.capture_input = true;
	// `player_index` is assigned by the caller (e.g. splitscreen setup).
	// Do not overwrite it here, otherwise all local players end up with index 0.
	    e->leftClickText = "Attack";
	    e->onLeftClick   = onLeftClick;
	    e->rightClickText = NULL;
	    e->onRightClick   = NULL;
	e->health = MAX_PLAYER_HEALTH;
	e->food = MAX_PLAYER_FOOD;
	e->saturation = MAX_PLAYER_FOOD;
		e->data.local_player.jump_ticks = 0;
		e->data.local_player.body_yaw = e->orient[0];
		e->data.local_player.body_yaw_old = e->orient[0];
		e->data.local_player.flying = false;
		e->data.local_player.creative = false;
		e->data.local_player.jump_tap_window = 0;
		e->data.local_player.jump_held_prev = false;
		/* Die Entity wird per malloc() (ungenullt) erzeugt; diese Bob-Felder
		 * MUESSEN initialisiert werden. Sonst startet walk_bob als Heap-Muell,
		 * der gelegentlich ein NaN-Bitmuster ist. Da walk_bob nur per += und
		 * walk_bob_old=walk_bob fortgeschrieben wird, bleibt ein NaN dauerhaft
		 * und vergiftet via Kamera-Bob die komplette View-Matrix (NaN*0=NaN),
		 * wodurch die 3D-Welt unsichtbar wird. */
		e->data.local_player.walk_bob = 0.0f;
		e->data.local_player.walk_bob_old = 0.0f;
		e->data.local_player.walk_bob_speed = 0.0f;
		e->data.local_player.step_bob_next = 0.0f;
		e->data.local_player.was_in_water = false;
		e->data.local_player.water_splash_cooldown = 0;
	}
