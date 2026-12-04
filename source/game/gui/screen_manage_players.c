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

/* Managing the players of this console: make, rename and delete them, move
 * local players into an account ("sync") and take account players out of it
 * ("decouple"). Account actions need the lobby. */

#include <stdio.h>
#include <string.h>

#include "../../config.h"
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

#define PL_DESIGN_W 460
#define PL_DESIGN_H 420
#define PL_ROWS 6
#define PL_WAIT_MS 5000

enum pl_state {
	PL_LIST,
	PL_MENU,           /* actions of one player */
	PL_CONFIRM_DELETE,
	PL_CHOOSE_ACCOUNT, /* which account to sync into */
	PL_WAITING,        /* the lobby is busy with our request */
	PL_MESSAGE,
};

/* what PL_WAITING waits for */
enum pl_job {
	JOB_NONE,
	JOB_SYNC,     /* one or more local players into an account */
	JOB_RENAME,   /* an account player */
	JOB_DECOUPLE,
	JOB_DELETE,   /* an account player */
};

#define ARG_NONE (-100)
#define ARG_BACK (-1)
#define ARG_NEW (-2)
#define ARG_SYNC_ALL (-3)
#define ARG_PREV (-4)
#define ARG_NEXT (-5)
#define ARG_RENAME (-6)
#define ARG_SYNC (-7)
#define ARG_DECOUPLE (-8)
#define ARG_DELETE (-9)
#define ARG_YES (-10)
#define ARG_OK (-11)
#define ARG_ROW 0        /* + list index */
#define ARG_ACCOUNT 1000 /* + account index */

static enum pl_state state;
static struct screen* back_screen;
static int page;
static int requested = ARG_NONE;
static char selected[LOBBY_ID_LEN + 1]; /* the player of the menu */
static char message[96];

/* keyboard target for renaming; non-empty selected + this flag = back from
 * the keyboard */
static char new_name[LOBBY_NAME_LEN + 1];
static bool renaming;

/* the running lobby job */
static enum pl_job job;
static ptime_t job_start;
static char job_id[LOBBY_ID_LEN + 1];
static char job_account[LOBBY_ID_LEN + 1];
static char job_name[LOBBY_NAME_LEN + 1];
static char job_base_name[LOBBY_NAME_LEN + 1];
static int job_name_try;
/* sync: the local players still to go, and how many went */
static char sync_ids[PLAYERS_MAX_LOCAL][LOBBY_ID_LEN + 1];
static int sync_count, sync_next, sync_done;
static bool sync_all;

static char row_labels[PL_ROWS][64];
static char tag_labels[PL_ROWS][48];
static char menu_title[64];
static char action_labels[4][64];
static char page_label[16];

static void pl_select(int arg) {
	sound_play(pcm_click);
	requested = arg;
}

static bool online(void) {
	return lobby_client_state() == LOBBYC_ONLINE;
}

/* all players fit: PL_ROWS rows; else the page arrows take the last row */
static int rows_per_page(void) {
	return players_count() > PL_ROWS ? PL_ROWS - 1 : PL_ROWS;
}

static int page_count(void) {
	int n = players_count();
	return n == 0 ? 1 : (n + rows_per_page() - 1) / rows_per_page();
}

static void show_message(const char* text) {
	snprintf(message, sizeof(message), "%s", text);
	state = PL_MESSAGE;
}

static void saves_dir(char* out, size_t size) {
	snprintf(out, size, "%s",
			 config_read_string(&gstate.config_user, "paths.worlds", "saves"));
}

void screen_manage_players_open(struct screen* back) {
	back_screen = back;
	state = PL_LIST;
	page = 0;
	job = JOB_NONE;
	renaming = false;
	screen_set(&screen_manage_players);
}

static void start_sync(const char* account_id);

void screen_manage_players_sync_all(struct screen* back,
									const char* account_id) {
	screen_manage_players_open(back);
	sync_all = true;
	start_sync(account_id);
}

/* ------------------------------------------------------------ the jobs */

static void start_job(enum pl_job j) {
	job = j;
	job_start = time_get();
	state = PL_WAITING;
}

/* send the CREATE for the current sync player */
static void sync_send(void) {
	if(!lobby_client_player_create(job_account, job_id, job_name)) {
		show_message("No connection to the lobby");
		job = JOB_NONE;
		return;
	}
	start_job(JOB_SYNC);
}

