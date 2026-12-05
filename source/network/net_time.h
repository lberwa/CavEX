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

#ifndef NET_TIME_H
#define NET_TIME_H

/* The current time from the internet (SNTP), for checking TLS certificate
 * dates: the Wii's clock keeps local time without a time zone and is often
 * not set at all. Blocking - call it from a network thread. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ask the time servers (a few seconds at most); true if one answered.
 * Does nothing if the time is fresh (asked within the last day). */
bool net_time_sync(void);

/* seconds since 1970 (UTC) from the last answer plus the time since; false
 * if no time server answered yet */
bool net_time_now(int64_t* unix_seconds);

/* an SNTP server answer (48 bytes) -> its transmit time in seconds since
 * 1970; false if it is no valid server answer */
bool net_time_parse_reply(const uint8_t* reply, size_t len,
						  int64_t* unix_seconds);

#endif
