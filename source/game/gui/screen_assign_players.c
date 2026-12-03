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

/* A world from a release has its player data per slot (level.dat,
 * player2.dat). Before it is opened the first time, the user says which
 * player each of them belongs to; a new player can be made on the spot, or
 * the data left for later. */

#include <stdio.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/legacy_players.h"
#include "../../network/players.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define AS_DESIGN_W 460
#define AS_DESIGN_H 330

/* what a row hands its data to */
#define PICK_NOBODY "" /* leave unassigned */

#define ARG_NONE (-100)
#define ARG_OK (-1)
#define ARG_CANCEL (-2)
#define ARG_PICK 100 /* + row: next player */
#define ARG_NEW 200  /* + row: new player via the keyboard */

static char world_dir[512];
static char world_title[96];
static void (*done_cb)(bool ok);
static bool present[LEGACY_SOURCES];
static char pick[LEGACY_SOURCES][LOBBY_ID_LEN + 1];

static int requested = ARG_NONE;
static char message[96];
/* the keyboard writes the new player's name here for this row */
static char new_name[LOBBY_NAME_LEN + 1];
static int new_for_row = -1;
static char row_labels[LEGACY_SOURCES][48];
static char pick_labels[LEGACY_SOURCES][48];

static void as_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

/* the player already has a save in this world: its data must not be
 * overwritten by the old one */
static bool has_save_here(const char* id) {
	char path[700];
	snprintf(path, sizeof(path), "%s/players/p_%s.dat", world_dir, id);
	FILE* f = fopen(path, "rb");
	if(f)
		fclose(f);
	return f != NULL;
}

static bool picked_by_other(int row, const char* id) {
	for(int r = 0; r < LEGACY_SOURCES; r++)
		if(r != row && present[r] && !strcmp(pick[r], id))
			return true;
	return false;
}

static bool can_pick(int row, const char* id) {
	return id[0] && players_find(id) && !has_save_here(id)
		&& !picked_by_other(row, id);
}

/* next pick of a row: the players in list order, then "leave unassigned" */
static void cycle(int row) {
	int start = -1;
	for(int i = 0; i < players_count(); i++)
		if(!strcmp(players_get(i)->id, pick[row]))
			start = i;
	for(int i = start + 1; i < players_count(); i++) {
		const char* id = players_get(i)->id;
		if(can_pick(row, id)) {
			snprintf(pick[row], sizeof(pick[row]), "%s", id);
			return;
		}
	}
	snprintf(pick[row], sizeof(pick[row]), "%s", PICK_NOBODY);
}

void screen_assign_players_open(const char* dir, const char* title,
								void (*on_done)(bool ok)) {
	snprintf(world_dir, sizeof(world_dir), "%s", dir);
	snprintf(world_title, sizeof(world_title), "%s", title);
	done_cb = on_done;
	legacy_players_pending(world_dir, present);
	message[0] = 0;
	new_for_row = -1;
	/* the players of the slots are the likely owners */
	for(int r = 0; r < LEGACY_SOURCES; r++) {
		pick[r][0] = 0;
		const char* slot_id = gstate.settings.profile_id[r];
		if(present[r] && can_pick(r, slot_id))
			snprintf(pick[r], sizeof(pick[r]), "%s", slot_id);
	}
	screen_set(&screen_assign_players);
}

static void screen_assign_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;

	/* back from the keyboard: make the new player and pick it */
	if(new_for_row >= 0) {
		int row = new_for_row;
		new_for_row = -1;
		char id[LOBBY_ID_LEN + 1];
		if(!new_name[0]) {
			message[0] = 0;
		} else if(players_create_local(new_name, id)) {
			snprintf(pick[row], sizeof(pick[row]), "%s", id);
			message[0] = 0;
		} else {
			snprintf(message, sizeof(message),
					 players_name_valid(new_name)
						 ? "There is a local player called %s already"
						 : "A name has 1 to 16 letters or digits",
					 new_name);
		}
	}
}