/* next local player of the sync list, or the summary */
static void sync_step(void) {
	while(sync_next < sync_count) {
		const struct player_entry* p = players_find(sync_ids[sync_next++]);
		if(!p || p->kind != PLAYER_LOCAL)
			continue;
		snprintf(job_id, sizeof(job_id), "%s", p->id);
		snprintf(job_base_name, sizeof(job_base_name), "%s", p->name);
		snprintf(job_name, sizeof(job_name), "%s", p->name);
		job_name_try = 1;
		sync_send();
		return;
	}
	job = JOB_NONE;
	char text[96];
	if(sync_done == 1 && !sync_all)
		snprintf(text, sizeof(text), "%s is now an account player", job_name);
	else
		snprintf(text, sizeof(text), "%d player%s moved to the account",
				 sync_done, sync_done == 1 ? "" : "s");
	show_message(text);
}

static void start_sync(const char* account_id) {
	snprintf(job_account, sizeof(job_account), "%s", account_id);
	sync_count = sync_next = sync_done = 0;
	if(sync_all) {
		for(int i = 0; i < players_count(); i++)
			if(players_get(i)->kind == PLAYER_LOCAL)
				snprintf(sync_ids[sync_count++], LOBBY_ID_LEN + 1, "%s",
						 players_get(i)->id);
	} else {
		snprintf(sync_ids[sync_count++], LOBBY_ID_LEN + 1, "%s", selected);
	}
	sync_step();
}

/* the lobby's answer to a CREATE of the sync */
static void sync_result(uint8_t result) {
	char text[96];
	switch(result) {
		case LPR_OK:
			sync_done++;
			sync_step();
			break;
		case LPR_NAME_TAKEN:
			/* "Max" -> "Max2", "Max3" ... */
			if(++job_name_try > 99) {
				show_message("Could not find a free name");
				job = JOB_NONE;
				break;
			}
			{
				char suffix[4];
				snprintf(suffix, sizeof(suffix), "%d", job_name_try);
				int keep = LOBBY_NAME_LEN - (int)strlen(suffix);
				snprintf(job_name, sizeof(job_name), "%.*s%s", keep,
						 job_base_name, suffix);
			}
			sync_send();
			break;
		case LPR_ID_TAKEN:
		case LPR_DELETED: {
			/* the id is in use in the lobby: this player gets a new one,
			 * its saves in the worlds on this console move along */
			char dir[512], fresh[LOBBY_ID_LEN + 1];
			saves_dir(dir, sizeof(dir));
			if(!players_rekey(job_id, fresh, dir)) {
				show_message("Could not give the player a new id");
				job = JOB_NONE;
				break;
			}
			snprintf(job_id, sizeof(job_id), "%s", fresh);
			sync_send();
		} break;
		case LPR_FULL:
			snprintf(text, sizeof(text), "The account is full (%d players)",
					 LOBBY_MAX_PLAYERS);
			show_message(text);
			job = JOB_NONE;
			break;
		default:
			show_message("The lobby did not take the player");
			job = JOB_NONE;
			break;
	}
}

static void poll_job(void) {
	static const uint8_t request_of[] = {
		[JOB_SYNC] = LMSG_PLAYER_CREATE,
		[JOB_RENAME] = LMSG_PLAYER_RENAME,
		[JOB_DECOUPLE] = LMSG_PLAYER_DECOUPLE,
		[JOB_DELETE] = LMSG_PLAYER_DELETE,
	};
	uint8_t request, result;
	char id[LOBBY_ID_LEN + 1];
	while(job != JOB_NONE && lobby_client_player_poll(&request, id, &result)) {
		if(request != request_of[job] || strcmp(id, job_id))
			continue;
		if(job == JOB_SYNC) {
			sync_result(result);
			continue;
		}
		enum pl_job done = job;
		job = JOB_NONE;
		char text[96];
		if(result == LPR_OK) {
			if(done == JOB_RENAME)
				snprintf(text, sizeof(text), "Renamed to %s", job_name);
			else if(done == JOB_DECOUPLE)
				snprintf(text, sizeof(text),
						 "%s is now a local player of this console", job_name);
			else
				snprintf(text, sizeof(text), "%s is deleted", job_name);
			show_message(text);
		} else if(result == LPR_NAME_TAKEN) {
			snprintf(text, sizeof(text), "You already have a player called %s",
					 job_name);
			show_message(text);
		} else if(result == LPR_BAD_NAME) {
			show_message("A name has 1 to 16 letters, digits or symbols");
		} else {
			show_message("The lobby did not do it");
		}
	}
	if(job == JOB_NONE)
		return;
	if(!online()) {
		job = JOB_NONE;
		show_message("Lost the connection to the lobby");
	} else if(time_diff_ms(job_start, time_get()) > PL_WAIT_MS) {
		job = JOB_NONE;
		show_message("The lobby does not answer");
	}
}

