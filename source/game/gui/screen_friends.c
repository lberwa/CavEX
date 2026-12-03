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

/* Online friends of the local account players: who is online and which
 * world they host. Friendships are made on the web site; hosted worlds
 * show up in the network world list. */

#include <stdio.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/identity.h"
#include "../../network/lobby_client.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define FR_ROWS 6
#define FR_DESIGN_W 460
#define FR_DESIGN_H 430

#define ARG_NONE (-100)
#define ARG_BACK (-1)
#define ARG_PREV (-10)
#define ARG_NEXT (-11)
#define ARG_FOR (-12)

static int requested = ARG_NONE;
static int page = 0;
static int for_slot = 0; /* local slot whose friends are shown */
static char line[96];
static ptime_t line_time;
static bool line_set = false;
static char row_labels[FR_ROWS][96];
static char status_labels[FR_ROWS][48];
static char for_label[48];

static void fr_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

/* next local slot that plays as an account player (or stay) */
static void next_slot(void) {
	int n = splitscreen_player_count();
	for(int k = 1; k <= n; k++) {
		int s = (for_slot + k) % n;
		if(identity_local_is_account(s)) {
			for_slot = s;
			return;
		}
	}
}

static int fr_pages(void) {
	int n = lobby_client_friends_of(for_slot)->count;
	return n == 0 ? 1 : (n + FR_ROWS - 1) / FR_ROWS;
}

static void screen_friends_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;
	page = 0;
	if(!identity_local_is_account(for_slot)
	   || for_slot >= splitscreen_player_count()) {
		for_slot = 0;
		if(!identity_local_is_account(0))
			next_slot();
	}
}

static void screen_friends_update(struct screen* s, float dt) {
	char notice[96];
	if(lobby_client_take_notice(notice, sizeof(notice))) {
		snprintf(line, sizeof(line), "%s", notice);
		line_time = time_get();
		line_set = true;
	}
	if(line_set && time_diff_ms(line_time, time_get()) > 5000)
		line_set = false;

	int pages = fr_pages();
	if(page >= pages)
		page = pages - 1;

	if(requested != ARG_NONE) {
		int r = requested;
		requested = ARG_NONE;
		if(r == ARG_BACK) {
			screen_set(&screen_network_worlds);
			return;
		} else if(r == ARG_PREV && page > 0) {
			page--;
		} else if(r == ARG_NEXT && page + 1 < pages) {
			page++;
		} else if(r == ARG_FOR) {
			next_slot();
			page = 0;
		}
	}
	if(input_pressed(IB_BACK, 0))
		requested = ARG_BACK;
}

static void screen_friends_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(0, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, FR_DESIGN_W, FR_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(0, ptr, px, py);

	const char* title = "Friends";
	gutil_text_fit(vw / 2, 14, title, 24, vw - 20);
	const char* info = line_set ? line : lobby_client_status();
	gutil_text_fit(vw / 2, 46, info, 14, vw - 20);

	int x0 = (vw - 440) / 2, bh = 34, pitch = 40;
	bool has_player = identity_local_is_account(for_slot);

	if(has_player) {
		char name[17];
		identity_local_name(for_slot, name, sizeof(name));
		snprintf(for_label, sizeof(for_label), "Friends of %s", name);
		gutil_button(x0, 70, 440, bh, for_label, fr_select, ARG_FOR, 0, 0);
	}

	int top = 116;
	const struct lobby_list* l = lobby_client_friends_of(for_slot);
	/* hosting first, then online, then offline */
	static const struct lobby_player* sorted[LOBBY_MAX_LIST];
	int count = 0;
	for(int pass = 0; pass < 3; pass++)
		for(int k = 0; k < l->count; k++) {
			const struct lobby_player* p = &l->entries[k];
			int rank = p->hosting ? 0 : p->online ? 1 : 2;
			if(rank == pass)
				sorted[count++] = p;
		}
	int first = page * FR_ROWS;
	int shown = 0;
	for(int i = 0; i < FR_ROWS && first + i < count; i++, shown++) {
		const struct lobby_player* p = sorted[first + i];
		/* two columns: who (left), what they are doing (right) */
		snprintf(row_labels[i], sizeof(row_labels[i]), "%s (%s)", p->name,
				 p->account);
		snprintf(status_labels[i], sizeof(status_labels[i]), "%s",
				 p->hosting ? p->world : p->online ? "online" : "offline");
		gutil_button(x0, top + i * pitch, 270, bh, row_labels[i], fr_select,
					 ARG_NONE, 0, i + 1);
		gutil_button(x0 + 276, top + i * pitch, 164, bh, status_labels[i],
					 fr_select, ARG_NONE, 1, i + 1);
	}

	const char* hint = NULL;
	if(!has_player)
		hint = "Local players play in LAN only - sync them to an account";
	else if(shown == 0 && lobby_client_state() == LOBBYC_ONLINE)
		hint = "No friends yet - add them on the web site";
	if(hint)
		gutil_text_fit(vw / 2, top + 10, hint, 14, vw - 20);

	int by = top + FR_ROWS * pitch + 8;
	int pages = fr_pages();
	if(pages > 1) {
		static char page_label[16];
		snprintf(page_label, sizeof(page_label), "%d/%d", page + 1, pages);
		gutil_button(x0, by, 60, bh, "<", fr_select, ARG_PREV, 0, FR_ROWS + 1);
		gutil_text(x0 + 70, by + 10, page_label, 14, true);
		gutil_button(x0 + 120, by, 60, bh, ">", fr_select, ARG_NEXT, 1,
					 FR_ROWS + 1);
	}
	gutil_button(x0 + 440 - 200, by, 200, bh, "Back", fr_select, ARG_BACK, 2,
				 FR_ROWS + 1);

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_BACK, "Back");

	if(ptr) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_friends = {
	.reset = screen_friends_reset,
	.update = screen_friends_update,
	.render2D = screen_friends_render2D,
	.render3D = NULL,
	.render_world = false,
};
