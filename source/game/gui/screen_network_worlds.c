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
#include "../../network/lobby_client.h"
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
#define NWORLDS_FRIENDS (-4)

/* one row: a LAN world, or a friend's world reached through the lobby */
struct nw_entry {
	bool online;
	struct net_lan_world lan;
	struct lobby_player friend_host;
};

static struct net_lan_world lan_worlds[NET_LAN_MAX_WORLDS];
static struct nw_entry worlds[NET_LAN_MAX_WORLDS + LOBBY_MAX_LIST];
static size_t world_count = 0;
static char labels[NWORLDS_VISIBLE][96];
/* waiting for the lobby to hand out a relay session */
static bool joining_lobby = false;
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
	joining_lobby = false;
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

/* LAN worlds first; then friends' worlds, unless that friend is also seen on
 * the LAN (same console id) -- the direct connection wins */
static void nworlds_build_list(uint32_t now) {
	size_t lan_count = 0;
	if(browsing)
		lan_count = net_lan_browse_poll(lan_worlds, now);
	world_count = 0;
	for(size_t i = 0; i < lan_count; i++) {
		struct nw_entry* e = &worlds[world_count++];
		memset(e, 0, sizeof(*e));
		e->lan = lan_worlds[i];
	}
	if(lobby_client_state() != LOBBYC_ONLINE)
		return;
	const struct lobby_list* fl = lobby_client_friends();
	for(int i = 0; i < fl->count; i++) {
		const struct lobby_player* p = &fl->entries[i];
		if(!p->hosting)
			continue;
		bool on_lan = false;
		for(size_t k = 0; k < lan_count; k++)
			if(!strcmp(lan_worlds[k].host_id, p->id))
				on_lan = true;
		if(on_lan)
			continue;
		struct nw_entry* e = &worlds[world_count++];
		memset(e, 0, sizeof(*e));
		e->online = true;
		e->friend_host = *p;
	}
}

static void nworlds_join_entry(const struct nw_entry* w) {
	if(w->online) {
		const struct lobby_player* p = &w->friend_host;
		if(p->game_version != PROTO_VERSION) {
			snprintf(status, sizeof(status),
					 "%s uses a different game version", p->name);
		} else if(lobby_client_join(p->id)) {
			joining_lobby = true;
			snprintf(status, sizeof(status), "Asking %s ...", p->name);
		} else {
			snprintf(status, sizeof(status), "Not connected to the lobby");
		}
		return;
	}
	if(w->lan.version != PROTO_VERSION) {
		snprintf(status, sizeof(status), "'%s' uses a different game version",
				 w->lan.name);
	} else {
		net_client_start(w->lan.address, w->lan.port,
						 splitscreen_player_count());
		connecting = true;
		snprintf(status, sizeof(status), "Connecting to %s ...", w->lan.name);
	}
}

static void screen_nworlds_update(struct screen* s, float dt) {
	uint32_t now = now_ms();

	/* the Wii brings its network up in the background: retry */
	if(!browsing && !connecting && now - last_browse_try > 1000) {
		last_browse_try = now;
		nworlds_try_browse();
	}
	if(!connecting && !joining_lobby)
		nworlds_build_list(now);

	/* the lobby answered our join request */
	if(joining_lobby) {
		uint32_t session;
		char text[96];
		int r = lobby_client_join_poll(&session, text, sizeof(text));
		if(r == 1) {
			char host[64];
			uint16_t port;
			lobby_client_endpoint(host, sizeof(host), &port);
			joining_lobby = false;
			net_client_start_relay(host, port, session,
								   splitscreen_player_count());
			connecting = true;
			snprintf(status, sizeof(status), "Connecting to %s via %s ...",
					 text, host);
		} else if(r == -1) {
			joining_lobby = false;
			snprintf(status, sizeof(status), "%s", text);
		}
	}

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
		if(r == NWORLDS_FRIENDS && !connecting) {
			lobby_client_join_cancel();
			nworlds_leave();
			screen_set(&screen_friends);
			return;
		}
		if(r == NWORLDS_BACK) {
			lobby_client_join_cancel();
			net_client_stop();
			nworlds_leave();
			/* keep multiplayer_join: going forward again from the previous
			 * screen must lead back here (the main menu sets it anyway) */
			screen_back();
			return;
		}
		if(!connecting && !joining_lobby && r >= 0 && (size_t)r < world_count)
			nworlds_join_entry(&worlds[r]);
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

	/* friend requests etc. while the list is open */
	char notice[96];
	if(!connecting && !joining_lobby
	   && lobby_client_take_notice(notice, sizeof(notice)))
		snprintf(status, sizeof(status), "%s", notice);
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

	const char* title = "Network Worlds";
	gutil_text_fit(vw / 2, 30, title, 24, vw - 20);
	gutil_text_fit(vw / 2, 66, status, 16, vw - 20);

	int bw = 400, bh = 40, pitch = 50, top = 100;
	size_t shown = world_count < NWORLDS_VISIBLE ? world_count
												 : NWORLDS_VISIBLE;
	for(size_t i = 0; i < shown; i++) {
		/* world (and host) on the left, how it is reached on the right; both
		 * buttons join */
		if(worlds[i].online)
			snprintf(labels[i], sizeof(labels[i]), "%s: %s (%u)",
					 worlds[i].friend_host.name, worlds[i].friend_host.world,
					 worlds[i].friend_host.players);
		else
			snprintf(labels[i], sizeof(labels[i]), "%s (%u)",
					 worlds[i].lan.name, worlds[i].lan.players + 1);
		int x = (vw - bw) / 2, y = top + (int)i * pitch;
		gutil_button(x, y, bw - 96, bh, labels[i], nworlds_select, (int)i, 0,
					 (int)i);
		gutil_button(x + bw - 90, y, 90, bh,
					 worlds[i].online ? "Online" : "LAN", nworlds_select,
					 (int)i, 1, (int)i);
	}
	if(shown == 0 && browsing && !connecting) {
		const char* hint = "Open a world to LAN in its game settings";
		if(lobby_client_state() == LOBBYC_ONLINE && !lobby_client_has_player())
			hint = "No LAN worlds (local players see LAN worlds only)";
		else if(lobby_client_state() == LOBBYC_ONLINE)
			hint = "No LAN worlds, no friend is hosting";
		gutil_text_fit(vw / 2, top + 10, hint, 14, vw - 20);
	}

	int by = top + NWORLDS_VISIBLE * pitch + 10;
	gutil_button(vw / 2 - 200, by, 130, bh, "Join by IP", nworlds_select,
				 NWORLDS_JOIN_IP, 0, NWORLDS_VISIBLE);
	gutil_button(vw / 2 - 65, by, 130, bh, "Friends", nworlds_select,
				 NWORLDS_FRIENDS, 1, NWORLDS_VISIBLE);
	gutil_button(vw / 2 + 70, by, 130, bh, "Back", nworlds_select,
				 NWORLDS_BACK, 2, NWORLDS_VISIBLE);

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
