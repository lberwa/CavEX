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
#include "../../graphics/gfx_settings.h"
#include "../../network/level_archive.h"
#include "../../network/server_interface.h"
#include "../../platform/gfx.h"
#include "../../platform/input.h"
#include "../../stack.h"
#include "../../util.h"
#include "../game_state.h"
#include "screen.h"
#include "../../sound/sound.h"

#ifdef PLATFORM_WII
#include "../../boot/extension.h"
#endif

#include <assert.h>
#include <dirent.h>
#include "../../m-lib/m-string.h"
#include <string.h>
#include <time.h>
#include <stdbool.h>
#include <stdio.h>

#define MAINMENU_OPTIONS 5
static const char* menu_options[MAINMENU_OPTIONS] = {
    "Start",
    "Multiplayer",
    "Server",
    "Settings",
    "Quit"
};

static bool server_failed = false;
#ifdef WITH_PYTHON
/* Gesetzt vom "Server"-Button-Callback (mainmenu_select); abgearbeitet in
   screen_mainmenu_update an der Frame-Grenze. mainmenu_select laeuft als
   gutil_button-Callback mitten in render2D (nach gfx_flip_buffers) -- wuerde man
   cavex_run_python_file dort direkt aufrufen, uebernimmt Python Video/GX im
   halbfertigen Frame und gfx_wii_restore laesst den Bildschirm schwarz. */
static bool server_requested = false;
#endif

static void mainmenu_select(int option) {
	sound_play(pcm_click);
	switch(option) {
		case 0:
			gstate.multiplayer_join = false;
			menu_screen_set(&spieleranzahl_auswählen);
			break;
		case 1:
			gstate.multiplayer_join = true;
			menu_screen_set(&spieleranzahl_auswählen);
			break;
		case 3: menu_screen_set(&screen_msettings); break;
		case 4: gstate.quit = true; break;
		case 2:
#ifdef WITH_PYTHON
			/* Nicht direkt hier aufrufen! Dieser Callback laeuft mitten in
			   render2D. Nur ein Flag setzen; screen_mainmenu_update ruft Python
			   dann an der Frame-Grenze auf (exakt wie der no_resources-Flow). */
			server_requested = true;
#else
			server_failed = true;
#endif
			break;
	}
}

// Python-Fehler (Datei:Zeile + Meldung), gesetzt von cavex_run_python_file
extern char g_py_error[160];
extern bool g_py_error_show;
extern bool g_python_returned;

static void screen_mainmenu_reset(struct screen* s, int width, int height) {
	gutil_button_new_menu();

	gstate.game_run = false;
#ifdef SPLITSCREEN
	gstate.num_players = 2;
#else
	gstate.num_players = 1;
#endif
	server_failed = false;
	input_pointer_enable(true);

	gstate_set_capture_input_all(false);
}
static void screen_mainmenu_update(struct screen* s, float dt) {
	/* Der Python-Overlay-Input darf nicht im selben Frame nochmals vom
	 * Hauptmenue verarbeitet werden (insbesondere HOME -> gstate.quit). */
	if(g_python_returned) {
		g_python_returned = false;
		return;
	}

#ifdef WITH_PYTHON
	/* Fehlt eine WICHTIGE Textur (default.png/gui_2.png, gesetzt in tex_init),
	   starten wir automatisch den Server-Flow (init.py mit "no_resources"), das
	   die Ressourcen nachlaedt. WICHTIG: nicht sofort, sondern erst nach ein paar
	   gerenderten Frames -- sonst ist der GL/GUI-Zustand noch nicht bereit und
	   main.py zeigt nichts an. So laeuft es im exakt gleichen Kontext wie ein
	   manueller "Server"-Klick. */
	{
		extern bool g_missing_resources;
		extern void cavex_run_python_file(const char* path, const char* arg);
		static int no_res_frames = 0;
		static bool no_res_done = false;
		if(!no_res_done && g_missing_resources) {
			if(++no_res_frames >= 3) {
				no_res_done = true;
				cavex_run_python_file(
					config_read_string(&gstate.config_user,
										"paths.python_file", "init.py"),
					"no_resources");
			}
			return; // waehrend der Wartezeit keine Menue-Eingaben verarbeiten
		}
	}

	/* Manueller "Server"-Klick: der Button-Callback (mainmenu_select) setzt nur
	   server_requested; der eigentliche Python-Aufruf passiert hier in der
	   Update-Phase an der Frame-Grenze -- NICHT mitten im render2D-Frame, sonst
	   uebernimmt Python Video/GX im halbfertigen Frame und gfx_wii_restore laesst
	   den Bildschirm schwarz zurueck. */
	if(server_requested) {
		extern void cavex_run_python_file(const char* path, const char* arg);
		server_requested = false;
		cavex_run_python_file(
			config_read_string(&gstate.config_user, "paths.python_file",
							   "init.py"),
			NULL);
		return;
	}
#endif

	if (server_failed) {
		if (input_pressed(IB_ANY, 0)) {
		sound_play(pcm_click);
		server_failed = false;
		}

	} else if (g_py_error_show) {

		if (input_pressed(IB_ANY, 0)) {
			sound_play(pcm_click);
			g_py_error_show = false;
		}

	}

    // Home-Button beendet das Spiel
    if(input_pressed(IB_HOME, 0))
        gstate.quit = true;
}


