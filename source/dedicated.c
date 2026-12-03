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

#ifdef PLATFORM_PC

#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#endif

#include "block/blocks.h"
#include "config.h"
#include "dedicated.h"
#include "game/game_state.h"
#include "game/gui/screen.h"
#include "item/items.h"
#include "item/recipe.h"
#include "network/client_interface.h"
#include "network/level_archive.h"
#include "network/identity.h"
#include "network/lobby_client.h"
#include "network/net_host.h"
#include "network/protocol.h"
#include "network/server_interface.h"
#include "network/server_local.h"
#include "network/server_out.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "version.h"

/* ------------------------------------------------------------ command line */

void cli_print_help(const char* program) {
	printf(GAME_NAME " Alpha %i.%i.%i_f%i\n\n", VERSION_MAJOR, VERSION_MINOR,
		   VERSION_PATCH, VERSION_FORK);
	printf("Usage:\n");
	printf("  %s                          start the game\n", program);
	printf("  %s -s, --server <world>     host an existing world without "
		   "graphics\n", program);
	printf("  %s -s -n, --new <name>      create a new world and host it\n",
		   program);
	printf("  %s -h, --help               show this help\n\n", program);
	printf("Server options:\n");
	printf("  -p, --port <port>   TCP port (default %d)\n", PROTO_DEFAULT_PORT);
	printf("  --seed <seed>       seed for a new world (number or text)\n\n");
	printf("<world> is the world's name or its folder in paths.worlds.\n");
	printf("Console commands while running: help, list, friends, accounts, "
		   "link, use <player|none>, stop\n");
}

bool cli_parse(int argc, char** argv, struct cli_options* out) {
	memset(out, 0, sizeof(*out));
	const char* program = argc > 0 ? argv[0] : "cavex";

	/* strict checking only if one of our options is present anywhere */
	bool ours = false;
	for(int i = 1; i < argc; i++)
		ours |= !strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")
			|| !strcmp(argv[i], "-s") || !strcmp(argv[i], "--server")
			|| !strcmp(argv[i], "-n") || !strcmp(argv[i], "--new");

	for(int i = 1; i < argc; i++) {
		const char* a = argv[i];
		if(!strcmp(a, "-h") || !strcmp(a, "--help")) {
			out->help = true;
		} else if(!strcmp(a, "-s") || !strcmp(a, "--server")) {
			out->server = true;
		} else if(!strcmp(a, "-n") || !strcmp(a, "--new")) {
			out->new_world = true;
		} else if(!strcmp(a, "-p") || !strcmp(a, "--port")) {
			if(i + 1 >= argc) {
				fprintf(stderr, "%s: %s needs a port number\n", program, a);
				return false;
			}
			int p = atoi(argv[++i]);
			if(p <= 0 || p > 65535) {
				fprintf(stderr, "%s: invalid port '%s'\n", program, argv[i]);
				return false;
			}
			out->port = (uint16_t)p;
		} else if(!strcmp(a, "--seed")) {
			if(i + 1 >= argc) {
				fprintf(stderr, "%s: --seed needs a value\n", program);
				return false;
			}
			out->seed = argv[++i];
		} else if(a[0] != '-' && !out->world) {
			out->world = a;
		} else if(ours) {
			fprintf(stderr, "%s: unknown argument '%s' (see --help)\n",
					program, a);
			return false;
		}
	}

	if(out->help)
		return true;
	if(out->new_world && !out->server)
		out->server = true; /* "-n <name>" alone also means: host it */
	if(out->server && (!out->world || !out->world[0])) {
		fprintf(stderr, "%s: --server needs a world name (see --help)\n",
				program);
		return false;
	}
	return true;
}

/* ------------------------------------------------------------ world lookup */

/* existing world by folder name or level name -> its folder path */
static bool find_world(const char* wanted, char* path, size_t path_size,
					   char* name, size_t name_size) {
	const char* worlds
		= config_read_string(&gstate.config_user, "paths.worlds", "saves");
	DIR* d = opendir(worlds);
	if(!d)
		return false;

	bool found = false;
	struct dirent* entry;
	while(!found && (entry = readdir(d))) {
		if(entry->d_name[0] == '.')
			continue;
		char candidate[512];
		struct stat st;
		snprintf(candidate, sizeof(candidate), "%s/%s", worlds, entry->d_name);
		if(stat(candidate, &st) != 0 || !S_ISDIR(st.st_mode))
			continue;

		string_t s;
		string_init_set_str(s, candidate);
		struct level_archive la;
		if(level_archive_create(&la, s)) {
			char level_name[64] = "";
			level_archive_read(&la, LEVEL_NAME, level_name, sizeof(level_name));
			level_archive_destroy(&la);
			if(!strcmp(entry->d_name, wanted) || !strcmp(level_name, wanted)) {
				snprintf(path, path_size, "%s", candidate);
				snprintf(name, name_size, "%s",
						 level_name[0] ? level_name : entry->d_name);
				found = true;
			}
		}
		string_clear(s);
	}
	closedir(d);
	return found;
}

