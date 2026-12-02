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

#ifndef LOBBY_SHA256_H
#define LOBBY_SHA256_H

/* Minimal SHA-256 (FIPS 180-4) for hashing the consoles' secrets in the
 * lobby data file. */

#include <stddef.h>
#include <stdint.h>

void sha256(const void* data, size_t len, uint8_t out[32]);
/* 64 lowercase hex digits + terminator */
void sha256_hex(const void* data, size_t len, char out[65]);

#endif
