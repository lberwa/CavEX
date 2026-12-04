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

/* Making a new player on the console: the name comes from the keyboard;
 * with a connection and a linked account the player goes straight into the
 * account (recommended), otherwise (or on request) it is a local player. */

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

#define NP_DESIGN_W 460
#define NP_DESIGN_H 360
#define NP_WAIT_MS 5000

enum np_state {
	NP_TYPING,  /* the keyboard is open */
	NP_CHOOSE,  /* account or local? */
	NP_WAITING, /* the lobby is making the account player */
	NP_MESSAGE, /* something went wrong: try again or cancel */
};

#define ARG_NONE (-100)
#define ARG_LOCAL (-1)
#define ARG_CANCEL (-2)
#define ARG_RETRY (-3)
#define ARG_ACCOUNT 100 /* + account index */

static enum np_state state;
static int np_player; /* whose controller makes the player */
static struct screen* back_screen;
static void (*done_cb)(const char* id);
static char name[LOBBY_NAME_LEN + 1];
static char new_id[LOBBY_ID_LEN + 1];
static ptime_t wait_start;
static char message[96];
static int requested = ARG_NONE;
static char account_labels[LOBBY_MAX_ACCOUNTS][64];

static void np_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

static void finish(const char* id) {
	void (*cb)(const char*) = done_cb;
	done_cb = NULL;
	screen_set(back_screen);
	if(cb)
		cb(id);
}

static void open_keyboard(void) {
	state = NP_TYPING;
	screen_keyboard_open_menu_for(np_player, name, sizeof(name), "New player",
								  &screen_new_player);
}

void screen_new_player_open(int player, struct screen* back,
							void (*done)(const char* id)) {
	np_player = player;
	back_screen = back;
	done_cb = done;
	name[0] = 0;
	message[0] = 0;
	open_keyboard();
}

static void show_message(const char* text) {
	snprintf(message, sizeof(message), "%s", text);
	state = NP_MESSAGE;
}

static void make_local(void) {
	char id[LOBBY_ID_LEN + 1];
	if(players_create_local(name, id)) {
		finish(id);
		return;
	}
	char text[96];
	if(players_local_count() >= PLAYERS_MAX_LOCAL)
		snprintf(text, sizeof(text), "This console has %d local players already",
				 PLAYERS_MAX_LOCAL);
	else
		snprintf(text, sizeof(text), "There is a local player called %s already",
				 name);
	show_message(text);
}

static void make_in_account(int account) {
	const struct lobby_accounts* acc = lobby_client_accounts();
	if(account < 0 || account >= acc->count)
		return;
	players_new_id(new_id);
	if(!lobby_client_player_create(acc->entries[account].id, new_id, name)) {
		show_message("No connection to the lobby");
		return;
	}
	state = NP_WAITING;
	wait_start = time_get();
}

/* back from the keyboard: check the name, then account or local */
static void name_entered(void) {
	if(!name[0]) {
		finish(NULL); /* the keyboard was cancelled */
		return;
	}
	if(!players_name_valid(name)) {
		show_message("A name has 1 to 16 letters, digits or symbols");
		return;
	}
	bool online = lobby_client_state() == LOBBYC_ONLINE;
	if(online && lobby_client_accounts()->count > 0)
		state = NP_CHOOSE;
	else
		make_local();
}

static void poll_lobby(void) {
	uint8_t request, result;
	char id[LOBBY_ID_LEN + 1];
	while(lobby_client_player_poll(&request, id, &result)) {
		if(request != LMSG_PLAYER_CREATE || strcmp(id, new_id))
			continue;
		char text[96];
		switch(result) {
			case LPR_OK:
				if(players_find(new_id)) {
					finish(new_id);
					return;
				}
				break; /* the account list is on its way */
			case LPR_NAME_TAKEN:
				snprintf(text, sizeof(text),
						 "You already have a player called %s", name);
				show_message(text);
				return;
			case LPR_FULL:
				show_message("The account is full (64 players)");
				return;
			case LPR_BAD_NAME:
				show_message("A name has 1 to 16 letters, digits or symbols");
				return;
			default:
				show_message("The lobby did not take the player");
				return;
		}
	}
	if(players_find(new_id)) {
		finish(new_id);
	} else if(lobby_client_state() != LOBBYC_ONLINE) {
		show_message("Lost the connection to the lobby");
	} else if(time_diff_ms(wait_start, time_get()) > NP_WAIT_MS) {
		show_message("The lobby does not answer");
	}
}

static void screen_new_player_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;
	if(state == NP_TYPING)
		name_entered();
}

static void screen_new_player_update(struct screen* s, float dt) {
	if(state == NP_WAITING) {
		poll_lobby();
		return;
	}
	if(requested == ARG_NONE && input_pressed(IB_BACK, np_player))
		requested = ARG_CANCEL;
	if(requested == ARG_NONE)
		return;
	int r = requested;
	requested = ARG_NONE;
	if(r == ARG_CANCEL)
		finish(NULL);
	else if(r == ARG_RETRY)
		open_keyboard();
	else if(r == ARG_LOCAL)
		make_local();
	else if(r >= ARG_ACCOUNT)
		make_in_account(r - ARG_ACCOUNT);
}

static void screen_new_player_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(np_player, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, NP_DESIGN_W, NP_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(np_player, ptr, px, py);

	char title[64];
	snprintf(title, sizeof(title), "New player: %s", name);
	gutil_text_fit(vw / 2, 14, title, 22, vw - 20);

	int x0 = (vw - 440) / 2, bh = 40, pitch = 48, top = 84;
	if(state == NP_CHOOSE) {
		gutil_text_fit(vw / 2, 48, "Where should the player live?", 14, vw - 20);
		const struct lobby_accounts* acc = lobby_client_accounts();
		int row = 0;
		for(int a = 0; a < acc->count && row < 4; a++, row++) {
			snprintf(account_labels[a], sizeof(account_labels[a]),
					 "In account %s (recommended)", acc->entries[a].name);
			gutil_button(x0, top + row * pitch, 440, bh, account_labels[a],
						 np_select, ARG_ACCOUNT + a, 0, row);
		}
		gutil_button(x0, top + row * pitch, 440, bh,
					 "Local only (this console, LAN)", np_select, ARG_LOCAL, 0,
					 row);
		row++;
		gutil_button(x0, top + row * pitch + 12, 440, bh, "Cancel", np_select,
					 ARG_CANCEL, 0, row);
	} else if(state == NP_WAITING) {
		gutil_text_fit(vw / 2, 120, "Creating the player ...", 16, vw - 20);
	} else if(state == NP_MESSAGE) {
		gutil_text_fit(vw / 2, 60, message, 14, vw - 20);
		gutil_button(x0, top, 210, bh, "Try again", np_select, ARG_RETRY, 0, 0);
		gutil_button(x0 + 230, top, 210, bh, "Cancel", np_select, ARG_CANCEL, 1,
					 0);
	}

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Select");
	icon_offset += gutil_control_icon(icon_offset, IB_BACK, "Cancel");

	if(ptr) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_new_player = {
	.reset = screen_new_player_reset,
	.update = screen_new_player_update,
	.render2D = screen_new_player_render2D,
	.render3D = NULL,
	.render_world = false,
};