/* --------------------------------------------------------- the actions */

static void after_rename(void) {
	renaming = false;
	const struct player_entry* p = players_find(selected);
	if(!new_name[0] || !p || !strcmp(new_name, p->name)) {
		state = PL_LIST; /* cancelled or unchanged */
		return;
	}
	if(!players_name_valid(new_name)) {
		show_message("A name has 1 to 16 letters, digits or symbols");
	} else if(p->kind == PLAYER_LOCAL) {
		char text[96];
		if(players_rename_local(p->id, new_name)) {
			snprintf(text, sizeof(text), "Renamed to %s", new_name);
		} else {
			snprintf(text, sizeof(text),
					 "There is a local player called %s already", new_name);
		}
		show_message(text);
	} else if(lobby_client_player_rename(p->id, new_name)) {
		snprintf(job_id, sizeof(job_id), "%s", p->id);
		snprintf(job_name, sizeof(job_name), "%s", new_name);
		start_job(JOB_RENAME);
	} else {
		show_message("No connection to the lobby");
	}
}

static void do_action(int r) {
	const struct player_entry* p = players_find(selected);
	if(!p) {
		state = PL_LIST;
		return;
	}
	bool account = p->kind == PLAYER_ACCOUNT;
	if(r == ARG_RENAME) {
		if(account && !online()) {
			show_message("Account players are renamed with a connection");
			return;
		}
		snprintf(new_name, sizeof(new_name), "%s", p->name);
		renaming = true;
		screen_keyboard_open(new_name, sizeof(new_name), "Rename player",
							 &screen_manage_players);
	} else if(r == ARG_SYNC) {
		if(!online()) {
			show_message("No connection to the lobby");
		} else if(lobby_client_accounts()->count == 0) {
			show_message("No account linked - see Settings, Online accounts");
		} else {
			sync_all = false;
			if(lobby_client_accounts()->count == 1)
				start_sync(lobby_client_accounts()->entries[0].id);
			else
				state = PL_CHOOSE_ACCOUNT;
		}
	} else if(r == ARG_DECOUPLE) {
		if(!online()) {
			show_message("No connection to the lobby");
		} else if(lobby_client_player_decouple(p->id)) {
			snprintf(job_id, sizeof(job_id), "%s", p->id);
			snprintf(job_name, sizeof(job_name), "%s", p->name);
			start_job(JOB_DECOUPLE);
		}
	} else if(r == ARG_DELETE) {
		if(account && !online())
			show_message("Account players are deleted with a connection");
		else
			state = PL_CONFIRM_DELETE;
	} else if(r == ARG_YES) {
		char text[96];
		snprintf(job_name, sizeof(job_name), "%s", p->name);
		if(!account) {
			players_delete_local(p->id);
			snprintf(text, sizeof(text), "%s is deleted", job_name);
			show_message(text);
		} else if(lobby_client_player_delete(p->id)) {
			snprintf(job_id, sizeof(job_id), "%s", p->id);
			start_job(JOB_DELETE);
		} else {
			show_message("No connection to the lobby");
		}
	}
}

static void new_player_done(const char* id) {
	(void)id; /* the list shows it */
}

/* ------------------------------------------------------------ screen */

static void screen_manage_players_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();
	input_pointer_enable(true);
	gstate_set_capture_input_all(false);
	requested = ARG_NONE;
	if(renaming)
		after_rename();
	else if(state != PL_WAITING && state != PL_MESSAGE)
		state = PL_LIST;
}

