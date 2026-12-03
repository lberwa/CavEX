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

#include <stdio.h>
#include <stdlib.h>

#if 0
#define CAVEX_DEBUG_PRINTF(...) printf(__VA_ARGS__)
#else
#define CAVEX_DEBUG_PRINTF(...) ((void)0)
#endif

#include "../../graphics/gui_util.h"
#include "../../graphics/gfx_settings.h"
#include "../../network/level_archive.h"
#include "../../network/server_interface.h"
#include "../../network/identity.h"
#include "../../network/deleted_players.h"
#include "../../network/legacy_players.h"
#include "../../network/lobby_client.h"
#include "../../network/players.h"
#include "../../platform/time.h"
#include "../../network/net_world.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../stack.h"
#include "../../util.h"
#include "../game_state.h"
#include "screen.h"
#include "../../sound/sound.h"

#include <assert.h>
#include <dirent.h>
#include <sys/stat.h>
#include "../../m-lib/m-string.h"
#include <string.h>
#include <time.h>

#ifdef PLATFORM_PC
// #define DEBUG_SCREEN_SELECT_WORLD
#endif

static struct stack* worlds = NULL;

static size_t gui_selection;
static int scroll_offset;

static int top_visible;
static int bottom_visible;
static int height_visible;
static int entry_height = 36 * GFX_GUI_SCALE;
static int side_padding = 2 * GFX_GUI_SCALE;

struct world_option {
	string_t name;
	string_t directory;
	string_t path;
	int64_t last_access;
	int64_t byte_size;
};

/* the world being opened while its old player data is assigned */
static char pending_path[512];
static char pending_name[96];

static void sworld_load(const char* path, const char* name) {
	struct server_rpc rpc = {0};
	rpc.type = SRPC_LOAD_WORLD;
#ifdef SPLITSCREEN
	rpc.player_id = 0;
	rpc.payload.load_world.num_players = (uint8_t)splitscreen_player_count();
#endif
	for(int i = 0; i < SRPC_LOCAL_SLOTS; i++)
		identity_player_key(i, rpc.payload.load_world.player_keys[i],
							SRPC_PLAYER_KEY_LEN);
	string_init_set_str(rpc.payload.load_world.name, path);
	net_world_loading(path, name);
	svin_rpc_send(&rpc);
	net_world_loaded();
	screen_set(&screen_load_world);
}

/* --- before a world opens: saves of deleted players are cleaned up --- */

#define CHECK_TIMEOUT_MS 3000

static bool checking;      /* waiting for the lobby's tombstones */
static bool resume_open;   /* back from the assign screen: open the world */
static ptime_t check_start;
static char check_ids[LOBBY_MAX_QUERY][LOBBY_ID_LEN + 1];
static int check_count;

static bool account_linked(const char* account_id) {
	const struct lobby_accounts* acc = lobby_client_accounts();
	for(int i = 0; i < acc->count; i++)
		if(!strcmp(acc->entries[i].id, account_id))
			return true;
	return false;
}

/* decide for every save, apply, then open the world. hits: the lobby's
 * tombstones (none when offline) */
static void sworld_cleanup_and_load(int hit_count,
									const struct lobby_deleted* hits) {
	enum deleted_action actions[LOBBY_MAX_QUERY];
	for(int i = 0; i < check_count; i++) {
		const struct lobby_deleted* hit = NULL;
		for(int k = 0; k < hit_count && !hit; k++)
			if(!strcmp(hits[k].id, check_ids[i]))
				hit = hits + k;
		actions[i] = deleted_players_decide(
			players_find(check_ids[i]) != NULL,
			players_is_deleted_local(check_ids[i]), hit,
			hit && account_linked(hit->account));
	}
	deleted_players_apply(pending_path, check_count,
						  (const char(*)[LOBBY_ID_LEN + 1])check_ids, actions);
	sworld_load(pending_path, pending_name);
}

/* open the world in pending_path: ask the lobby about its player saves
 * first (when online), the answer arrives in update */
static void sworld_open(void) {
	check_count = deleted_players_scan(pending_path, check_ids, LOBBY_MAX_QUERY);
	if(check_count > 0 && lobby_client_state() == LOBBYC_ONLINE
	   && lobby_client_deleted_query(check_count,
									 (const char(*)[LOBBY_ID_LEN + 1])check_ids)) {
		checking = true;
		check_start = time_get();
		return;
	}
	sworld_cleanup_and_load(0, NULL);
}

static void sworld_poll_check(void) {
	static struct lobby_deleted hits[LOBBY_MAX_QUERY];
	int count = 0;
	int r = lobby_client_deleted_poll(&count, hits, LOBBY_MAX_QUERY);
	bool late = time_diff_ms(check_start, time_get()) > CHECK_TIMEOUT_MS;
	if(r == 0 && !late)
		return;
	checking = false;
	sworld_cleanup_and_load(r == 1 ? count : 0, hits);
}

