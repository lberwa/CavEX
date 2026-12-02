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

#ifndef DEVICE_ID_H
#define DEVICE_ID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* MAC address of this console / PC (Wii: the built-in network adapter; PC:
 * the first built-in, non-USB, globally administered network card). False
 * if none is available (e.g. Wii network not initialized yet). */
bool platform_mac_address(uint8_t mac[6]);

/* fills out with random bytes (as good as the platform allows) */
void platform_random_bytes(uint8_t* out, size_t len);

#endif
