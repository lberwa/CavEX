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
#include "../../network/server_interface.h"
#include "../../network/net_client.h"
#include "../../network/net_host.h"
#include "../../network/net_world.h"
#include "../../sound/sound.h"

enum { // Menus
    MAIN,
    GRAPHICS,
    SOUND,
    GAMEMODE,
};

enum { // Buttons
    QUIT,
    OPEN_GRAPHICS,
    OPEN_SOUND,
    OPEN_GAMEMODE,
    // graphics
    VIEW_DISTANCE_DEC,
    VIEW_DISTANCE_INC,
    RENDER_SCALE_DEC,
    RENDER_SCALE_INC,
    VIEW_BOB_TOGGLE,
    CAPTURE_PANORAMA,
    // sound
    MASTER_VOL_DEC,
    MASTER_VOL_INC,
    STEP_VOL_DEC,
    STEP_VOL_INC,
    DIG_VOL_DEC,
    DIG_VOL_INC,
    BG_MUSIC_TOGGLE,
    // gamemode
    SET_GAMEMODE_PLAYER_ONE,
    SET_GAMEMODE_PLAYER_TWO,
    CREATIVE_ALL_ITEMS_TOGGLE,
    LAN_TOGGLE,
};

static int8_t menu[4];

static void screen_gsettings_reset(struct screen* s, int width, int height) {
	input_pointer_enable(true);
	gutil_button_new_menu();
	int player = gstate_active_player();
	gstate_set_capture_input_player(player, false);
	menu[player] = MAIN;
}

static void choose(int m) {
	gutil_button_new_menu();
	menu[gstate_active_player()] = m;
}

static void vol_clamp(float *v) {
	if(*v < 0.0f) *v = 0.0f;
	if(*v > 1.0f) *v = 1.0f;
}

static void set(int s) {
	switch(s) {
		case QUIT:
			screen_set_player(gstate_active_player(), &screen_game_menu);
			break;

		/* graphics */
		case VIEW_DISTANCE_DEC:
			if(gstate.settings.view_distance > MIN_VIEW_DISTANCE)
				gstate.settings.view_distance--;
			break;
		case VIEW_DISTANCE_INC:
			if(gstate.settings.view_distance < MAX_VIEW_DISTANCE)
				gstate.settings.view_distance++;
			break;
		case RENDER_SCALE_DEC:
			gstate.settings.render_scale_pct -= 10;
			if(gstate.settings.render_scale_pct < 0)
				gstate.settings.render_scale_pct = 0;
			gfx_apply_render_scale(gstate.settings.render_scale_pct);
			break;
		case RENDER_SCALE_INC:
			gstate.settings.render_scale_pct += 10;
			if(gstate.settings.render_scale_pct > 100)
				gstate.settings.render_scale_pct = 100;
			gfx_apply_render_scale(gstate.settings.render_scale_pct);
			break;
		case VIEW_BOB_TOGGLE:
			gstate.settings.view_bob = !gstate.settings.view_bob;
			break;
		case CAPTURE_PANORAMA:
			gstate.panorama_capture.active = true;
			gstate.panorama_capture.face = 0;
			break;

		/* sound */
		case MASTER_VOL_DEC:
			gstate.settings.max_volume -= 0.2f;
			if(gstate.settings.max_volume < 0.0f) gstate.settings.max_volume = 0.0f;
			break;
		case MASTER_VOL_INC:
			gstate.settings.max_volume += 0.2f;
			if(gstate.settings.max_volume > 2.0f) gstate.settings.max_volume = 2.0f;
			break;
		case STEP_VOL_DEC:
			gstate.settings.step_volume -= 0.1f;
			vol_clamp(&gstate.settings.step_volume);
			break;
		case STEP_VOL_INC:
			gstate.settings.step_volume += 0.1f;
			vol_clamp(&gstate.settings.step_volume);
			break;
		case DIG_VOL_DEC:
			gstate.settings.dig_volume -= 0.1f;
			vol_clamp(&gstate.settings.dig_volume);
			break;
		case DIG_VOL_INC:
			gstate.settings.dig_volume += 0.1f;
			vol_clamp(&gstate.settings.dig_volume);
			break;
		case BG_MUSIC_TOGGLE:
			gstate.settings.bg_music_enabled = !gstate.settings.bg_music_enabled;
			if(gstate.settings.bg_music_enabled)
				sound_resume_bg();
			else
				sound_stop_bg();
			break;

		/* gamemode */
		case SET_GAMEMODE_PLAYER_ONE:
			svin_rpc_try_send(&(struct server_rpc) {
				RPC_PLAYER_ID(0)
				.type = SRPC_SET_GAMEMODE,
				.payload.set_gamemode.toggle = true,
			});
			break;
		case SET_GAMEMODE_PLAYER_TWO:
			if(gstate.num_players > 1) {
				svin_rpc_try_send(&(struct server_rpc) {
					RPC_PLAYER_ID(1)
					.type = SRPC_SET_GAMEMODE,
					.payload.set_gamemode.toggle = true,
				});
			}
			break;
		case CREATIVE_ALL_ITEMS_TOGGLE:
			gstate.settings.creative_all_items = !gstate.settings.creative_all_items;
			break;

		/* multiplayer: host this world on the LAN (stored per world) */
		case LAN_TOGGLE: {
			/* off -> LAN -> LAN + friends -> off */
			enum net_visibility v = net_world_visibility();
			net_world_set_visibility(v == NET_VIS_OFF   ? NET_VIS_LAN
									 : v == NET_VIS_LAN ? NET_VIS_FRIENDS
														: NET_VIS_OFF);
		} break;
	}
}