static void screen_manage_players_update(struct screen* s, float dt) {
	if(state == PL_WAITING) {
		poll_job();
		return;
	}
	if(requested == ARG_NONE && input_pressed(IB_BACK, 0))
		requested = ARG_BACK;
	if(requested == ARG_NONE)
		return;
	int r = requested;
	requested = ARG_NONE;
	gutil_button_new_menu();

	if(r == ARG_BACK || r == ARG_OK) {
		if(state == PL_LIST)
			screen_set(back_screen);
		else
			state = PL_LIST;
		return;
	}
	switch(state) {
		case PL_LIST:
			if(r == ARG_NEW) {
				screen_new_player_open(0, &screen_manage_players,
									   new_player_done);
			} else if(r == ARG_SYNC_ALL) {
				if(!online()) {
					show_message("No connection to the lobby");
				} else if(lobby_client_accounts()->count == 0) {
					show_message(
						"No account linked - see Settings, Online accounts");
				} else {
					sync_all = true;
					if(lobby_client_accounts()->count == 1)
						start_sync(lobby_client_accounts()->entries[0].id);
					else
						state = PL_CHOOSE_ACCOUNT;
				}
			} else if(r == ARG_PREV && page > 0) {
				page--;
			} else if(r == ARG_NEXT && page + 1 < page_count()) {
				page++;
			} else if(r >= ARG_ROW && r < players_count()) {
				snprintf(selected, sizeof(selected), "%s",
						 players_get(r)->id);
				state = PL_MENU;
			}
			break;
		case PL_MENU:
		case PL_CONFIRM_DELETE: do_action(r); break;
		case PL_CHOOSE_ACCOUNT: {
			const struct lobby_accounts* acc = lobby_client_accounts();
			int a = r - ARG_ACCOUNT;
			if(a >= 0 && a < acc->count)
				start_sync(acc->entries[a].id);
		} break;
		default: break;
	}
}

static void render_list(int vw, int x0, int bh) {
	gutil_text_fit(vw / 2, 44, lobby_client_status(), 12, vw - 20);
	int top = 66, pitch = 44;
	if(page >= page_count())
		page = page_count() - 1; /* players were deleted meanwhile */
	int rows = rows_per_page();
	int first = page * rows;
	for(int i = 0; i < rows && first + i < players_count(); i++) {
		const struct player_entry* p = players_get(first + i);
		snprintf(row_labels[i], sizeof(row_labels[i]), "%s", p->name);
		if(p->kind == PLAYER_ACCOUNT)
			snprintf(tag_labels[i], sizeof(tag_labels[i]), "Account: %s",
					 p->account_name);
		else
			snprintf(tag_labels[i], sizeof(tag_labels[i]), "Local");
		gutil_button(x0, top + i * pitch, 260, bh, row_labels[i], pl_select,
					 ARG_ROW + first + i, 0, i);
		gutil_text_fit(x0 + 260 + 90, top + i * pitch + 12, tag_labels[i], 14,
					   170);
	}
	if(page_count() > 1) {
		/* in the row of the sixth player */
		int ay = top + (PL_ROWS - 1) * pitch;
		snprintf(page_label, sizeof(page_label), "%d/%d", page + 1,
				 page_count());
		gutil_button(x0, ay, 60, bh, "<", pl_select, ARG_PREV, 0, PL_ROWS - 1);
		gutil_text(x0 + 70, ay + 10, page_label, 14, true);
		gutil_button(x0 + 130, ay, 60, bh, ">", pl_select, ARG_NEXT, 1,
					 PL_ROWS - 1);
	}
	int by = top + PL_ROWS * pitch + 4;
	gutil_button(x0, by, 440, bh, "Sync all local players (recommended)",
				 pl_select, ARG_SYNC_ALL, 0, PL_ROWS + 1);
	gutil_button(x0, by + bh + 8, 210, bh, "+ New player", pl_select, ARG_NEW,
				 0, PL_ROWS + 2);
	gutil_button(x0 + 230, by + bh + 8, 210, bh, "Back", pl_select, ARG_BACK, 1,
				 PL_ROWS + 2);
}

