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

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../config.h"
#include "../game/game_state.h"
#include "../platform/device_id.h"
#include "identity.h"

#define ID_KEY "settings.console_id"
#define SECRET_KEY "settings.console_secret"

static char console_id[IDENTITY_ID_LEN + 1];
static char secret[IDENTITY_SECRET_LEN + 1];

static void hex_encode(const uint8_t* in, size_t len, char* out) {
	static const char digits[] = "0123456789abcdef";
	for(size_t i = 0; i < len; i++) {
		out[i * 2] = digits[in[i] >> 4];
		out[i * 2 + 1] = digits[in[i] & 0x0F];
	}
	out[len * 2] = 0;
}

static bool valid_hex(const char* s, size_t len) {
	if(!s || strlen(s) != len)
		return false;
	for(size_t i = 0; i < len; i++)
		if(!isxdigit((unsigned char)s[i]))
			return false;
	return true;
}

static const char* config_value(const char* key) {
	if(!gstate.config_user.root)
		return NULL;
	JSON_Object* root = json_object(gstate.config_user.root);
	return json_object_dotget_string(root, key);
}

static void config_store(const char* key, const char* value) {
	if(!gstate.config_user.root || !gstate.config_user.filename[0])
		return;
	JSON_Object* root = json_object(gstate.config_user.root);
	json_object_dotset_string(root, key, value);
	json_serialize_to_file_pretty(gstate.config_user.root,
								  gstate.config_user.filename);
}

/* FNV-1a 64 of a fixed prefix + the MAC address */
static uint64_t id_from_mac(const uint8_t mac[6]) {
	uint64_t h = 1469598103934665603ull;
	const char* prefix = "cavex-console:";
	for(const char* c = prefix; *c; c++)
		h = (h ^ (uint8_t)*c) * 1099511628211ull;
	for(int i = 0; i < 6; i++)
		h = (h ^ mac[i]) * 1099511628211ull;
	return h;
}

const char* identity_console_id(void) {
	if(console_id[0])
		return console_id;

	const char* stored = config_value(ID_KEY);
	if(valid_hex(stored, IDENTITY_ID_LEN)) {
		snprintf(console_id, sizeof(console_id), "%s", stored);
		return console_id;
	}

	uint8_t raw[8];
	uint8_t mac[6];
	if(platform_mac_address(mac)) {
		uint64_t h = id_from_mac(mac);
		for(int i = 0; i < 8; i++)
			raw[i] = (uint8_t)(h >> (56 - 8 * i));
	} else if(!gstate.network) {
		/* Wii: the network (and with it the MAC) is not up yet -> answer
		 * with a provisional id, but do not keep it; ask again later */
		static char provisional[IDENTITY_ID_LEN + 1];
		if(!provisional[0]) {
			platform_random_bytes(raw, sizeof(raw));
			hex_encode(raw, sizeof(raw), provisional);
		}
		return provisional;
	} else {
		/* no MAC on this system: random id, kept in the config from now on */
		platform_random_bytes(raw, sizeof(raw));
	}
	hex_encode(raw, sizeof(raw), console_id);
	config_store(ID_KEY, console_id);
	return console_id;
}

const char* identity_secret(void) {
	if(secret[0])
		return secret;

	const char* stored = config_value(SECRET_KEY);
	if(valid_hex(stored, IDENTITY_SECRET_LEN)) {
		snprintf(secret, sizeof(secret), "%s", stored);
		return secret;
	}

	uint8_t raw[IDENTITY_SECRET_LEN / 2];
	platform_random_bytes(raw, sizeof(raw));
	hex_encode(raw, sizeof(raw), secret);
	config_store(SECRET_KEY, secret);
	return secret;
}

void identity_tag(char out[5]) {
	const char* id = identity_console_id();
	for(int i = 0; i < 4; i++)
		out[i] = (char)toupper((unsigned char)id[i]);
	out[4] = 0;
}

void identity_player_key(int index, char* out, size_t size) {
	if(index <= 0)
		snprintf(out, size, "%s", identity_console_id());
	else
		snprintf(out, size, "%s_%d", identity_console_id(), index + 1);
}
