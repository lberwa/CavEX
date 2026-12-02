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

/* Online friends: friend list with presence, incoming requests, search by
 * name. Talks to the lobby service through lobby_client. */

#include <stdio.h>
#include <string.h>

#include "../../graphics/gfx_settings.h"
#include "../../graphics/gui_util.h"
#include "../../network/lobby_client.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../platform/texture.h"
#include "../../platform/time.h"
#include "../../sound/sound.h"
#include "../game_state.h"
#include "screen.h"

#define FR_ROWS 5
#define FR_DESIGN_W 460
#define FR_DESIGN_H 430

enum fr_tab { TAB_FRIENDS, TAB_REQUESTS, TAB_SEARCH, TAB_COUNT };

/* button arguments */
#define ARG_BACK (-1)
#define ARG_PREV (-10)
#define ARG_NEXT (-11)
#define ARG_QUERY (-20)
#define ARG_NONE (-30)
#define ARG_TAB 100
#define ARG_ACT1 300
#define ARG_ACT2 400

static enum fr_tab tab = TAB_FRIENDS;
static int page = 0;
static int requested = ARG_NONE - 1; /* "nothing requested" */
static char query[LOBBY_NAME_LEN + 1] = "";
static bool query_pending = false;
static char line[96];       /* notice / feedback, shown instead of status */
static ptime_t line_time;
static bool line_set = false;
/* "Remove" needs a second click */
static char confirm_remove[LOBBY_ID_LEN + 1];
/* requests sent in this session (search shows "Sent") */
#define FR_SENT_MAX 16
static char sent[FR_SENT_MAX][LOBBY_ID_LEN + 1];
static int sent_count = 0;

static char tab_labels[TAB_COUNT][32];
static char row_labels[FR_ROWS][96];
static char query_label[64];

static void fr_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

static void fr_say(const char* text) {
	snprintf(line, sizeof(line), "%s", text);
	line_time = time_get();
	line_set = true;
}

static bool was_sent(const char* id) {
	for(int i = 0; i < sent_count; i++)
		if(!strcmp(sent[i], id))
			return true;
	return false;
}

static const struct lobby_list* fr_list(void) {
	switch(tab) {
		case TAB_FRIENDS: return lobby_client_friends();
		case TAB_REQUESTS: return lobby_client_requests();
		default: return lobby_client_search_results();
	}
}

/* rows available for list entries on this tab */
static int fr_rows(void) {
	return tab == TAB_SEARCH ? FR_ROWS - 1 : FR_ROWS;
}

static int fr_pages(void) {
	int n = fr_list()->count;
	int rows = fr_rows();
	return n == 0 ? 1 : (n + rows - 1) / rows;
}

static void screen_friends_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE - 1;
	confirm_remove[0] = 0;
	/* back from the keyboard */
	if(query_pending) {
		query_pending = false;
		tab = TAB_SEARCH;
		page = 0;
		sent_count = 0; /* a new search starts with fresh "Add" buttons */
		if(query[0]) {
			if(lobby_client_state() == LOBBYC_ONLINE) {
				lobby_client_search(query);
				fr_say("Searching ...");
			} else {
				fr_say("Not connected to the lobby");
			}
		}
	}
}

static void fr_entry_action(int index, bool second) {
	const struct lobby_list* l = fr_list();
	if(index < 0 || index >= l->count)
		return;
	const struct lobby_player* p = &l->entries[index];
	char msg[96];
	switch(tab) {
		case TAB_FRIENDS:
			if(strcmp(confirm_remove, p->id)) {
				snprintf(confirm_remove, sizeof(confirm_remove), "%s", p->id);
			} else {
				lobby_client_remove(p->id);
				confirm_remove[0] = 0;
				snprintf(msg, sizeof(msg), "Removed %s", p->name);
				fr_say(msg);
			}
			break;
		case TAB_REQUESTS:
			lobby_client_respond(p->id, !second);
			snprintf(msg, sizeof(msg), second ? "Declined %s" : "%s is now your friend",
					 p->name);
			fr_say(msg);
			break;
		case TAB_SEARCH:
			if(lobby_client_is_friend(p->id))
				break;
			/* "Sent" can be pressed again: the other side may have declined,
			 * which the lobby does not tell us */
			lobby_client_request(p->id);
			if(!was_sent(p->id) && sent_count < FR_SENT_MAX)
				snprintf(sent[sent_count++], sizeof(sent[0]), "%s", p->id);
			snprintf(msg, sizeof(msg), "Friend request sent to %s", p->name);
			fr_say(msg);
			break;
		default: break;
	}
}

