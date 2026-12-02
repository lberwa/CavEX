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

#ifndef DEDICATED_H
#define DEDICATED_H

/* Dedicated (headless) server for the PC build:
 *   cavex --server <world>           host an existing world
 *   cavex --server --new <name>      create a new world and host it
 * No window, no graphics, no sound; commands on the console. */

#include <stdbool.h>
#include <stdint.h>

struct cli_options {
	bool help;
	bool server;
	bool new_world;
	const char* world;     /* name or folder of the world */
	const char* seed;      /* --seed for a new world (NULL = random) */
	uint16_t port;         /* --port, 0 = default */
};

/* Parses the command line. Returns false (after printing why) on invalid
 * arguments. Unknown arguments are rejected only when --server/--help is
 * used, so platform launchers that pass extra arguments keep working. */
bool cli_parse(int argc, char** argv, struct cli_options* out);
void cli_print_help(const char* program);

/* Runs the dedicated server until "stop" / Ctrl+C. Call after the config
 * and settings are loaded, instead of initializing graphics/sound/input.
 * Returns the process exit code. */
int dedicated_run(const struct cli_options* opt);

#endif
