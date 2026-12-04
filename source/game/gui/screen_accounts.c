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

/* Online accounts of this console: link one with a code that is entered on
 * the web site, unlink. Accounts, their players and friendships are made on
 * the site. */

#include <stdio.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/lobby_client.h"
#include "../../network/players.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define AC_ROWS 5
#define AC_DESIGN_W 460
#define AC_DESIGN_H 430

#define ARG_NONE (-100)
#define ARG_BACK (-1)
#define ARG_LINK (-2)
#define ARG_UNLINK 100
#define ARG_MOVE_ALL (-3)
#define ARG_CHOOSE (-4)
#define ARG_NOT_NOW (-5)

static int requested = ARG_NONE;
static char confirm_unlink[LOBBY_ID_LEN + 1];
static char line[96];
static ptime_t line_time;
static bool line_set = false;
static char row_labels[AC_ROWS][64];
/* accounts already seen here: a new one means a link just happened */
static char known_ids[LOBBY_MAX_ACCOUNTS][LOBBY_ID_LEN + 1];
static int known_count;
/* a new account while local players exist: offer to move them */
static char offer_id[LOBBY_ID_LEN + 1];
static char offer_title[96];

static void ac_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

static void ac_say(const char* text) {
	snprintf(line, sizeof(line), "%s", text);
	line_time = time_get();
	line_set = true;
}

static void remember_accounts(void) {
	const struct lobby_accounts* acc = lobby_client_accounts();
	known_count = acc->count;
	for(int i = 0; i < acc->count; i++)
		snprintf(known_ids[i], LOBBY_ID_LEN + 1, "%s", acc->entries[i].id);
}

/* a just linked account and local players on this console: offer to move
 * them there (normally all players are account players) */
static void check_new_account(void) {
	const struct lobby_accounts* acc = lobby_client_accounts();
	for(int i = 0; i < acc->count && !offer_id[0]; i++) {
		bool known = false;
		for(int k = 0; k < known_count && !known; k++)
			known = !strcmp(known_ids[k], acc->entries[i].id);
		if(!known && players_local_count() > 0) {
			snprintf(offer_id, sizeof(offer_id), "%s", acc->entries[i].id);
			snprintf(offer_title, sizeof(offer_title),
					 "Move your local players to %s?", acc->entries[i].name);
			gutil_button_new_menu();
		}
	}
	remember_accounts();
}

static void screen_accounts_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;
	confirm_unlink[0] = 0;
	offer_id[0] = 0;
	remember_accounts();
	/* opening the screen shows the list; a code from an earlier visit is
	 * not shown again */
	lobby_client_link_cancel();
}

static void screen_accounts_update(struct screen* s, float dt) {
	char notice[96];
	if(lobby_client_take_notice(notice, sizeof(notice)))
		ac_say(notice);
	if(line_set && time_diff_ms(line_time, time_get()) > 6000)
		line_set = false;

	check_new_account();

	if(requested != ARG_NONE) {
		int r = requested;
		requested = ARG_NONE;
		const struct lobby_accounts* acc = lobby_client_accounts();
		if(offer_id[0]) {
			char id[LOBBY_ID_LEN + 1];
			snprintf(id, sizeof(id), "%s", offer_id);
			offer_id[0] = 0;
			gutil_button_new_menu();
			if(r == ARG_MOVE_ALL)
				screen_manage_players_sync_all(&screen_accounts, id);
			else if(r == ARG_CHOOSE)
				screen_manage_players_open(&screen_accounts);
			return;
		}
		if(r == ARG_BACK) {
			/* from the code back to the list, from the list back to the
			 * settings */
			if(lobby_client_link_code(NULL)[0])
				lobby_client_link_cancel();
			else
				screen_set(&screen_msettings);
			return;
		} else if(r == ARG_LINK) {
			if(lobby_client_state() != LOBBYC_ONLINE)
				ac_say("Not connected to the lobby");
			else
				lobby_client_link_start();
		} else if(r >= ARG_UNLINK && r < ARG_UNLINK + AC_ROWS
				  && r - ARG_UNLINK < acc->count) {
			const struct lobby_account* a = &acc->entries[r - ARG_UNLINK];
			if(strcmp(confirm_unlink, a->id)) {
				snprintf(confirm_unlink, sizeof(confirm_unlink), "%s", a->id);
			} else if(lobby_client_state() != LOBBYC_ONLINE) {
				ac_say("Not connected to the lobby");
			} else {
				char msg[96];
				snprintf(msg, sizeof(msg), "Unlinked %s", a->name);
				lobby_client_unlink(a->id);
				confirm_unlink[0] = 0;
				ac_say(msg);
			}
		}
	}

	if(input_pressed(IB_BACK, 0))
		requested = ARG_BACK;
}

