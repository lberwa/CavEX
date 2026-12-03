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

#ifndef IDENTITY_H
#define IDENTITY_H

/* Identity of this console for multiplayer:
 * - console id: 16 hex digits, derived from the MAC address (same id again
 *   after a reinstall), stored in the config once known. Not secret.
 * - secret: 32 random hex digits generated on first use, stored in the
 *   config; proves to the lobby service that this console owns its id.
 * - tag: first 4 characters of the id, shown next to names ("Lew #3F2A"). */

#include <stddef.h>

#define IDENTITY_ID_LEN 16
#define IDENTITY_SECRET_LEN 32

/* call when the network is up (the Wii needs it for the MAC address);
 * cheap after the first call */
const char* identity_console_id(void);
const char* identity_secret(void);
/* "3F2A" */
void identity_tag(char out[5]);
/* world save key of local slot index: "p_<player id>", "" if the slot has
 * no player */
void identity_player_key(int index, char* out, size_t size);
/* CAVEX_PROFILE environment variable (sanitized) or NULL. A profile is a
 * second identity on the same machine: own id, own secret, name suffix. */
const char* identity_profile(void);
/* multiplayer name of player 0 (settings name, "-profile" appended), max 16 */
void identity_player_name(char* out, size_t size);
/* account player id picked for local slot index, NULL for a guest */
const char* identity_local_profile(int index);
/* name of local slot index: the picked account player's name, or for a
 * guest the settings name ("Name", "Name_2", ...) */
void identity_local_name(int index, char* out, size_t size);

#endif