static void screen_friends_update(struct screen* s, float dt) {
	char notice[96];
	if(lobby_client_take_notice(notice, sizeof(notice)))
		fr_say(notice);
	if(line_set && time_diff_ms(line_time, time_get()) > 5000)
		line_set = false;

	int pages = fr_pages();
	if(page >= pages)
		page = pages - 1;

	if(requested != ARG_NONE - 1) {
		int r = requested;
		requested = ARG_NONE - 1;
		if(r == ARG_BACK) {
			screen_set(&screen_network_worlds);
			return;
		} else if(r == ARG_QUERY) {
			query_pending = true;
			screen_keyboard_open(query, sizeof(query), "Search player name",
								 &screen_friends);
			return;
		} else if(r == ARG_PREV) {
			if(page > 0)
				page--;
		} else if(r == ARG_NEXT) {
			if(page + 1 < pages)
				page++;
		} else if(r >= ARG_TAB && r < ARG_TAB + TAB_COUNT) {
			tab = (enum fr_tab)(r - ARG_TAB);
			page = 0;
			confirm_remove[0] = 0;
			gutil_button_new_menu();
		} else if(r >= ARG_ACT2 && r < ARG_ACT2 + FR_ROWS) {
			fr_entry_action(page * fr_rows() + (r - ARG_ACT2), true);
		} else if(r >= ARG_ACT1 && r < ARG_ACT1 + FR_ROWS) {
			fr_entry_action(page * fr_rows() + (r - ARG_ACT1), false);
		}
	}

	if(input_pressed(IB_BACK, 0))
		requested = ARG_BACK;
}

static void fr_describe(const struct lobby_player* p, char* out, size_t size) {
	char tag[5];
	lobby_tag_of(p->id, tag);
	if(tab != TAB_FRIENDS)
		snprintf(out, size, "%s #%s", p->name, tag);
	else if(p->hosting)
		snprintf(out, size, "%s #%s - plays '%.24s'", p->name, tag, p->world);
	else
		snprintf(out, size, "%s #%s - %s", p->name, tag,
				 p->online ? "online" : "offline");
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
	gutil_text((vw - gutil_font_width(title, 24)) / 2, 14, title, 24, true);
	const char* info = line_set ? line : lobby_client_status();
	gutil_text((vw - gutil_font_width(info, 14)) / 2, 46, info, 14, true);

	/* tabs */
	const struct lobby_list* fl = lobby_client_friends();
	const struct lobby_list* rl = lobby_client_requests();
	snprintf(tab_labels[TAB_FRIENDS], sizeof(tab_labels[0]), "%sFriends (%u)",
			 tab == TAB_FRIENDS ? "> " : "", fl->count);
	snprintf(tab_labels[TAB_REQUESTS], sizeof(tab_labels[0]),
			 "%sRequests (%u)", tab == TAB_REQUESTS ? "> " : "", rl->count);
	snprintf(tab_labels[TAB_SEARCH], sizeof(tab_labels[0]), "%sSearch",
			 tab == TAB_SEARCH ? "> " : "");
	int tw = 146, tx = (vw - 3 * tw - 2 * 6) / 2;
	for(int t = 0; t < TAB_COUNT; t++)
		gutil_button(tx + t * (tw + 6), 70, tw, 34, tab_labels[t], fr_select,
					 ARG_TAB + t, t, 0);

	int top = 116, pitch = 42, bh = 36;
	int x0 = (vw - 440) / 2;
	int row = 1; /* navigation grid row */

	if(tab == TAB_SEARCH) {
		snprintf(query_label, sizeof(query_label), "Name: %s",
				 query[0] ? query : "(press to type)");
		gutil_button(x0, top, 440, bh, query_label, fr_select, ARG_QUERY, 0,
					 row++);
		top += pitch;
	}

	const struct lobby_list* l = fr_list();
	int rows = fr_rows();
	int first = page * rows;
	int shown = 0;
	for(int i = 0; i < rows && first + i < l->count; i++, shown++) {
		const struct lobby_player* p = &l->entries[first + i];
		int y = top + i * pitch;
		fr_describe(p, row_labels[i], sizeof(row_labels[i]));
		switch(tab) {
			case TAB_FRIENDS:
				gutil_button(x0, y, 340, bh, row_labels[i], fr_select, ARG_NONE,
							 0, row);
				gutil_button(x0 + 346, y, 94, bh,
							 strcmp(confirm_remove, p->id) ? "Remove" : "Sure?",
							 fr_select, ARG_ACT1 + i, 1, row);
				break;
			case TAB_REQUESTS:
				gutil_button(x0, y, 240, bh, row_labels[i], fr_select, ARG_NONE,
							 0, row);
				gutil_button(x0 + 246, y, 94, bh, "Accept", fr_select,
							 ARG_ACT1 + i, 1, row);
				gutil_button(x0 + 346, y, 94, bh, "Decline", fr_select,
							 ARG_ACT2 + i, 2, row);
				break;
			default: {
				const char* act = lobby_client_is_friend(p->id) ? "Friend"
					: was_sent(p->id)                         ? "Sent"
															   : "Add";
				gutil_button(x0, y, 340, bh, row_labels[i], fr_select, ARG_NONE,
							 0, row);
				gutil_button(x0 + 346, y, 94, bh, act, fr_select, ARG_ACT1 + i,
							 1, row);
			} break;
		}
		row++;
	}

	if(shown == 0 && lobby_client_state() == LOBBYC_ONLINE) {
		const char* hint = tab == TAB_FRIENDS
			? "No friends yet - find them under Search"
			: tab == TAB_REQUESTS ? "No open friend requests"
			: query[0]            ? "Nobody found"
								  : "";
		gutil_text((vw - gutil_font_width(hint, 14)) / 2, top + 10, hint, 14,
				   true);
	}

	int by = 116 + FR_ROWS * pitch + 8;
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
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Select");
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
