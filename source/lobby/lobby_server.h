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

/* The lobby service: accounts, name search, friend requests, presence, host
 * announcements and the relay between a host and its friends. Single
 * threaded (poll), data persisted as JSON. */

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

struct lobby_config {
	uint16_t port;
	const char* data_file; /* accounts, friendships, pending requests */
	bool quiet;            /* no log output (tests) */
};

/* runs until *stop becomes non-zero; returns 0, or 1 if the port cannot be
 * opened */
int lobby_run(const struct lobby_config* cfg, volatile sig_atomic_t* stop);

#endif