static void screen_mainmenu_render2D(struct screen* s, int width, int height) {

	gutil_bg();
	gutil_bg_panorama();

	/* shrink the layout if the viewport is too small */
	int vw, vh;
	gutil_fit_begin(width, height, 320, 420, &vw, &vh);

	int start_y = vh / 3;
	int button_height = 40;
	int button_width  = 300;
	int button_spacing = 20;



	float pointer_x, pointer_y, pointer_angle;
	bool pointer_available = screen_pointer_local(0, width, height,
										 &pointer_x, &pointer_y, &pointer_angle);
	float bx = pointer_x, by = pointer_y;
	gutil_fit_pointer(&bx, &by);
	gutil_button_reset(0, pointer_available, bx, by);
	for(int i = 0; i < MAINMENU_OPTIONS; i++) {
	    int y = start_y + i * (button_height + button_spacing);
		gutil_button((vw - button_width) / 2, y, button_width, button_height,
					 menu_options[i], mainmenu_select, i, 0, i);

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
	if (g_py_error_show) {
		int window_width = 420;
		int wx = vw / 2 - window_width / 2;
		int wy = vh / 2 - 80;

		gutil_window(wx, wy, window_width, 160, "Python Error");

		// lange Meldung in Zeilen zu ~40 Zeichen umbrechen (max 4 Zeilen)
		const int per_line = 40;
		int len = (int)strlen(g_py_error);
		char line[per_line + 1];
		for (int li = 0; li < 4; li++) {
			int off = li * per_line;
			if (off >= len)
				break;
			int n = len - off;
			if (n > per_line)
				n = per_line;
			memcpy(line, g_py_error + off, n);
			line[n] = '\0';
			gutil_text(wx + 15, wy + 35 + li * 22, line, 14, false);
		}

		gutil_text(wx + 15, wy + 135, "Press any button to continue", 14, false);
	}

	gutil_fit_end(width, height);

	gutil_license(width, height);

	int icon_offset = 32;
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_UP, "Change selection");
	icon_offset += gutil_control_icon(icon_offset, IB_GUI_CLICK, "Select option");

	float x, y, a;
	bool avaiable = screen_pointer_local(0, width, height, &x, &y, &a);

	if(avaiable) {
		gfx_bind_texture_virtual(&texture_pointer);
		gutil_texquad_rt_any(x, y, glm_rad(a), 0, 0, 256, 256, 
							 48 * GFX_GUI_SCALE, 48 * GFX_GUI_SCALE);
	}
}

struct screen screen_mainmenu = {
	.reset = screen_mainmenu_reset,
	.update = screen_mainmenu_update,
	.render2D = screen_mainmenu_render2D,
	.render3D = NULL,
	.render_world = true,
};
