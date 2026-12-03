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

/* cavex_lobby: friends / presence / relay service for CavEX.
 *   cavex_lobby [-p port] [-a admin port] [-d data.json] */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../network/lobby_proto.h"
#include "lobby_server.h"

static volatile sig_atomic_t stop_requested = 0;

static void on_signal(int sig) {
	(void)sig;
	stop_requested = 1;
}

static void usage(const char* program) {
	printf("CavEX lobby service (friends, presence, relay)\n\n");
	printf("Usage: %s [options]\n", program);
	printf("  -p, --port <port>   TCP port (default %d)\n", LOBBY_DEFAULT_PORT);
	printf("  -a, --admin <port>  admin port on 127.0.0.1 for the web site\n");
	printf("                      (default %d, 0 = off)\n", LOBBY_ADMIN_PORT);
	printf("  -d, --data <file>   data file (default lobby.json)\n");
	printf("  -h, --help          show this help\n");
}

int main(int argc, char** argv) {
	struct lobby_config cfg = {
		.port = LOBBY_DEFAULT_PORT,
		.data_file = "lobby.json",
		.quiet = false,
		.admin_port = LOBBY_ADMIN_PORT,
	};

	for(int i = 1; i < argc; i++) {
		const char* a = argv[i];
		if(!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage(argv[0]);
			return 0;
		} else if((!strcmp(a, "-p") || !strcmp(a, "--port")) && i + 1 < argc) {
			int p = atoi(argv[++i]);
			if(p <= 0 || p > 65535) {
				fprintf(stderr, "invalid port '%s'\n", argv[i]);
				return 2;
			}
			cfg.port = (uint16_t)p;
		} else if((!strcmp(a, "-a") || !strcmp(a, "--admin")) && i + 1 < argc) {
			int p = atoi(argv[++i]);
			if(p < 0 || p > 65535 || (p == 0 && strcmp(argv[i], "0"))) {
				fprintf(stderr, "invalid admin port '%s'\n", argv[i]);
				return 2;
			}
			cfg.admin_port = (uint16_t)p;
		} else if((!strcmp(a, "-d") || !strcmp(a, "--data")) && i + 1 < argc) {
			cfg.data_file = argv[++i];
		} else {
			fprintf(stderr, "unknown argument '%s' (see --help)\n", a);
			return 2;
		}
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);
	return lobby_run(&cfg, &stop_requested);
}
