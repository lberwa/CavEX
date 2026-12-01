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

/* Another player as seen by this client: position/look come from the server
 * (CRPC_PLAYER_MOVE) and are interpolated, the model is the same as for the
 * local split-screen players. */

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../game/game_state.h"
#include "../graphics/render_entity.h"
#include "../graphics/render_model.h"
#include "../network/server_interface.h"
#include "../platform/gfx.h"
#include "../platform/time.h"
#include "entity.h"

#define EYE_HEIGHT 1.62F
#define PLAYER_HITBOX_WIDTH 0.6F
#define PLAYER_HITBOX_HEIGHT 1.8F
#define PLAYER_MODEL_Y_OFFSET 1.125F
/* the body turns with the head once it is this far off (radians) */
#define BODY_MAX_TWIST 0.87F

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

/* the vehicle this player is riding (client entity), or NULL */
static struct entity* riding_vehicle(struct entity* e) {
	uint32_t vid = e->data.remote_player.vehicle_id;
	if(!vid)
		return NULL;
	struct entity** vptr = dict_entity_get(gstate.entities, vid - 1);
	if(!vptr || !*vptr) {
		e->data.remote_player.vehicle_id = 0; /* vehicle is gone */
		return NULL;
	}
	return *vptr;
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

static bool tick_client(struct entity* e) {
	assert(e);
	if(e->delay_destroy == 0)
		return true;

	struct entity_remote_player* rp = &e->data.remote_player;
	glm_vec3_copy(e->pos, e->pos_old);
	glm_vec2_copy(e->orient, e->orient_old);
	struct entity* v = riding_vehicle(e);
	if(v) {
		glm_vec3_add(v->pos, rp->rider_off, e->pos);
		glm_vec3_copy(e->pos, e->network_pos); /* no jump when getting off */
	} else {
		glm_vec3_lerp(e->pos, e->network_pos, 0.4F, e->pos);
	}
	e->orient[0] = angle_lerp(e->orient[0], rp->network_orient[0], 0.5F);
	e->orient[1] += (rp->network_orient[1] - e->orient[1]) * 0.5F;

	/* body follows the walking direction, otherwise only when the head
	 * twists too far */
	rp->body_yaw_old = rp->body_yaw;
	float dx = e->pos[0] - e->pos_old[0];
	float dz = e->pos[2] - e->pos_old[2];
	if(dx * dx + dz * dz > 0.0004F) {
		rp->body_yaw = angle_lerp(rp->body_yaw, e->orient[0], 0.3F);
	} else {
		float twist = angle_normalize(e->orient[0] - rp->body_yaw);
		if(twist > BODY_MAX_TWIST)
			rp->body_yaw = angle_normalize(e->orient[0] - BODY_MAX_TWIST);
		else if(twist < -BODY_MAX_TWIST)
			rp->body_yaw = angle_normalize(e->orient[0] + BODY_MAX_TWIST);
	}
	return false;
}

static void render(struct entity* e, mat4 view, float td) {
	assert(e);
	struct entity_remote_player* rp = &e->data.remote_player;

	vec3 p;
	struct entity* v = riding_vehicle(e);
	if(v) {
		/* same interpolation as the vehicle itself -> no trailing */
		glm_vec3_lerp(v->pos_old, v->pos, td, p);
		glm_vec3_add(p, rp->rider_off, p);
	} else {
		glm_vec3_lerp(e->pos_old, e->pos, td, p);
	}
	float model_y = p[1] - EYE_HEIGHT + PLAYER_MODEL_Y_OFFSET;

	struct block_data blk_feet = {0}, blk_head = {0};
	entity_get_block(e, floorf(p[0]), floorf(model_y + 0.2F), floorf(p[2]),
					 &blk_feet);
	entity_get_block(e, floorf(p[0]), floorf(model_y + 1.7F), floorf(p[2]),
					 &blk_head);
	uint8_t sky = blk_feet.sky_light > blk_head.sky_light ? blk_feet.sky_light
														  : blk_head.sky_light;
	uint8_t torch = blk_feet.torch_light > blk_head.torch_light
		? blk_feet.torch_light
		: blk_head.torch_light;
	render_entity_update_light((torch << 4) | sky);

	float body_yaw = angle_lerp(rp->body_yaw_old, rp->body_yaw, td);
	float head_yaw = angle_normalize(e->orient[0] - body_yaw);
	float head_pitch = glm_deg(e->orient[1]) - 90.0F;

	mat4 model, mv;
	glm_translate_make(model, (vec3) {p[0], model_y, p[2]});
	glm_rotate_y(model, body_yaw, model);
	glm_scale_uni(model, 1.0F / 16.0F);
	glm_translate(model, (vec3) {0.0F, 10.0F, 0.0F});
	glm_mat4_mul(view, model, mv);

	float dx = e->pos[0] - e->pos_old[0];
	float dz = e->pos[2] - e->pos_old[2];
	float t = time_diff_s(gstate.world_time_start, time_get());
	float foot_angle = dx * dx + dz * dz > 0.000001F
		? sinf(t * 2.0F * GLM_PI * 2.0F) * 30.0F
		: 0.0F;
	float arm_angle = foot_angle;
	float punch = rp->punch_active
		? time_diff_s(rp->punch_start, time_get()) / 0.4F
		: 1.0F;
	if(punch >= 0.0F && punch < 1.0F) {
		if(rp->punch_place)
			punch = 1.0F - glm_clamp(punch * 4.0F, 0, 1);
		arm_angle += sinf(punch * GLM_PI) * 30.0F;
	}

	struct item_data* held = rp->held.id ? &rp->held : NULL;
	struct item_data* armor[4];
	for(int i = 0; i < 4; i++)
		armor[i] = rp->armor[i].id ? &rp->armor[i] : NULL;

	gfx_lighting(false);
	render_model_player(mv, head_pitch, glm_deg(head_yaw), foot_angle,
						arm_angle, held, armor[0], armor[1], armor[2],
						armor[3]);
	gfx_lighting(true);

	struct AABB shadow_bb;
	aabb_setsize_centered(&shadow_bb, 0.25F, 0.25F, 0.25F);
	aabb_translate(&shadow_bb, p[0], p[1] - EYE_HEIGHT + 0.04F, p[2]);
	entity_shadow(e, &shadow_bb, view);
}

static bool onLeftClick(struct entity* e) {
	assert(e);
#ifdef SPLITSCREEN
	svin_rpc_try_send(&(struct server_rpc) {
		RPC_PLAYER_ID(gstate_active_player())
		.type = SRPC_PLAYER_ATTACK,
		.payload.player_attack.target_player_id
			= (uint8_t)e->data.remote_player.slot,
		.payload.player_attack.by_slot = true,
	});
#endif
	return true;
}

static void teleport(struct entity* e, vec3 pos) {
	glm_vec3_copy(pos, e->pos);
	glm_vec3_copy(pos, e->pos_old);
	glm_vec3_copy(pos, e->network_pos);
}

void entity_remote_player(uint32_t id, struct entity* e, struct world* w,
						  uint16_t slot, const char* name) {
	assert(e && w);
	entity_default_init(e, false, w);
	e->id = id;
	e->type = ENTITY_REMOTE_PLAYER;
	e->name = "Player";
	e->tick_server = NULL;
	e->tick_client = tick_client;
	e->render = render;
	e->teleport = teleport;
	e->getBoundingBox = getBoundingBox;
	e->leftClickText = "Attack";
	e->onLeftClick = onLeftClick;
	e->rightClickText = NULL;
	e->onRightClick = NULL;
	e->health = MAX_PLAYER_HEALTH;

	struct entity_remote_player* rp = &e->data.remote_player;
	memset(rp, 0, sizeof(*rp));
	rp->slot = slot;
	snprintf(rp->name, sizeof(rp->name), "%s", name ? name : "");
	rp->punch_start = time_get();
	rp->punch_active = false;
}