/* ---------------------------------------------------------------- console */

static volatile sig_atomic_t stop_requested = 0;
/* 'link' was typed: print the code once it arrives */
static bool link_code_wanted = false;

static void on_signal(int sig) {
	(void)sig;
	stop_requested = 1;
}

static void console_command(char* line) {
	line[strcspn(line, "\r\n")] = 0;
	char* cmd = line;
	while(*cmd == ' ' || *cmd == '\t')
		cmd++;
	if(!*cmd)
		return;

	if(!strcmp(cmd, "stop") || !strcmp(cmd, "quit") || !strcmp(cmd, "exit")) {
		stop_requested = 1;
	} else if(!strcmp(cmd, "list")) {
		struct net_host_stats st;
		net_host_get_stats(&st);
		printf("%d player(s): %s\n", server_stats.player_count,
			   server_stats.player_count ? server_stats.player_list : "-");
		printf("connections: %d, server %.1f TPS\n", st.connections,
			   server_stats.tps);
	} else if(!strcmp(cmd, "friends")) {
		printf("lobby: %s\n", lobby_client_status());
		if(!identity_local_profile(0)) {
			printf("  the server has no host player; pick an account player "
				   "with 'use <player>' (see: accounts)\n");
		} else {
			const struct lobby_list* fl = lobby_client_friends();
			for(int i = 0; i < fl->count; i++)
				printf("  %-16s (%s) %s\n", fl->entries[i].name,
					   fl->entries[i].account,
					   fl->entries[i].online ? "online" : "offline");
			if(!fl->count)
				printf("  no friends yet; friendships are made on the web "
					   "site\n");
		}
	} else if(!strcmp(cmd, "accounts")) {
		const struct lobby_accounts* acc = lobby_client_accounts();
		for(int a = 0; a < acc->count; a++) {
			printf("  account %s:", acc->entries[a].name);
			for(int p = 0; p < acc->entries[a].player_count; p++)
				printf(" %s", acc->entries[a].players[p].name);
			printf("\n");
		}
		if(!acc->count)
			printf("  no account linked (use: link)\n");
		printf("  hosting as: %s\n", identity_local_profile(0)
										 ? gstate.settings.profile_name[0]
										 : "nobody (LAN only)");
	} else if(!strcmp(cmd, "link")) {
		if(lobby_client_state() != LOBBYC_ONLINE)
			printf("not connected to the lobby: %s\n", lobby_client_status());
		else {
			lobby_client_link_start();
			printf("asking for a link code ...\n");
			link_code_wanted = true;
		}
	} else if(!strncmp(cmd, "use ", 4)) {
		const char* who = cmd + 4;
		const struct lobby_accounts* acc = lobby_client_accounts();
		bool found = false;
		for(int a = 0; a < acc->count && !found; a++) {
			for(int p = 0; p < acc->entries[a].player_count && !found; p++) {
				const struct lobby_profile* pr = &acc->entries[a].players[p];
				if(!strcasecmp(who, pr->name)) {
					snprintf(gstate.settings.profile_id[0],
							 sizeof(gstate.settings.profile_id[0]), "%s",
							 pr->id);
					snprintf(gstate.settings.profile_name[0],
							 sizeof(gstate.settings.profile_name[0]), "%s",
							 pr->name);
					found = true;
				}
			}
		}
		/* no host player: the world is in the LAN only */
		if(!strcasecmp(who, "none")) {
			gstate.settings.profile_id[0][0] = 0;
			gstate.settings.profile_name[0][0] = 0;
			found = true;
		}
		if(found) {
			config_save_settings(&gstate.config_user);
			printf("hosting as %s\n", gstate.settings.profile_id[0][0]
										  ? gstate.settings.profile_name[0]
										  : "nobody (LAN only)");
		} else {
			printf("no player '%s' in the linked accounts (see: accounts)\n",
				   who);
		}
	} else if(!strcmp(cmd, "help")) {
		printf("commands: list, friends, accounts, link, use <player|none>, "
			   "stop\n");
	} else {
		printf("unknown command '%s' (try: help)\n", cmd);
	}
	fflush(stdout);
}

/* read console input without blocking the shutdown check */
static void console_poll(int timeout_ms) {
#ifndef _WIN32
	struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
	if(poll(&p, 1, timeout_ms) > 0 && (p.revents & POLLIN)) {
		char line[256];
		if(fgets(line, sizeof(line), stdin))
			console_command(line);
		else
			thread_msleep((size_t)timeout_ms); /* stdin closed (service) */
	}
#else
	/* no non-blocking console on Windows here: Ctrl+C stops the server */
	thread_msleep((size_t)timeout_ms);
#endif
}

