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

/* stored setting: no file = off, "2" = friends, anything else = LAN (worlds
 * opened before friends existed contain "1") */
static enum net_visibility flag_read(void) {
	if(!world_path[0])
		return NET_VIS_OFF;
	char path[600];
	flag_path(path, sizeof(path));
	FILE* f = fopen(path, "rb");
	if(!f)
		return NET_VIS_OFF;
	int c = fgetc(f);
	fclose(f);
	return c == '2' ? NET_VIS_FRIENDS : NET_VIS_LAN;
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
	enum net_visibility v = flag_read();
	net_host_set_friends(v == NET_VIS_FRIENDS);
	if(v != NET_VIS_OFF && !net_host_start(PROTO_DEFAULT_PORT, world_name))
		snprintf(lan_error, sizeof(lan_error), "%s", nsock_last_error());
}

enum net_visibility net_world_visibility(void) {
	if(!net_host_running())
		return NET_VIS_OFF;
	return net_host_friends() ? NET_VIS_FRIENDS : NET_VIS_LAN;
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

void net_world_set_visibility(enum net_visibility v) {
	char path[600];
	flag_path(path, sizeof(path));
	lan_error[0] = 0;
	if(v == NET_VIS_OFF) {
		net_host_stop();
		net_host_set_friends(false);
		remove(path);
		return;
	}
	/* switching LAN <-> friends keeps everyone connected; friends who came
	 * in through the relay stay until they leave */
	net_host_set_friends(v == NET_VIS_FRIENDS);
	if(!net_host_running()
	   && !net_host_start(PROTO_DEFAULT_PORT, world_name)) {
		snprintf(lan_error, sizeof(lan_error), "%s", nsock_last_error());
		net_host_set_friends(false);
		return;
	}
	FILE* f = fopen(path, "wb");
	if(f) {
		fputs(v == NET_VIS_FRIENDS ? "2\n" : "1\n", f);
		fclose(f);
	}
}
