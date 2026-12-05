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

/* Tests of reading SNTP answers. */

/* built only as the test_time program (the Wii build takes every .c file
 * of this directory) */
#ifdef TIME_TESTING

#include <stdio.h>
#include <string.h>

#include "net_time.h"

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                                                       \
	do {                                                                       \
		checks++;                                                              \
		if(!(cond)) {                                                          \
			failures++;                                                        \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
			printf(__VA_ARGS__);                                               \
			printf("\n");                                                      \
		}                                                                      \
	} while(0)

/* a server answer whose transmit time is `ntp_seconds` (since 1900) */
static void make_reply(uint8_t r[48], uint8_t mode, uint8_t stratum,
					   uint32_t ntp_seconds) {
	memset(r, 0, 48);
	r[0] = (uint8_t)((4 << 3) | mode); /* version 4 */
	r[1] = stratum;
	r[40] = (uint8_t)(ntp_seconds >> 24);
	r[41] = (uint8_t)(ntp_seconds >> 16);
	r[42] = (uint8_t)(ntp_seconds >> 8);
	r[43] = (uint8_t)ntp_seconds;
}

int main(void) {
	uint8_t r[48];
	int64_t t = 0;

	/* 2026-12-05 00:00:00 UTC = 1796428800 unix = +2208988800 in NTP */
	make_reply(r, 4, 2, (uint32_t)(1796428800LL + 2208988800LL));
	CHECK(net_time_parse_reply(r, sizeof(r), &t) && t == 1796428800LL,
		  "server answer -> unix time (%lld)", (long long)t);

	make_reply(r, 3, 2, 3900000000u);
	CHECK(!net_time_parse_reply(r, sizeof(r), &t), "a client packet is no answer");

	make_reply(r, 4, 0, 3900000000u);
	CHECK(!net_time_parse_reply(r, sizeof(r), &t),
		  "stratum 0 (kiss of death) is no time");

	make_reply(r, 4, 2, 0);
	CHECK(!net_time_parse_reply(r, sizeof(r), &t), "no transmit time");

	make_reply(r, 4, 2, 3900000000u);
	CHECK(!net_time_parse_reply(r, 47, &t), "too short");

	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}

#endif /* TIME_TESTING */
