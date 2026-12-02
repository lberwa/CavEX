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

/* Multiplayer: lists the worlds announced on the LAN and joins one. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/net_client.h"
#include "../../network/net_lan.h"
#include "../../network/net_socket.h"
#include "../../network/protocol.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define NWORLDS_VISIBLE 5
#define NWORLDS_BACK (-1)
#define NWORLDS_JOIN_IP (-3)

static struct net_lan_world worlds[NET_LAN_MAX_WORLDS];
static size_t world_count = 0;
static char labels[NWORLDS_VISIBLE][96];
static ptime_t t0;
static uint32_t last_browse_try;
static bool browsing = false;
static bool connecting = false;
static char status[96];
/* set by the button callback (runs inside render2D), handled in update */
static int requested = -2;
/* shown once on the next visit (e.g. why the connection was lost) */
static char next_message[96];
/* "Join by IP": address typed on the keyboard, joined when we come back */
static char join_addr[48] = "";
static bool join_pending = false;

/* "host" or "host:port" */
static void nworlds_join_address(const char* addr) {
	char host[48];
	snprintf(host, sizeof(host), "%s", addr);
	uint16_t port = PROTO_DEFAULT_PORT;
	char* colon = strrchr(host, ':');
	if(colon) {
		*colon = 0;
		int p = atoi(colon + 1);
		if(p > 0 && p < 65536)
			port = (uint16_t)p;
	}
	if(!host[0])
		return;
	net_client_start(host, port, splitscreen_player_count());
	connecting = true;
	snprintf(status, sizeof(status), "Connecting to %s:%u ...", host, port);
}

void screen_network_worlds_message(const char* msg) {
	snprintf(next_message, sizeof(next_message), "%s", msg ? msg : "");
}

static void nworlds_try_browse(void);

static uint32_t now_ms(void) {
	return (uint32_t)time_diff_ms(t0, time_get());
}

static void nworlds_select(int option) {
	sound_play(pcm_click);
	requested = option;
}

static void screen_nworlds_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	t0 = time_get();
	last_browse_try = 0;
	connecting = false;
	world_count = 0;
	requested = -2;
	nworlds_try_browse();
	if(next_message[0]) {
		snprintf(status, sizeof(status), "%s", next_message);
		next_message[0] = 0;
	}
	/* back from the keyboard of "Join by IP" */
	if(join_pending) {
		join_pending = false;
		if(join_addr[0])
			nworlds_join_address(join_addr);
	}
}

/* open the LAN listener; the status line says why it does not work yet */
static void nworlds_try_browse(void) {
	if(!gstate.network) {
		/* Wii: net_init() still running in the background (or no Wi-Fi) */
		browsing = false;
		snprintf(status, sizeof(status), "Waiting for network ...");
		return;
	}
	browsing = net_lan_browse_start();
	if(browsing)
		snprintf(status, sizeof(status), "Searching for LAN worlds ...");
	else
		snprintf(status, sizeof(status), "LAN socket: %s",
				 nsock_last_error());
}

static void nworlds_leave(void) {
	net_lan_browse_stop();
	browsing = false;
}

static void screen_nworlds_update(struct screen* s, float dt) {
	uint32_t now = now_ms();

	/* the Wii brings its network up in the background: retry */
	if(!browsing && !connecting && now - last_browse_try > 1000) {
		last_browse_try = now;
		nworlds_try_browse();
	}
	if(browsing && !connecting)
		world_count = net_lan_browse_poll(worlds, now);

	if(requested != -2) {
		int r = requested;
		requested = -2;
		if(r == NWORLDS_JOIN_IP && !connecting) {
			join_pending = true;
			screen_keyboard_open(join_addr, sizeof(join_addr),
								 "Server address (IP or IP:port)",
								 &screen_network_worlds);
			return;
		}
		if(r == NWORLDS_BACK) {
			net_client_stop();
			nworlds_leave();
			gstate.multiplayer_join = false;
			screen_back();
			return;
		}
		if(!connecting && r >= 0 && (size_t)r < world_count) {
			struct net_lan_world* w = &worlds[r];
			if(w->version != PROTO_VERSION) {
				snprintf(status, sizeof(status),
						 "'%s' uses a different game version", w->name);
			} else {
				net_client_start(w->address, w->port,
								 splitscreen_player_count());
				connecting = true;
				snprintf(status, sizeof(status), "Connecting to %s ...",
						 w->name);
			}
		}
	}

	if(connecting) {
		switch(net_client_state()) {
			case NETC_PLAYING:
				connecting = false;
				nworlds_leave();
				screen_set(&screen_load_world);
				return;
			case NETC_FAILED:
			case NETC_CLOSED:
				connecting = false;
				snprintf(status, sizeof(status), "%s", net_client_error());
				net_client_stop();
				break;
			default:
				break;
		}
	}

	if(input_pressed(IB_BACK, 0) && !connecting)
		requested = NWORLDS_BACK;
}

static void screen_nworlds_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(0, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, 420, 420, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(0, ptr, px, py);

	const char* title = "LAN Worlds";
	gutil_text((vw - gutil_font_width(title, 24)) / 2, 30, title, 24, true);
	gutil_text((vw - gutil_font_width(status, 16)) / 2, 66, status, 16, true);

	int bw = 400, bh = 40, pitch = 50, top = 100;
	size_t shown = world_count < NWORLDS_VISIBLE ? world_count
												 : NWORLDS_VISIBLE;
	for(size_t i = 0; i < shown; i++) {
		snprintf(labels[i], sizeof(labels[i]), "%s  (%u)", worlds[i].name,
				 worlds[i].players + 1);
		gutil_button((vw - bw) / 2, top + (int)i * pitch, bw, bh, labels[i],
					 nworlds_select, (int)i, 0, (int)i);
	}
	if(shown == 0 && browsing && !connecting) {
		const char* hint = "Open a world to LAN in its game settings";
		gutil_text((vw - gutil_font_width(hint, 14)) / 2, top + 10, hint, 14,
				   true);
	}

	gutil_button(vw / 2 - 205, top + NWORLDS_VISIBLE * pitch + 10, 200, bh,
				 "Join by IP", nworlds_select, NWORLDS_JOIN_IP, 0,
				 NWORLDS_VISIBLE);
	gutil_button(vw / 2 + 5, top + NWORLDS_VISIBLE * pitch + 10, 200, bh,
				 "Back", nworlds_select, NWORLDS_BACK, 1, NWORLDS_VISIBLE);

	gutil_button_update();
	gutil_button_render();
	gutil_fit_end(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Join");
	icon_offset += gutil_control_icon(icon_offset, IB_BACK, "Back");

	if(ptr) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(ptr_x, ptr_y, glm_rad(pa), 0, 0, 256, 256,
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_network_worlds = {
	.reset = screen_nworlds_reset,
	.update = screen_nworlds_update,
	.render2D = screen_nworlds_render2D,
	.render3D = NULL,
	.render_world = false,
};
