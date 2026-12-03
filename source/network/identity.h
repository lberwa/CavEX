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

#include <stdbool.h>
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
/* id of the player (local or account) picked for local slot index, NULL if
 * the slot has none */
const char* identity_local_profile(int index);
/* the slot plays as an account player (only those play online) */
bool identity_local_is_account(int index);
/* first of the first `slots` slots that is no account player, -1 if all
 * are (online play needs all) */
int identity_first_local_slot(int slots);
/* name of the player of local slot index ("PlayerN" if it has none) */
void identity_local_name(int index, char* out, size_t size);

#endif
