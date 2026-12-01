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

#include <stdio.h>
#include <string.h>

#include "net_client.h"
#include "net_host.h"
#include "net_socket.h"
#include "net_world.h"
#include "protocol.h"

#define NET_WORLD_FLAG_FILE "lan_host"

static char world_path[512];
static char world_name[48];
static char lan_error[96];

static void flag_path(char* out, size_t size) {
	snprintf(out, size, "%s/%s", world_path, NET_WORLD_FLAG_FILE);
}

static bool flag_exists(void) {
	if(!world_path[0])
		return false;
	char path[600];
	flag_path(path, sizeof(path));
	FILE* f = fopen(path, "rb");
	if(!f)
		return false;
	fclose(f);
	return true;
}

void net_world_loading(const char* path, const char* name) {
	strncpy(world_path, path ? path : "", sizeof(world_path) - 1);
	world_path[sizeof(world_path) - 1] = 0;
	strncpy(world_name, name && name[0] ? name : "World",
			sizeof(world_name) - 1);
	world_name[sizeof(world_name) - 1] = 0;
}

void net_world_loaded(void) {
	lan_error[0] = 0;
	if(flag_exists() && !net_host_start(PROTO_DEFAULT_PORT, world_name))
		snprintf(lan_error, sizeof(lan_error), "%s", nsock_last_error());
}

const char* net_world_lan_error(void) {
	return lan_error[0] ? lan_error : NULL;
}

void net_world_leave(void) {
	net_host_stop();
	net_client_stop();
}

bool net_world_lan_open(void) {
	return net_host_running();
}

void net_world_set_lan_open(bool open) {
	char path[600];
	flag_path(path, sizeof(path));
	lan_error[0] = 0;
	if(open) {
		if(!net_host_start(PROTO_DEFAULT_PORT, world_name)) {
			snprintf(lan_error, sizeof(lan_error), "%s", nsock_last_error());
			return;
		}
		FILE* f = fopen(path, "wb");
		if(f) {
			fputs("1\n", f);
			fclose(f);
		}
	} else {
		net_host_stop();
		remove(path);
	}
}
