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

/* After the player count / controller screens: every local player picks an
 * account player (from the accounts linked to this console) or plays as a
 * guest (LAN and local only). */

#include <stdio.h>
#include <string.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/lobby_client.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define PR_DESIGN_W 460
#define PR_DESIGN_H 400

#define ARG_NONE (-100)
#define ARG_OK (-1)
#define ARG_BACK (-2)
#define ARG_SLOT 100

static int requested = ARG_NONE;
static char labels[4][80];
static char slot_labels[4][16];

static void pr_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

static int slot_count(void) {
	int n = splitscreen_player_count();
	return n < 1 ? 1 : n > 4 ? 4 : n;
}

/* all account players of the linked accounts, in order */
static int profile_count(void) {
	const struct lobby_accounts* acc = lobby_client_accounts();
	int n = 0;
	for(int a = 0; a < acc->count; a++)
		n += acc->entries[a].player_count;
	return n;
}

static const struct lobby_profile* profile_at(int index,
											  const char** account_name) {
	const struct lobby_accounts* acc = lobby_client_accounts();
	for(int a = 0; a < acc->count; a++) {
		if(index < acc->entries[a].player_count) {
			if(account_name)
				*account_name = acc->entries[a].name;
			return &acc->entries[a].players[index];
		}
		index -= acc->entries[a].player_count;
	}
	return NULL;
}

static int profile_index(const char* id) {
	for(int i = 0; i < profile_count(); i++)
		if(!strcmp(profile_at(i, NULL)->id, id))
			return i;
	return -1;
}

static bool used_by_other(int slot, const char* id) {
	for(int s = 0; s < slot_count(); s++)
		if(s != slot && !strcmp(gstate.settings.profile_id[s], id))
			return true;
	return false;
}

static void set_slot(int slot, const struct lobby_profile* p) {
	snprintf(gstate.settings.profile_id[slot],
			 sizeof(gstate.settings.profile_id[slot]), "%s", p ? p->id : "");
	snprintf(gstate.settings.profile_name[slot],
			 sizeof(gstate.settings.profile_name[slot]), "%s",
			 p ? p->name : "");
}

/* guest -> first free player -> next free player ... -> guest */
static void cycle_slot(int slot) {
	int n = profile_count();
	int cur = gstate.settings.profile_id[slot][0]
		? profile_index(gstate.settings.profile_id[slot])
		: -1;
	for(int i = cur + 1; i < n; i++) {
		const struct lobby_profile* p = profile_at(i, NULL);
		if(!used_by_other(slot, p->id)) {
			set_slot(slot, p);
			return;
		}
	}
	set_slot(slot, NULL);
}

static void screen_profiles_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;
	/* forget picks whose account was unlinked meanwhile */
	for(int i = 0; i < 4; i++)
		if(gstate.settings.profile_id[i][0]
		   && profile_index(gstate.settings.profile_id[i]) < 0)
			set_slot(i, NULL);
}

static void screen_profiles_update(struct screen* s, float dt) {
	if(requested != ARG_NONE) {
		int r = requested;
		requested = ARG_NONE;
		if(r == ARG_OK) {
			config_save_settings(&gstate.config_user);
			menu_screen_set(gstate.multiplayer_join ? &screen_network_worlds
													: &screen_select_world);
			return;
		} else if(r == ARG_BACK) {
			screen_back();
			return;
		} else if(r >= ARG_SLOT && r < ARG_SLOT + slot_count()) {
			cycle_slot(r - ARG_SLOT);
		}
	}
	if(input_pressed(IB_BACK, 0))
		requested = ARG_BACK;
}

static void screen_profiles_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(0, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, PR_DESIGN_W, PR_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(0, ptr, px, py);

	const char* title = "Who is playing?";
	gutil_text_fit(vw / 2, 14, title, 24, vw - 20);
	const char* info = profile_count() > 0
		? "Press a player to change it"
		: "Link an account in Settings to play online";
	gutil_text_fit(vw / 2, 48, info, 14, vw - 20);

	int x0 = (vw - 440) / 2, top = 80, pitch = 50, bh = 40;
	for(int i = 0; i < slot_count(); i++) {
		const char* account = NULL;
		int idx = gstate.settings.profile_id[i][0]
			? profile_index(gstate.settings.profile_id[i])
			: -1;
		const struct lobby_profile* p = idx >= 0 ? profile_at(idx, &account)
												 : NULL;
		/* slot on the left, the picked player on the right; both change it */
		if(p)
			snprintf(labels[i], sizeof(labels[i]), "%s (%s)", p->name, account);
		else
			snprintf(labels[i], sizeof(labels[i]), "Guest (LAN only)");
		snprintf(slot_labels[i], sizeof(slot_labels[i]), "Player %d", i + 1);
		gutil_button(x0, top + i * pitch, 110, bh, slot_labels[i], pr_select,
					 ARG_SLOT + i, 0, i);
		gutil_button(x0 + 116, top + i * pitch, 324, bh, labels[i], pr_select,
					 ARG_SLOT + i, 1, i);
	}

	int by = top + 4 * pitch + 20;
	gutil_button(x0, by, 210, bh, "OK", pr_select, ARG_OK, 0, 4);
	gutil_button(x0 + 230, by, 210, bh, "Back", pr_select, ARG_BACK, 1, 4);

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Change");
	icon_offset += gutil_control_icon(icon_offset, IB_BACK, "Back");

	if(ptr) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_profiles = {
	.reset = screen_profiles_reset,
	.update = screen_profiles_update,
	.render2D = screen_profiles_render2D,
	.render3D = NULL,
	.render_world = false,
};