static void sworld_assigned(bool ok) {
	/* the world opens from the world list (which shows the wait) */
	resume_open = ok;
	screen_set(&screen_select_world);
}

static int sworld_compare_last_access(const void* lhs, const void* rhs) {
	const struct world_option* left = lhs;
	const struct world_option* right = rhs;

	if(left->last_access < right->last_access)
		return 1;
	if(left->last_access > right->last_access)
		return -1;
	return strcmp(string_get_cstr(left->directory),
				  string_get_cstr(right->directory));
}

/* recompute the list layout for the current height (must be done every frame so
 * the dark band / list track the window when it is resized) */
static void sworld_layout(int height) {
	top_visible = height * 0.133F;
	bottom_visible = height - 32 * GFX_GUI_SCALE;
	height_visible = bottom_visible - height * 0.133F;
}

static void screen_sworld_reset(struct screen* s, int width, int height) {
	input_pointer_enable(true);

	gstate_set_capture_input_all(false);

	if(worlds) {
		while(!stack_empty(worlds)) {
			struct world_option opt;
			stack_pop(worlds, &opt);
			string_clear(opt.name);
			string_clear(opt.directory);
			string_clear(opt.path);
		}

		stack_destroy(worlds);
		free(worlds);
		worlds = NULL;
	}

	worlds = malloc(sizeof(struct stack));
	stack_create(worlds, 8, sizeof(struct world_option));

	const char* saves_path
		= config_read_string(&gstate.config_user, "paths.worlds", "saves");

	DIR* d = opendir(saves_path);

	if(d) {
		struct dirent* dir;
		while((dir = readdir(d))) {
			if(*dir->d_name != '.') {
				char candidate[512];
				struct stat st;
				snprintf(candidate, sizeof(candidate), "%s/%s", saves_path,
						dir->d_name);
				if(stat(candidate, &st) != 0 || !S_ISDIR(st.st_mode))
					continue;
				struct world_option opt;
				string_init_printf(opt.path, "%s/%s", saves_path, dir->d_name);
#ifdef DEBUG_SCREEN_SELECT_WORLD
				CAVEX_DEBUG_PRINTF("[DEBUG screen_select_world] scanning '%s'\n", string_get_cstr(opt.path));
#endif
				struct level_archive la;
				if(level_archive_create(&la, opt.path)) {
#ifdef DEBUG_SCREEN_SELECT_WORLD
					CAVEX_DEBUG_PRINTF("[DEBUG screen_select_world] create OK for '%s'\n", string_get_cstr(opt.path));
#endif
					char name[64];

					if(!level_archive_read(&la, LEVEL_NAME, name, sizeof(name))) {
#ifdef DEBUG_SCREEN_SELECT_WORLD
						CAVEX_DEBUG_PRINTF("[DEBUG screen_select_world] LEVEL_NAME read failed\n");
#endif
						strcpy(name, "Missing name");
					}

					string_init_set_str(opt.name, name);
					string_init_set_str(opt.directory, dir->d_name);

					if(!level_archive_read(&la, LEVEL_DISK_SIZE, &opt.byte_size,
										   0))
						opt.byte_size = 0;

					if(!level_archive_read(&la, LEVEL_LAST_PLAYED,
										   &opt.last_access, 0))
						opt.last_access = 0;

					level_archive_destroy(&la);
					stack_push(worlds, &opt);
				} else {
					string_clear(opt.path);
				}
			}
		}

		closedir(d);
	}

	if(stack_size(worlds) > 1) {
		size_t count = stack_size(worlds);
		struct world_option* options = malloc(count * sizeof(*options));
		if(options) {
			for(size_t i = 0; i < count; i++)
				stack_at(worlds, options + i, i);
			qsort(options, count, sizeof(*options), sworld_compare_last_access);
			stack_destroy(worlds);
			stack_create(worlds, count, sizeof(*options));
			for(size_t i = 0; i < count; i++)
				stack_push(worlds, options + i);
			free(options);
		}
	}

	gui_selection = 0;
	scroll_offset = side_padding;
	sworld_layout(height);

	checking = false;
	if(resume_open) {
		resume_open = false;
		sworld_open();
	}
}

