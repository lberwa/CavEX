/*
	Copyright (c) 2022 ByteBit/xtreme8000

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

#ifndef SCREEN_H
#define SCREEN_H

#include <stdbool.h>
#include <stddef.h>

#include "../../cglm/cglm.h"

#define MAX_SCREEN_STACK 16 

struct screen {
	void (*reset)(struct screen* s, int width, int height);
	void (*update)(struct screen* s, float dt);
	void (*render2D)(struct screen* s, int width, int height);
	void (*render3D)(struct screen* s, mat4 view);
	bool render_world;
};

extern struct screen screen_ingame;
extern struct screen screen_game_menu;
extern struct screen screen_game_settings;
extern struct screen screen_load_world;
extern struct screen screen_generate_world;

extern struct screen screen_select_world;
extern struct screen screen_network_worlds;
extern struct screen screen_friends;
extern struct screen screen_accounts;
extern struct screen screen_profiles;
extern struct screen screen_assign_players;
extern struct screen screen_new_player;
extern struct screen screen_manage_players;
/* the players screen; Back returns to `back` */
void screen_manage_players_open(struct screen* back);
/* the same, moving every local player into the account at once */
void screen_manage_players_sync_all(struct screen* back,
									const char* account_id);
/* make a new player (keyboard, then account or local), operated with the
 * controller of `player`; afterwards back to `back` and done(id),
 * done(NULL) if cancelled */
void screen_new_player_open(int player, struct screen* back,
							void (*done)(const char* id));
/* a release world has old player data: ask who it belongs to, then call
 * on_done(true), or on_done(false) on cancel */
void screen_assign_players_open(const char* world_dir, const char* title,
								void (*on_done)(bool ok));
/* Create a new world folder + level.dat under paths.worlds (folder name
 * derived from name, made unique). seed_str: number, text or "" (random).
 * out_path receives the world folder. Shared by the menu and --server. */
bool world_new_on_disk(const char* name, const char* seed_str,
					   char* out_path, size_t out_len);

/* status line shown on the next visit of the LAN world list */
void screen_network_worlds_message(const char* msg);
extern struct screen screen_new_world;
extern struct screen screen_mainmenu;
extern struct screen spieleranzahl_auswählen;
extern struct screen screen_controllerauswahl;
extern struct screen screen_server;
extern struct screen screen_inventory;
extern struct screen screen_inventory_creative;
extern struct screen screen_crafting;
extern struct screen screen_dispenser;
extern struct screen screen_furnace;
extern struct screen screen_brewing_stand;
extern struct screen screen_chest;
extern struct screen screen_iron_chest;
extern struct screen screen_sign;
extern struct screen screen_pause;
extern struct screen screen_enchanting_table;
extern struct screen screen_keyboard;
extern struct screen screen_msettings;

/* Open the on-screen keyboard. The current contents of `target` are edited in
 * place; on "OK" the result (max `max_len` bytes incl. terminator) is written
 * back to `target`, on "Cancel" it is left unchanged. Afterwards `on_done` is
 * shown. */
void screen_keyboard_open(char* target, size_t max_len, const char* title,
						  struct screen* on_done);
void screen_keyboard_open_player(int player, char* target, size_t max_len,
								 const char* title, struct screen* on_done);
/* the same from a menu, typed with the controller of input_player */
void screen_keyboard_open_menu_for(int input_player, char* target,
								   size_t max_len, const char* title,
								   struct screen* on_done);

void screen_set(struct screen* s);
void menu_screen_set(struct screen* s);
void screen_set_player(int player, struct screen* s);
struct screen* screen_get_player(int player);
void screen_back(void);
int screen_gui_scale(int width, int height, int gui_width, int gui_height);
void screen_viewport_size(int player, int* width, int* height);
bool screen_pointer_local(int player, int view_width, int view_height,
						  float* x, float* y, float* angle);


void screen_crafting_set_windowc(int player, uint8_t container);
void screen_dispenser_set_windowc(int player, uint8_t container);
void screen_furnace_set_windowc(int player, uint8_t container);
void screen_furnace_set_state(int player, uint16_t burn_time,
							  uint16_t burn_total, uint16_t cook_time,
							  uint16_t cook_total);
void screen_chest_set_windowc(int player, uint8_t container);
void screen_chest_set_ender(int player, bool is_ender);
void screen_iron_chest_set_windowc(int player, uint8_t container);
void screen_sign_set_windowc(int player, uint8_t container);

void screen_brewing_stand_set_windowc(int player, uint8_t container);
void screen_brewing_stand_set_state(int player, uint16_t brew_time,
									uint16_t brew_total);
void screen_enchanting_table_set_windowc(int player, uint8_t container);

#endif
