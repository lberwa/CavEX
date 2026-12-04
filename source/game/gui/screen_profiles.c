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

/* "Who is playing?": after the controller screen the local players say one
 * after the other who they are - player 1 picks, then player 2 ... A new
 * player can be made on the spot. */

#include <stdio.h>
#include <string.h>

#include "../../config.h"
#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/lobby_client.h"
#include "../../network/players.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define PR_DESIGN_W 460
#define PR_DESIGN_H 420
#define PR_COLS 3
#define PR_ROWS 4
#define PR_PER_PAGE (PR_COLS * PR_ROWS)

#define ARG_NONE (-100)
#define ARG_BACK (-1)
#define ARG_NEW (-2)
#define ARG_PREV (-3)
#define ARG_NEXT (-4)
#define ARG_MANAGE (-5)
#define ARG_PICK 0 /* + index into the shown players */

static int slot;        /* the slot that picks now */
static int page;
static bool returning;  /* back from the new player screen: keep the slot */
static bool picks_changed; /* a slot got another player: save the settings */
static int requested = ARG_NONE;

/* players offered to the current slot (the earlier slots' picks are out) */
static const struct player_entry* shown[PLAYERS_MAX];
static int shown_count;
static char tags[PR_PER_PAGE][LOBBY_ACCOUNT_NAME_LEN + 8];
static char title[48];
static char page_label[16];

static void pr_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

static int slot_count(void) {
	int n = splitscreen_player_count();
	return n < 1 ? 1 : n > 4 ? 4 : n;
}

static bool picked_before(const char* id) {
	for(int s = 0; s < slot; s++)
		if(!strcmp(gstate.settings.profile_id[s], id))
			return true;
	return false;
}

static void collect(void) {
	shown_count = 0;
	for(int i = 0; i < players_count(); i++) {
		const struct player_entry* p = players_get(i);
		if(!picked_before(p->id))
			shown[shown_count++] = p;
	}
	int pages = (shown_count + PR_PER_PAGE - 1) / PR_PER_PAGE;
	if(page >= pages)
		page = pages > 0 ? pages - 1 : 0;
}

static void pick(const struct player_entry* p) {
	if(strcmp(gstate.settings.profile_id[slot], p->id)
	   || strcmp(gstate.settings.profile_name[slot], p->name))
		picks_changed = true;
	snprintf(gstate.settings.profile_id[slot],
			 sizeof(gstate.settings.profile_id[slot]), "%s", p->id);
	snprintf(gstate.settings.profile_name[slot],
			 sizeof(gstate.settings.profile_name[slot]), "%s", p->name);
	slot++;
	page = 0;
	if(slot < slot_count())
		return;
	/* everybody knows who they are: on to the worlds (the settings are
	 * written only when a pick changed - the SD card is slow) */
	if(picks_changed)
		config_save_settings(&gstate.config_user);
	picks_changed = false;
	slot = 0;
	menu_screen_set(gstate.multiplayer_join ? &screen_network_worlds
											: &screen_select_world);
}

static void new_player_done(const char* id) {
	const struct player_entry* p = players_find(id);
	if(p)
		pick(p);
}

static void screen_profiles_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;
	if(!returning) {
		slot = 0;
		page = 0;
	}
	returning = false;
}

static void screen_profiles_update(struct screen* s, float dt) {
	/* every slot picks with its own controller */
	if(requested == ARG_NONE && input_pressed(IB_BACK, slot))
		requested = ARG_BACK;
	if(requested == ARG_NONE)
		return;
	int r = requested;
	requested = ARG_NONE;
	collect();
	int pages = (shown_count + PR_PER_PAGE - 1) / PR_PER_PAGE;

	if(r == ARG_BACK) {
		if(slot > 0) {
			slot--; /* the previous player picks again */
			page = 0;
			gutil_button_new_menu();
		} else {
			screen_back();
		}
	} else if(r == ARG_NEW) {
		returning = true;
		screen_new_player_open(slot, &screen_profiles, new_player_done);
	} else if(r == ARG_MANAGE) {
		returning = true;
		screen_manage_players_open(&screen_profiles);
	} else if(r == ARG_PREV && page > 0) {
		page--;
	} else if(r == ARG_NEXT && page + 1 < pages) {
		page++;
	} else if(r >= ARG_PICK && r < shown_count) {
		pick(shown[r]);
		gutil_button_new_menu();
	}
}

static void screen_profiles_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(slot, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, PR_DESIGN_W, PR_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(slot, ptr, px, py);

	collect();
	snprintf(title, sizeof(title), "Player %d - who are you?", slot + 1);
	gutil_text_fit(vw / 2, 12, title, 22, vw - 20);
	gutil_text_fit(vw / 2, 42, lobby_client_status(), 12, vw - 20);

	/* tiles: the name on the button, underneath the account or "local" */
	int x0 = (vw - 440) / 2, top = 64, tile_w = 140, tile_h = 40, gap = 10;
	int pitch = tile_h + 22;
	int first = page * PR_PER_PAGE;
	for(int i = 0; i < PR_PER_PAGE && first + i < shown_count; i++) {
		const struct player_entry* p = shown[first + i];
		int col = i % PR_COLS, row = i / PR_COLS;
		int x = x0 + col * (tile_w + gap), y = top + row * pitch;
		gutil_button(x, y, tile_w, tile_h, p->name, pr_select,
					 ARG_PICK + first + i, col, row);
		if(p->kind == PLAYER_ACCOUNT)
			snprintf(tags[i], sizeof(tags[i]), "%s", p->account_name);
		else
			snprintf(tags[i], sizeof(tags[i]), "local");
		gutil_text_fit(x + tile_w / 2, y + tile_h + 3, tags[i], 13, tile_w);
	}

	int by = top + PR_ROWS * pitch + 6;
	int pages = (shown_count + PR_PER_PAGE - 1) / PR_PER_PAGE;
	gutil_button(x0, by, 140, tile_h, "+ New player", pr_select, ARG_NEW, 0,
				 PR_ROWS);
	gutil_button(x0 + 150, by, 140, tile_h, "Manage players", pr_select,
				 ARG_MANAGE, 1, PR_ROWS);
	gutil_button(x0 + 300, by, 140, tile_h, "Back", pr_select, ARG_BACK, 2,
				 PR_ROWS);
	if(pages > 1) {
		snprintf(page_label, sizeof(page_label), "%d/%d", page + 1, pages);
		gutil_button(x0, by + tile_h + 8, 60, tile_h, "<", pr_select, ARG_PREV,
					 0, PR_ROWS + 1);
		gutil_text(x0 + 70, by + tile_h + 18, page_label, 14, true);
		gutil_button(x0 + 130, by + tile_h + 8, 60, tile_h, ">", pr_select,
					 ARG_NEXT, 1, PR_ROWS + 1);
	}

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "That's me");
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