static void screen_gsettings_update(struct screen* s, float dt) { }

static void screen_gsettings_render2D(struct screen* s, int width, int height) {
	int player = gstate_active_player();
	float x, y, a;
	bool avaiable = screen_pointer_local(player, width, height, &x, &y, &a);
	float ptr_x = x, ptr_y = y; /* unscaled, for drawing the cursor */

	/* safety net: only scales if the viewport is extremely small */
	int vw, vh;
	gutil_fit_begin(width, height, 320, 170, &vw, &vh);
	gutil_fit_pointer(&x, &y);
	gutil_button_reset(player, avaiable, x, y);

	int cx = vw / 2;

	/* Compact row layout: label on the left, controls on the right. The row
	 * pitch adapts to the available height so everything fits even in a
	 * split-screen quadrant. */
	/* a remote client cannot host the world it is visiting */
	bool can_host = !net_client_active();
	int rows = (menu[player] == MAIN) ? (can_host ? 5 : 4) : 5;
	int pitch = (vh - 8) / rows;
	if(pitch > 56) pitch = 56;
	if(pitch < 32) pitch = 32;
	int bh = pitch - 8;
	int top = (vh - rows * pitch) / 2;
	if(top < 0) top = 0;
#define ROW_Y(i) (top + (i) * pitch)
#define ROW_LABEL(i, str) \
	gutil_text(cx - 150, ROW_Y(i) + (bh - 16) / 2, (str), 16, true)
#define ROW_STEPPER(i, dec, inc) do { \
	gutil_button(cx + 40, ROW_Y(i), 50, bh, "-", &set, (dec), 0, (i)); \
	gutil_button(cx + 100, ROW_Y(i), 50, bh, "+", &set, (inc), 1, (i)); \
} while(0)
#define ROW_TOGGLE(i, state, id) \
	gutil_button_toggle(cx + 60, ROW_Y(i) + (bh - 40) / 2, (state), &set, \
						(id), 0, (i))

	switch(menu[player]) {
		/* ---- GRAPHICS ---- */
		case GRAPHICS:
		{
			char vd[48], rs_str[48];
			snprintf(vd, sizeof(vd), "View distance: %d",
					 gstate.settings.view_distance);
			snprintf(rs_str, sizeof(rs_str), "Render: %d%%",
					 gstate.settings.render_scale_pct);

			ROW_LABEL(0, vd);
			ROW_STEPPER(0, VIEW_DISTANCE_DEC, VIEW_DISTANCE_INC);
			ROW_LABEL(1, rs_str);
			ROW_STEPPER(1, RENDER_SCALE_DEC, RENDER_SCALE_INC);
			ROW_LABEL(2, "Camera Bob:");
			ROW_TOGGLE(2, gstate.settings.view_bob, VIEW_BOB_TOGGLE);
			gutil_button(cx - 150, ROW_Y(3), 300, bh,
						 gstate.panorama_capture.active ? "Capturing ..."
														: "Capture panorama",
						 &set, CAPTURE_PANORAMA, 0, 3);
			gutil_button(cx - 75, ROW_Y(4), 150, bh, "Back", &choose, MAIN, 0, 4);
		}
		break;

		/* ---- SOUND ---- */
		case SOUND:
		{
			int master_pct = (int)(gstate.settings.max_volume / 2.0f * 100.0f + 0.5f);
			int step_pct   = (int)(gstate.settings.step_volume * 100.0f + 0.5f);
			int dig_pct    = (int)(gstate.settings.dig_volume  * 100.0f + 0.5f);

			char ms[32], ss[32], ds[32];
			snprintf(ms, sizeof(ms), "Master: %d%%",   master_pct);
			snprintf(ss, sizeof(ss), "Footstep: %d%%", step_pct);
			snprintf(ds, sizeof(ds), "Dig/Build: %d%%", dig_pct);

			ROW_LABEL(0, ms);
			ROW_STEPPER(0, MASTER_VOL_DEC, MASTER_VOL_INC);
			ROW_LABEL(1, ss);
			ROW_STEPPER(1, STEP_VOL_DEC, STEP_VOL_INC);
			ROW_LABEL(2, ds);
			ROW_STEPPER(2, DIG_VOL_DEC, DIG_VOL_INC);
			ROW_LABEL(3, "BG Music:");
			ROW_TOGGLE(3, gstate.settings.bg_music_enabled, BG_MUSIC_TOGGLE);
			gutil_button(cx - 75, ROW_Y(4), 150, bh, "Back", &choose, MAIN, 0, 4);
		}
		break;

		/* ---- GAMEMODE ---- */
		case GAMEMODE:
		{
			bool creative_mode[] = {
				gstate.local_players[0]
				&& gstate.local_players[0]->data.local_player.creative,
				gstate.local_players[1]
				&& gstate.local_players[1]->data.local_player.creative,
			};

			ROW_LABEL(0, "Creative mode");
			ROW_LABEL(1, "Player 1:");
			ROW_TOGGLE(1, creative_mode[0], SET_GAMEMODE_PLAYER_ONE);
			ROW_LABEL(2, "Player 2:");
			ROW_TOGGLE(2, creative_mode[1], SET_GAMEMODE_PLAYER_TWO);
			ROW_LABEL(3, "All items:");
			ROW_TOGGLE(3, gstate.settings.creative_all_items,
					   CREATIVE_ALL_ITEMS_TOGGLE);
			gutil_button(cx - 75, ROW_Y(4), 150, bh, "Back", &choose, MAIN, 0, 4);
		}
		break;

		/* ---- MAIN ---- */
		default:
		{
			gutil_button(cx - 100, ROW_Y(0), 200, bh, "Graphics",  &choose, GRAPHICS, 0, 0);
			gutil_button(cx - 100, ROW_Y(1), 200, bh, "Sound",     &choose, SOUND,    0, 1);
			gutil_button(cx - 100, ROW_Y(2), 200, bh, "Game mode", &choose, GAMEMODE, 0, 2);
			int back_row = 3;
			if(can_host) {
				static char lan_label[32];
				enum net_visibility vis = net_world_visibility();
				if(vis == NET_VIS_FRIENDS)
					snprintf(lan_label, sizeof(lan_label), "LAN+Friends (%d)",
							 net_host_remote_players());
				else if(vis == NET_VIS_LAN)
					snprintf(lan_label, sizeof(lan_label), "LAN: open (%d)",
							 net_host_remote_players());
				else if(net_world_lan_error())
					snprintf(lan_label, sizeof(lan_label), "LAN failed, retry");
				else
					snprintf(lan_label, sizeof(lan_label), "Open to LAN");
				if(net_world_lan_error() && !net_world_lan_open())
					gutil_text(cx - 150, ROW_Y(rows - 1) + bh + 6,
							   net_world_lan_error(), 12, true);
				gutil_button(cx - 100, ROW_Y(3), 200, bh, lan_label, &set,
							 LAN_TOGGLE, 0, 3);
				back_row = 4;
			}
			gutil_button(cx - 100, ROW_Y(back_row), 200, bh, "Back", &set,
						 QUIT, 0, back_row);
		}
		break;
	}
#undef ROW_Y
#undef ROW_LABEL
#undef ROW_STEPPER
#undef ROW_TOGGLE

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	if(avaiable) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(a), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_game_settings = {
	.reset = screen_gsettings_reset,
	.update = screen_gsettings_update,
	.render2D = screen_gsettings_render2D,
	.render3D = NULL,
	.render_world = true,
};
