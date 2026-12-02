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
#include <stdlib.h>
#include <string.h>

#include "device_id.h"
#include "time.h"

#ifdef PLATFORM_WII
#include <network.h>

bool platform_mac_address(uint8_t mac[6]) {
	u8 m[6];
	if(net_get_mac_address(m) < 0)
		return false;
	memcpy(mac, m, 6);
	return true;
}
#endif

#ifdef PLATFORM_PC
#ifdef __linux__
#include <dirent.h>
#include <limits.h>
#include <unistd.h>

/* a network card that is part of the machine: real hardware (has a device
 * link), not on USB (adapters get unplugged), globally administered MAC */
static bool linux_read_mac(const char* iface, uint8_t mac[6]) {
	char path[300], real[PATH_MAX];
	snprintf(path, sizeof(path), "/sys/class/net/%s/device", iface);
	/* the link itself is relative ("../../../1-1.3:1.0"); only the resolved
	 * path shows the bus, e.g. /sys/devices/pci0000:00/.../usb1/1-1/... */
	if(!realpath(path, real))
		return false; /* no device: virtual (docker, bridge, loopback, ...) */
	if(strstr(real, "/usb"))
		return false;

	snprintf(path, sizeof(path), "/sys/class/net/%s/address", iface);
	FILE* f = fopen(path, "r");
	if(!f)
		return false;
	unsigned int b[6];
	int got = fscanf(f, "%x:%x:%x:%x:%x:%x", b, b + 1, b + 2, b + 3, b + 4,
					 b + 5);
	fclose(f);
	if(got != 6)
		return false;
	bool zero = true;
	for(int i = 0; i < 6; i++) {
		mac[i] = (uint8_t)b[i];
		zero &= mac[i] == 0;
	}
	return !zero && !(mac[0] & 0x02); /* not locally administered */
}

bool platform_mac_address(uint8_t mac[6]) {
	DIR* d = opendir("/sys/class/net");
	if(!d)
		return false;
	/* lowest interface name wins -> the same card every time */
	char best[256] = "";
	uint8_t best_mac[6];
	struct dirent* e;
	while((e = readdir(d))) {
		if(e->d_name[0] == '.')
			continue;
		uint8_t m[6];
		if(linux_read_mac(e->d_name, m)
		   && (!best[0] || strcmp(e->d_name, best) < 0)) {
			snprintf(best, sizeof(best), "%s", e->d_name);
			memcpy(best_mac, m, 6);
		}
	}
	closedir(d);
	if(!best[0])
		return false;
	memcpy(mac, best_mac, 6);
	return true;
}
#else
/* other desktop systems: no MAC lookup (a random id is stored instead) */
bool platform_mac_address(uint8_t mac[6]) {
	(void)mac;
	return false;
}
#endif
#endif /* PLATFORM_PC */

void platform_random_bytes(uint8_t* out, size_t len) {
	size_t got = 0;
#if defined(PLATFORM_PC) && !defined(_WIN32)
	FILE* f = fopen("/dev/urandom", "rb");
	if(f) {
		got = fread(out, 1, len, f);
		fclose(f);
	}
#endif
	if(got == len)
		return;

	/* fallback: mix the timer and addresses into a xorshift state */
	ptime_t now = time_get();
	uint64_t s = 0x9E3779B97F4A7C15ull ^ (uint64_t)(uintptr_t)&now
		^ ((uint64_t)(uintptr_t)out << 17);
	const uint8_t* np = (const uint8_t*)&now;
	for(size_t i = 0; i < sizeof(now); i++)
		s = s * 1099511628211ull ^ np[i];
	for(size_t i = got; i < len; i++) {
		s ^= s << 13;
		s ^= s >> 7;
		s ^= s << 17;
		out[i] = (uint8_t)(s >> 24) ^ (uint8_t)rand();
	}
}
