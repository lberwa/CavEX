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

#ifndef LOBBY_SERVER_H
#define LOBBY_SERVER_H

/* The lobby service: devices, accounts with players, account friendships,
 * device linking by code, presence, host announcements and the relay
 * between a host and its friends. Single threaded (poll), data persisted
 * as JSON. Devices and relay ends connect with TLS. Accounts, players and
 * friendships are made through the admin port (127.0.0.1 only, plain
 * text), which the web site uses. */

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

#define LOBBY_ADMIN_PORT 25581

struct lobby_config {
	uint16_t port;
	const char* data_file; /* devices, accounts, players, friendships */
	bool quiet;            /* no log output (tests) */
	uint16_t admin_port;   /* JSON line commands on 127.0.0.1, 0 = none */
	/* TLS certificate chain and key (PEM); reloaded when they change */
	const char* cert_file;
	const char* key_file;
};

/* runs until *stop becomes non-zero; returns 0, or 1 if a port cannot be
 * opened */
int lobby_run(const struct lobby_config* cfg, volatile sig_atomic_t* stop);
/* load the certificate files again on the next loop (safe in a signal
 * handler: SIGHUP after a renewal) */
void lobby_reload_certificate(void);

#endif
