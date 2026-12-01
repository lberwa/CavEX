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

#ifndef NET_WORLD_H
#define NET_WORLD_H

/* Per-world LAN hosting: the "Open to LAN" flag lives as a small file in the
 * world folder, hosting starts automatically when such a world is loaded. */

#include <stdbool.h>

/* remember the world that is being loaded (path = world folder) */
void net_world_loading(const char* path, const char* name);
/* after SRPC_LOAD_WORLD was sent: start hosting if the world is open */
void net_world_loaded(void);
/* before leaving the world: stop hosting / disconnect from a remote host */
void net_world_leave(void);

bool net_world_lan_open(void);
/* why hosting could not start (NULL = no error) */
const char* net_world_lan_error(void);
/* toggle in game settings: starts/stops hosting and stores the flag */
void net_world_set_lan_open(bool open);

#endif
