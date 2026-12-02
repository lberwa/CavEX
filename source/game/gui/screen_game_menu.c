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

#include "../../graphics/gui_util.h"
#include "../../network/level_archive.h"
#include "../../network/server_interface.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../stack.h"
#include "../../util.h"
#include "../game_state.h"
#include "../../network/net_client.h"
#include "../../network/net_world.h"
#include "../../network/net_host.h"
#include "screen.h"
#include "../../sound/sound.h"

#include <assert.h>
#include <dirent.h>
#include "../../m-lib/m-string.h"
#include <string.h>
#include <time.h>
#include <stdbool.h>

static const char* menu_options[4] = {
    "Start",
    "Settings",
    "Paused",
    "Save & Quit"
};

static size_t gui_selection[4];
static bool server_failed = false;

static void game_menu_select(int option) {
	int player = gstate_active_player();
	sound_play(pcm_click);
	switch(option) {
		case 0: screen_set_player(player, &screen_ingame); break;
		case 1: screen_set_player(player, &screen_game_settings); break;
		case 2:
			gstate.paused = true;
			screen_set(&screen_pause);
			svin_rpc_send(&(struct server_rpc) {.type = SRPC_TOGGLE_PAUSE});
			break;
		case 3:
			gstate.paused = false;
			if(net_client_active()) {
				/* remote world: just leave, the host keeps running it */
				net_world_leave();
				gstate.world_loaded = false;
				screen_set(&screen_network_worlds);
				break;
			}
			net_world_leave(); /* stop hosting before the world goes away */
			screen_set(&screen_select_world);
			svin_rpc_send(&(struct server_rpc) {.type = SRPC_UNLOAD_WORLD});
			break;
	}
}

static void screen_gmenu_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();

	int player = gstate_active_player();
	gstate.game_run = false;
#ifndef SPLITSCREEN
	gstate.num_players = 2;
#endif
	server_failed = false;
	input_pointer_enable(true);

	gstate_set_capture_input_player(player, false);
	gui_selection[player] = 0;
}

static void screen_gmenu_update(struct screen* s, float dt) { 
	int player = gstate_active_player();
	(void)s;
	(void)dt;
	if(input_pressed(IB_BACK, player))
		screen_set_player(player, &screen_ingame);
}


/* multiplayer: who is in this world (own split-screen players + the other
 * players this client knows) */
static void render_player_list(int width) {
	int size = 16;
	int y = 8;
	char line[40];
	int count = 0;

	const char* base = gstate.settings.player_name[0]
		? gstate.settings.player_name
		: "Player";
	char names[64][20];
	for(int i = 0; i < splitscreen_player_count() && count < 64; i++) {
		if(i == 0)
			snprintf(names[count++], sizeof(names[0]), "%.16s", base);
		else
			snprintf(names[count++], sizeof(names[0]), "%.14s_%c", base,
					 (char)('1' + i));
	}
	dict_entity_it_t it;
	for(dict_entity_it(it, gstate.entities);
		!dict_entity_end_p(it) && count < 64; dict_entity_next(it)) {
		struct entity* e = dict_entity_ref(it)->value;
		if(e->type == ENTITY_REMOTE_PLAYER)
			snprintf(names[count++], sizeof(names[0]), "%.16s",
					 e->data.remote_player.name);
	}

	snprintf(line, sizeof(line), "Players (%d):", count);
	gutil_text(width - gutil_font_width(line, size) - 8, y, line, size, true);
	for(int i = 0; i < count; i++) {
		y += size + 2;
		gutil_text(width - gutil_font_width(names[i], size) - 8, y, names[i],
				   size, true);
	}
}

static void screen_gmenu_render2D(struct screen* s, int width, int height) { 


	/* shrink the layout if the viewport (split-screen) is too small */
	int vw, vh;
	gutil_fit_begin(width, height, 320, (gstate.num_players < 2) ? 340 : 240,
					&vw, &vh);

	int start_y = (gstate.num_players < 2) ? (vh / 3) : 7;
	int button_height = 40;
	int button_width  = 300;
	int button_spacing = 20;



	int player = gstate_active_player();
	float pointer_x, pointer_y, pointer_angle;
	bool pointer_available = screen_pointer_local(player, width, height,
										 &pointer_x, &pointer_y, &pointer_angle);
	float bx = pointer_x, by = pointer_y;
	gutil_fit_pointer(&bx, &by);
	gutil_button_reset(player, pointer_available, bx, by);
	for(int i = 0; i < 4; i++) {
	    int y = start_y + i * (button_height + button_spacing);
		gutil_button((vw - button_width) / 2, y, button_width, button_height,
					 menu_options[i], game_menu_select, i, 0, i);

	}
	gutil_button_update();
	gutil_button_render();
	
	if (server_failed) {
		int window_width = 220;
		int wx = vw / 2 - window_width / 2;
		int wy = vh / 2 - 60;

		gutil_window(wx, wy, window_width, 100, "Connection Error");

		gutil_text(wx + 20, wy + 40, "Please try again", 16, false);
		gutil_text(wx + 20, wy + 60, "later.", 16, false);
	}

	gutil_fit_end(width, height);

	/* only where it does not cover the buttons (not in a narrow quadrant) */
	if((net_client_active() || net_host_running()) && width >= 560)
		render_player_list(width);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Select option");

	if(pointer_available) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(pointer_x, pointer_y, glm_rad(pointer_angle),
		                     0, 0, 256, 256,
		                     48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_game_menu = {
	.reset = screen_gmenu_reset,
	.update = screen_gmenu_update,
	.render2D = screen_gmenu_render2D,
	.render3D = NULL,
	.render_world = true,
};
