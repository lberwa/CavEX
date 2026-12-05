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

#include <string.h>

#include "../platform/thread.h"
#include "../platform/time.h"
#include "net_socket.h"
#include "net_time.h"

#define NTP_PORT 123
#define NTP_PACKET 48
#define NTP_UNIX_OFFSET 2208988800LL /* 1900-01-01 to 1970-01-01 */
#define NTP_WAIT_MS 2000
#define NTP_FRESH_MS (24 * 3600 * 1000) /* ask again once a day */

static const char* const servers[] = {"pool.ntp.org", "time.google.com"};

/* the last answer: unix time then, and the monotonic clock then */
static bool synced;
static int64_t synced_unix;
static ptime_t synced_at;

bool net_time_parse_reply(const uint8_t* reply, size_t len,
						  int64_t* unix_seconds) {
	if(len < NTP_PACKET)
		return false;
	uint8_t mode = reply[0] & 0x07;
	uint8_t stratum = reply[1];
	if(mode != 4 || stratum == 0 || stratum > 15)
		return false; /* no server answer, or "kiss of death" */
	uint32_t seconds = ((uint32_t)reply[40] << 24) | ((uint32_t)reply[41] << 16)
		| ((uint32_t)reply[42] << 8) | (uint32_t)reply[43];
	if(seconds == 0)
		return false;
	/* NTP era 0 ends in 2036; later times wrap around to small values */
	int64_t t = (int64_t)seconds;
	if(t < NTP_UNIX_OFFSET)
		t += 4294967296LL;
	*unix_seconds = t - NTP_UNIX_OFFSET;
	return true;
}

static bool ask(const char* host) {
	int fd = nsock_udp_open(0, false);
	if(fd == NSOCK_INVALID)
		return false;
	uint8_t packet[NTP_PACKET];
	memset(packet, 0, sizeof(packet));
	packet[0] = (4 << 3) | 3; /* version 4, client */
	bool ok = false;
	if(nsock_udp_send_to(fd, host, NTP_PORT, packet, sizeof(packet))) {
		ptime_t start = time_get();
		while(!ok && time_diff_ms(start, time_get()) < NTP_WAIT_MS) {
			uint8_t reply[NTP_PACKET + 16];
			int n = nsock_udp_recv(fd, reply, sizeof(reply), NULL, 0);
			int64_t t;
			if(n > 0 && net_time_parse_reply(reply, (size_t)n, &t)) {
				synced_unix = t;
				synced_at = time_get();
				synced = true;
				ok = true;
			} else if(n <= 0) {
				thread_msleep(20);
			}
		}
	}
	nsock_close(fd);
	return ok;
}

bool net_time_sync(void) {
	if(synced && time_diff_ms(synced_at, time_get()) < NTP_FRESH_MS)
		return true;
	for(size_t i = 0; i < sizeof(servers) / sizeof(servers[0]); i++)
		if(ask(servers[i]))
			return true;
	return false;
}

bool net_time_now(int64_t* unix_seconds) {
	if(!synced)
		return false;
	*unix_seconds = synced_unix + time_diff_ms(synced_at, time_get()) / 1000;
	return true;
}