static void screen_sworld_update(struct screen* s, float dt) {
	if(checking) {
		sworld_poll_check();
		return;
	}
	int view_w, view_h;
	screen_viewport_size(0, &view_w, &view_h);
	sworld_layout(view_h);

	if(input_pressed(IB_GUI_UP, 0) && gui_selection > 0)
		gui_selection--;

	if(input_pressed(IB_GUI_DOWN, 0) && gui_selection < stack_size(worlds))
		gui_selection++;

	if(scroll_offset + (int)gui_selection * entry_height < 4)
		scroll_offset = side_padding - (int)gui_selection * entry_height;

	if(scroll_offset + (int)(gui_selection + 1) * entry_height
	   >= height_visible - side_padding)
		scroll_offset = height_visible - side_padding
			- (int)(gui_selection + 1) * entry_height;

	if(input_pressed(IB_GUI_CLICK, 0)) {
		if(gui_selection == stack_size(worlds)) {
			// "New World" entry selected
			sound_play(pcm_click);
			screen_set(&screen_new_world);
		} else if(stack_size(worlds) > 0) {
			// load the selected existing world
			sound_play(pcm_click);
			struct world_option opt;
			stack_at(worlds, &opt, gui_selection);
			snprintf(pending_path, sizeof(pending_path), "%s",
					 string_get_cstr(opt.path));
			snprintf(pending_name, sizeof(pending_name), "%s",
					 string_get_cstr(opt.name));

			/* a world from a release: whose is its old player data? */
			bool present[LEGACY_SOURCES];
			if(legacy_players_pending(pending_path, present))
				screen_assign_players_open(pending_path, pending_name,
										   sworld_assigned);
			else
				sworld_open();
		}
	}

	if(input_pressed(IB_BACK, 0)) {
		screen_back();
		sound_play(pcm_click);
	}
}

static void screen_sworld_render2D(struct screen* s, int width, int height) {
	sworld_layout(height);

	gutil_bg();

	gutil_text((width - gutil_font_width("Select World", 8 * GFX_GUI_SCALE)) / 2,
			   top_visible - 8 * GFX_GUI_SCALE * 1.5F, "Select World", 8 * GFX_GUI_SCALE, true);

	gfx_texture(false);
	gutil_texquad_col(0, top_visible, 0, 0, 0, 0, width, height_visible, 0, 0,
					  0, 128);
	gfx_texture(true);

	gfx_scissor(true, 0, top_visible, width, height_visible);

	int offset = scroll_offset;

	for(size_t idx = 0; idx < stack_size(worlds); idx++) {
		struct world_option opt;
		stack_at(worlds, &opt, idx);

		if(gui_selection == idx) {
			gfx_texture(false);
			gutil_texquad_col((width - 220 * GFX_GUI_SCALE) / 2.0F, top_visible + offset, 0, 0,
							  0, 0, 220 * GFX_GUI_SCALE, 36 * GFX_GUI_SCALE, 128, 128, 128, 255);
			gutil_texquad_col((width - 218 * GFX_GUI_SCALE) / 2.0F, top_visible + GFX_GUI_SCALE + offset, 0,
							  0, 0, 0, 218 * GFX_GUI_SCALE, 34 * GFX_GUI_SCALE, 0, 0, 0, 255);
			gfx_texture(true);
		}

		gutil_text((width - 218 * GFX_GUI_SCALE) / 2.0F + 3 * GFX_GUI_SCALE, top_visible + 3 * GFX_GUI_SCALE + offset,
				   (char*)string_get_cstr(opt.name), 8 * GFX_GUI_SCALE, true);

		char tmp_time[32];
		time_t display_time = (time_t)(opt.last_access / 1000);
		strftime(tmp_time, sizeof(tmp_time), "%D %I:%M %p",
				 gmtime(&display_time));

		char tmp[128];
		snprintf(tmp, sizeof(tmp), "\2477%s (%s, %0.2fMB)",
				 string_get_cstr(opt.directory), tmp_time,
				 opt.byte_size / 1000.0F / 1000.0F);

		gutil_text((width - 218 * GFX_GUI_SCALE) / 2.0F + 3 * GFX_GUI_SCALE, 
					top_visible + 14 * GFX_GUI_SCALE + offset, tmp, 8 * GFX_GUI_SCALE, true);
		offset += entry_height;
	}

	gfx_scissor(false, 0, 0, 0, 0);

	bool selected = (gui_selection == stack_size(worlds));

    	// Texcoords für hell/dunkel
    	int tex_x = 0;
    	int tex_y = selected ? 62 : 42; // hell : dunkel
    	int tex_w = 200;
    	int tex_h = 20;

    	// Button skalieren auf 300x40
		gfx_bind_texture(&texture_gui2);
    	gutil_texquad(width / 2, height - 55, tex_x, tex_y, tex_w, tex_h, 300, 40);

    	gutil_text(width / 2 + 300/2 - (gutil_font_width("New World", 20)/2),
				   height - 55 + 10, "New World", 20, true);

	int icon_offset = 16 * GFX_GUI_SCALE;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Play world");
	icon_offset += gutil_control_icon(icon_offset, IB_HOME, "Quit");

	if(checking) {
		const char* wait = "Checking players ...";
		gutil_text((width - gutil_font_width(wait, 8 * GFX_GUI_SCALE)) / 2,
				   height / 2, wait, 8 * GFX_GUI_SCALE, true);
	}
}

struct screen screen_select_world = {
	.reset = screen_sworld_reset,
	.update = screen_sworld_update,
	.render2D = screen_sworld_render2D,
	.render3D = NULL,
	.render_world = false,
};
