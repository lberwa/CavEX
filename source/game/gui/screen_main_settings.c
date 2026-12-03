/*
	Copyright (c) 2022-2026 ByteBit/xtreme8000, lberwa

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

#include <stdio.h>

#include "screen.h"
#include "../../graphics/gui_util.h"
#include "../../graphics/gfx_settings.h"
#include "../../network/server_local.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../game_state.h"
#include "../../config.h"

enum {
    MAIN,
#ifdef PLATFORM_PC
    FULLSCREEN,
#endif
    DEBUG,
    CONTROLLERS,
    WORLD_GENERATOR,
};

enum {
	QUIT,
	START_FULLSCREEN,
	VERSION,
	DEBUG_SET,
	EDIT_NAME,
	ACCOUNTS,
};

static int8_t menu;

static void screen_msettings_reset(struct screen* s, int width, int height) {
	input_pointer_enable(true);

	gutil_button_new_menu();

	gstate_set_capture_input_all(false);

    menu = MAIN;
	/* persists the name after returning from the keyboard */
	config_save_settings(&gstate.config_user);
}

/* Buttons are laid out and clicked in render2D (same coordinates as the
 * drawing and the pointer there); the click only records what to do, update
 * does it at the frame boundary. */
static int pending_choose = -1;
static int pending_set = -1;

static void choose(int m) {
	pending_choose = m;
}

static void set(int s) {
	pending_set = s;
}

static void do_choose(int m) {
	gutil_button_new_menu();
    menu = m;
}

static void do_set(int s) {
	switch (s) {
		case QUIT:
		screen_back();
		break;

		case EDIT_NAME:
		screen_keyboard_open(gstate.settings.player_name,
							 sizeof(gstate.settings.player_name),
							 "Multiplayer name", &screen_msettings);
		break;

		case DEBUG_SET:
		gstate.settings.debug = !gstate.settings.debug;
		break;

		case ACCOUNTS:
		screen_set(&screen_accounts);
		break;
	}
}

static void screen_msettings_update(struct screen* s, float dt) {
	if(pending_choose >= 0) {
		int m = pending_choose;
		pending_choose = -1;
		do_choose(m);
	}
	if(pending_set >= 0) {
		int v = pending_set;
		pending_set = -1;
		do_set(v);
	}
}

static void screen_msettings_render2D(struct screen* s, int width, int height) {
	gutil_bg();

	float x, y, a;
	bool avaiable = screen_pointer_local(0, width, height, &x, &y, &a);
	float ptr_x = x, ptr_y = y;

	/* the two button columns need about 720 x 320; smaller views (Wii,
	 * split screen) get the whole layout scaled down */
	int view_w = width, view_h = height;
	gutil_fit_begin(view_w, view_h, 720, 320, &width, &height);
	gutil_fit_pointer(&x, &y);
    gutil_button_reset(0, avaiable, x, y);

	switch (menu) {
        case DEBUG:
		{
			//gutil_button(width/2 - 150, height/2 - 100, 300, 50, gstate.settings.debug ? "ON":"OFF",
			//				&set, DEBUG_SET, 0, 0);
			gutil_text(width/2 - 150, height/2 - 150, "Debug:", 20, true);
			gutil_button_toggle(width/2 - 150, height/2 - 100, 
								gstate.settings.debug, &set, DEBUG_SET, 0, 0);

			gutil_button(width/2 - 150, height/2 + 50, 300, 50, "Back", &choose, MAIN, 0, 1);
		}
		break;

		default: // MAIN
        {
            gutil_button(width/2 - 350, height/2 - 100, 300, 50,"Debug", &choose, DEBUG, 0, 0);
#ifdef PLATFORM_PC
			gutil_button(width/2 + 50, height/2 - 100, 300, 50, "Fullscreen", &choose, FULLSCREEN, 1, 0);	
#endif
			gutil_button(width/2 - 350, height/2 - 25, 300, 50, "World Generator", &choose, WORLD_GENERATOR, 0, 1);
			gutil_button(width/2 + 50, height/2 - 25, 300, 50,
						 "Online accounts", &set, ACCOUNTS, 1, 1);

			static char name_label[40];
			snprintf(name_label, sizeof(name_label), "Guest name: %s",
					 gstate.settings.player_name);
			gutil_button(width/2 - 350, height/2 + 50, 300, 50, name_label,
						 &set, EDIT_NAME, 0, 2);
			/* Back last, bottom right */
			gutil_button(width/2 + 50,  height/2 + 50, 300, 50, "Back", &set, QUIT, 1, 2);
        }
    }
	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(view_w, view_h);

	gutil_license(view_w, view_h);

	if(avaiable) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(a), 0, 0, 256, 256, 
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_msettings = {
	.reset = screen_msettings_reset,
	.update = screen_msettings_update,
	.render2D = screen_msettings_render2D,
	.render3D = NULL,
	.render_world = false,
};