/* ------------------------------------------------------------------ server */

int dedicated_run(const struct cli_options* opt) {
	printf(GAME_NAME " dedicated server %i.%i.%i_f%i\n", VERSION_MAJOR,
		   VERSION_MINOR, VERSION_PATCH, VERSION_FORK);
	fflush(stdout);

	blocks_init();
	items_init();
	recipe_init();

	clin_init(); /* chunk transfer pool used by the server's chunk loader */
	svin_init();
	svout_set_local(false);
	server_local_set_headless(true);

	static struct server_local server;
	server_local_create(&server);
	svin_rpc_send(&(struct server_rpc) {
		.type = SRPC_SERVER_CONFIG,
		.payload.server_config.chunk_build_per_tick
			= gstate.settings.chunk_build_per_tick,
		.payload.server_config.chunk_build_budget_ms
			= gstate.settings.chunk_build_budget_ms,
	});

	char path[512], name[64];
	if(opt->new_world) {
		if(!world_new_on_disk(opt->world, opt->seed ? opt->seed : "", path,
							  sizeof(path))) {
			fprintf(stderr, "cannot create world '%s'\n", opt->world);
			return 1;
		}
		snprintf(name, sizeof(name), "%s", opt->world);
		printf("created new world '%s' in %s\n", name, path);
	} else if(!find_world(opt->world, path, sizeof(path), name,
						  sizeof(name))) {
		fprintf(stderr,
				"world '%s' not found in '%s' (use --new to create it)\n",
				opt->world,
				config_read_string(&gstate.config_user, "paths.worlds",
								   "saves"));
		return 1;
	}

	struct server_rpc load = {0};
	load.type = SRPC_LOAD_WORLD;
	load.player_id = 0;
	load.payload.load_world.num_players = 1;
	load.payload.load_world.find_spawn = opt->new_world;
	/* the server plays no player of its own: no save keys */
	string_init_set_str(load.payload.load_world.name, path);
	svin_rpc_send(&load);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	printf("loading '%s' ...\n", name);
	fflush(stdout);
	ptime_t start = time_get();
	unsigned long last_built = (unsigned long)-1;
	while(!server_stats.world_ready && !stop_requested) {
		if(server_stats.gen.built != last_built
		   && time_diff_ms(start, time_get()) > 1000) {
			last_built = server_stats.gen.built;
			printf("  %lu chunks ready\n", last_built);
			fflush(stdout);
		}
		thread_msleep(100);
	}

	uint16_t port = opt->port ? opt->port : PROTO_DEFAULT_PORT;
	if(!stop_requested) {
		/* friends may join through the lobby; who is a friend is decided
		 * with the console commands accept / decline */
		net_host_set_friends(true);
		gstate.num_players = 1; /* one "local player": the account it hosts as */
		if(!net_host_start(port, name)) {
			fprintf(stderr, "cannot listen on port %u\n", port);
			stop_requested = 1;
		} else {
			printf("world '%s' ready, listening on port %u "
				   "(type 'help' for commands)\n",
				   name, port);
		}
		fflush(stdout);
	}

	/* online friends: the lobby connection runs while the world is open */
	gstate.network = true;
	enum lobby_client_state last_lobby = LOBBYC_OFF;
	while(!stop_requested) {
		lobby_client_update();
		enum lobby_client_state ls = lobby_client_state();
		if(ls != last_lobby && ls != LOBBYC_CONNECTING) {
			printf("lobby: %s\n", lobby_client_status());
			if(ls == LOBBYC_ONLINE && !identity_local_profile(0))
				printf("lobby: no host player - friends cannot see this "
					   "world (see: accounts, link, use)\n");
			fflush(stdout);
		}
		last_lobby = ls;
		int seconds;
		const char* code = lobby_client_link_code(&seconds);
		if(link_code_wanted && code[0]) {
			link_code_wanted = false;
			printf("link code: %s  (enter it at %s within %d minutes)\n", code,
				   LOBBY_DEFAULT_HOST, seconds / 60);
			fflush(stdout);
		}
		char notice[96];
		if(lobby_client_take_notice(notice, sizeof(notice))) {
			printf("lobby: %s\n", notice);
			fflush(stdout);
		}
		console_poll(100);
	}
	lobby_client_shutdown();

	printf("stopping: saving players and world ...\n");
	fflush(stdout);
	net_host_stop(); /* remote players are saved when they leave */
	svin_rpc_send(&(struct server_rpc) {.type = SRPC_UNLOAD_WORLD});
	start = time_get();
	while(server.world_initialized && time_diff_ms(start, time_get()) < 30000)
		thread_msleep(50);
	printf("bye\n");
	return 0;
}

#else
/* PC only (the Wii build has no dedicated server) */
typedef int dedicated_unused;
#endif /* PLATFORM_PC */