static void render_menu(int vw, int x0, int bh) {
	const struct player_entry* p = players_find(selected);
	if(!p)
		return;
	bool account = p->kind == PLAYER_ACCOUNT;
	snprintf(menu_title, sizeof(menu_title), "%s (%s)", p->name,
			 account ? p->account_name : "local");
	gutil_text_fit(vw / 2, 48, menu_title, 16, vw - 20);
	int top = 84, pitch = 50, row = 0;
	gutil_button(x0, top + row * pitch, 440, bh, "Rename", pl_select,
				 ARG_RENAME, 0, row);
	row++;
	if(account) {
		gutil_button(x0, top + row * pitch, 440, bh,
					 "Decouple (keep it on this console only)", pl_select,
					 ARG_DECOUPLE, 0, row);
	} else {
		const struct lobby_accounts* acc = lobby_client_accounts();
		if(acc->count == 1)
			snprintf(action_labels[0], sizeof(action_labels[0]),
					 "Sync to %s (recommended)", acc->entries[0].name);
		else
			snprintf(action_labels[0], sizeof(action_labels[0]),
					 "Sync to an account (recommended)");
		gutil_button(x0, top + row * pitch, 440, bh, action_labels[0],
					 pl_select, ARG_SYNC, 0, row);
	}
	row++;
	gutil_button(x0, top + row * pitch, 440, bh, "Delete", pl_select,
				 ARG_DELETE, 0, row);
	row++;
	gutil_button(x0, top + row * pitch + 12, 440, bh, "Back", pl_select,
				 ARG_BACK, 0, row);
}

static void screen_manage_players_render2D(struct screen* s, int width, int height) {
	gutil_bg();
	gutil_bg_panorama();

	float px, py, pa;
	bool ptr = screen_pointer_local(0, width, height, &px, &py, &pa);
	float ptr_x = px, ptr_y = py;

	int vw, vh;
	gutil_fit_begin(width, height, PL_DESIGN_W, PL_DESIGN_H, &vw, &vh);
	gutil_fit_pointer(&px, &py);
	gutil_button_reset(0, ptr, px, py);

	gutil_text_fit(vw / 2, 12, "Players", 24, vw - 20);
	int x0 = (vw - 440) / 2, bh = 36;

	switch(state) {
		case PL_LIST: render_list(vw, x0, bh); break;
		case PL_MENU: render_menu(vw, x0, bh); break;
		case PL_CONFIRM_DELETE: {
			const struct player_entry* p = players_find(selected);
			snprintf(menu_title, sizeof(menu_title), "Delete %s?",
					 p ? p->name : "");
			gutil_text_fit(vw / 2, 60, menu_title, 18, vw - 20);
			gutil_text_fit(vw / 2, 90,
						   "Their items end up in a chest in your worlds.", 14,
						   vw - 20);
			gutil_button(x0, 130, 210, bh, "Delete", pl_select, ARG_YES, 0, 0);
			gutil_button(x0 + 230, 130, 210, bh, "Cancel", pl_select, ARG_BACK,
						 1, 0);
		} break;
		case PL_CHOOSE_ACCOUNT: {
			gutil_text_fit(vw / 2, 52, "Into which account?", 16, vw - 20);
			const struct lobby_accounts* acc = lobby_client_accounts();
			int row = 0;
			for(int a = 0; a < acc->count && row < 4; a++, row++) {
				snprintf(action_labels[a % 4], sizeof(action_labels[0]),
						 "%s (recommended)", acc->entries[a].name);
				gutil_button(x0, 84 + row * 48, 440, bh, action_labels[a % 4],
							 pl_select, ARG_ACCOUNT + a, 0, row);
			}
			gutil_button(x0, 84 + row * 48 + 12, 440, bh, "Cancel", pl_select,
						 ARG_BACK, 0, row);
		} break;
		case PL_WAITING:
			gutil_text_fit(vw / 2, 120, "Asking the lobby ...", 16, vw - 20);
			break;
		case PL_MESSAGE:
			gutil_text_fit(vw / 2, 80, message, 15, vw - 20);
			gutil_button(x0 + 115, 130, 210, bh, "OK", pl_select, ARG_OK, 0, 0);
			break;
	}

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

struct screen screen_manage_players = {
	.reset = screen_manage_players_reset,
	.update = screen_manage_players_update,
	.render2D = screen_manage_players_render2D,
	.render3D = NULL,
	.render_world = false,
};