static void screen_accounts_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(0, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, AC_DESIGN_W, AC_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(0, ptr, px, py);

	const char* title = "Online accounts";
	gutil_text_fit(vw / 2, 14, title, 24, vw - 20);
	const char* info = line_set ? line : lobby_client_status();
	gutil_text_fit(vw / 2, 46, info, 14, vw - 20);

	int x0 = (vw - 440) / 2;
	int top = 76, pitch = 42, bh = 36;

	int seconds;
	const char* code = lobby_client_link_code(&seconds);
	if(offer_id[0]) {
		gutil_text_fit(vw / 2, top + 10, offer_title, 16, vw - 20);
		gutil_text_fit(vw / 2, top + 36,
					   "Account players play online with your friends", 14,
					   vw - 20);
		gutil_button(x0, top + 70, 440, bh, "Move all (recommended)", ac_select,
					 ARG_MOVE_ALL, 0, 0);
		gutil_button(x0, top + 70 + pitch, 440, bh, "Choose", ac_select,
					 ARG_CHOOSE, 0, 1);
		gutil_button(x0, top + 70 + 2 * pitch, 440, bh, "Not now", ac_select,
					 ARG_NOT_NOW, 0, 2);
		gutil_button_update();
		gutil_button_render();
		gutil_fit_end(width, height);
		if(ptr) {
			gfx_bind_texture_virtual(&texture_pointer);
			gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
								 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
		}
		return;
	}
	if(code[0]) {
		/* the code replaces the list until it is confirmed on the site:
		 * QR code on the left (scan with a phone), the code to type in as a
		 * fallback on the right */
		static char url[96], valid[48];
		snprintf(url, sizeof(url), "%s%s", LOBBY_LINK_URL, code);
		int qr = gutil_qr(x0, top, 4 * pitch + bh, url);
		int tx = x0 + (qr ? qr + 20 : 0);
		gutil_text(tx, top + 6, "Scan with your phone", 14, true);
		gutil_text(tx, top + 26, "or enter the code at", 14, true);
		gutil_text(tx, top + 46, LOBBY_LINK_HINT, 14, true);
		gutil_text(tx, top + 80, code, 32, true);
		snprintf(valid, sizeof(valid), "valid for %d:%02d", seconds / 60,
				 seconds % 60);
		gutil_text(tx, top + 126, valid, 14, true);
	} else {
		const struct lobby_accounts* acc = lobby_client_accounts();
		int shown = acc->count < AC_ROWS ? acc->count : AC_ROWS;
		for(int i = 0; i < shown; i++) {
			const struct lobby_account* a = &acc->entries[i];
			int y = top + i * pitch;
			snprintf(row_labels[i], sizeof(row_labels[i]), "%s  (%u player%s)",
					 a->name, a->player_count, a->player_count == 1 ? "" : "s");
			gutil_button(x0, y, 340, bh, row_labels[i], ac_select, ARG_NONE, 0,
						 i);
			gutil_button(x0 + 346, y, 94, bh,
						 strcmp(confirm_unlink, a->id) ? "Unlink" : "Sure?",
						 ac_select, ARG_UNLINK + i, 1, i);
		}
		if(shown == 0) {
			const char* hint1 = "No account linked to this console yet.";
			const char* hint2 = "Create one at the web site, then press";
			const char* hint3 = "'Link account' and enter the code there.";
			gutil_text_fit(vw / 2, top + 10, hint1, 14, vw - 20);
			gutil_text_fit(vw / 2, top + 30, hint2, 14, vw - 20);
			gutil_text_fit(vw / 2, top + 50, hint3, 14, vw - 20);
		}
	}

	int by = top + AC_ROWS * pitch + 20;
	gutil_button(x0, by, 210, bh, code[0] ? "New code" : "Link account",
				 ac_select, ARG_LINK, 0, AC_ROWS);
	gutil_button(x0 + 230, by, 210, bh, "Back", ac_select, ARG_BACK, 1,
				 AC_ROWS);

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Select");
	icon_offset += gutil_control_icon(icon_offset, IB_BACK, "Back");

	if(ptr) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_accounts = {
	.reset = screen_accounts_reset,
	.update = screen_accounts_update,
	.render2D = screen_accounts_render2D,
	.render3D = NULL,
	.render_world = false,
};