static void finish(bool ok) {
	void (*cb)(bool) = done_cb;
	done_cb = NULL;
	if(cb)
		cb(ok);
}

static void screen_assign_update(struct screen* s, float dt) {
	if(requested == ARG_NONE && input_pressed(IB_BACK, 0))
		requested = ARG_CANCEL;
	if(requested == ARG_NONE)
		return;
	int r = requested;
	requested = ARG_NONE;

	if(r == ARG_CANCEL) {
		finish(false);
	} else if(r == ARG_OK) {
		char keys[LEGACY_SOURCES][LOBBY_ID_LEN + 3];
		const char* key_ptrs[LEGACY_SOURCES];
		for(int i = 0; i < LEGACY_SOURCES; i++) {
			snprintf(keys[i], sizeof(keys[i]), "%s%s", pick[i][0] ? "p_" : "",
					 pick[i]);
			key_ptrs[i] = present[i] ? keys[i] : "";
		}
		if(legacy_players_assign(world_dir, key_ptrs))
			finish(true);
		else
			snprintf(message, sizeof(message),
					 "Could not take over the data (disk full?)");
	} else if(r >= ARG_NEW && r < ARG_NEW + LEGACY_SOURCES) {
		new_for_row = r - ARG_NEW;
		new_name[0] = 0;
		screen_keyboard_open(new_name, sizeof(new_name), "New player",
							 &screen_assign_players);
	} else if(r >= ARG_PICK && r < ARG_PICK + LEGACY_SOURCES) {
		cycle(r - ARG_PICK);
	}
}

static void screen_assign_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(0, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, AS_DESIGN_W, AS_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(0, ptr, px, py);

	char title[128];
	snprintf(title, sizeof(title), "Old save data in \"%s\"", world_title);
	gutil_text_fit(vw / 2, 14, title, 20, vw - 20);
	gutil_text_fit(vw / 2, 44,
				   message[0] ? message : "Who played here? Pick a player for each",
				   14, vw - 20);

	int x0 = (vw - 440) / 2, top = 76, pitch = 50, bh = 40;
	int row = 0;
	for(int i = 0; i < LEGACY_SOURCES; i++) {
		if(!present[i])
			continue;
		const struct player_entry* p = players_find(pick[i]);
		snprintf(row_labels[i], sizeof(row_labels[i]), "Player %d data", i + 1);
		if(p && p->kind == PLAYER_ACCOUNT)
			snprintf(pick_labels[i], sizeof(pick_labels[i]), "%s (%s)", p->name,
					 p->account_name);
		else if(p)
			snprintf(pick_labels[i], sizeof(pick_labels[i]), "%s", p->name);
		else
			snprintf(pick_labels[i], sizeof(pick_labels[i]),
					 "Leave unassigned");
		int y = top + row * pitch;
		gutil_text_fit(x0 + 60, y + 13, row_labels[i], 14, 116);
		gutil_button(x0 + 124, y, 196, bh, pick_labels[i], as_select,
					 ARG_PICK + i, 0, row);
		gutil_button(x0 + 326, y, 114, bh, "New player", as_select,
					 ARG_NEW + i, 1, row);
		row++;
	}

	int by = top + LEGACY_SOURCES * pitch + 40;
	gutil_button(x0, by, 210, bh, "OK", as_select, ARG_OK, 0, LEGACY_SOURCES);
	gutil_button(x0 + 230, by, 210, bh, "Cancel", as_select, ARG_CANCEL, 1,
				 LEGACY_SOURCES);

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Change");
	icon_offset += gutil_control_icon(icon_offset, IB_BACK, "Cancel");

	if(ptr) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_assign_players = {
	.reset = screen_assign_reset,
	.update = screen_assign_update,
	.render2D = screen_assign_render2D,
	.render3D = NULL,
	.render_world = false,
};
