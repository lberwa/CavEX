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

#ifndef PROTOCOL_H
#define PROTOCOL_H

/* CavEX network protocol (TCP).
 *
 * Frame:   u32 length | u8 type | payload[length - 1]     (big-endian)
 * Session: client -> HELLO, server -> WELCOME or REJECT, then RPC frames in
 *          both directions plus PING/PONG keep-alive and BYE on disconnect.
 *
 * Player ids on the wire are 16-bit server ids (net_player_id). The client
 * maps them to its local split-screen slots. */

#include <stdbool.h>
#include <stdint.h>

#include "client_interface.h"
#include "server_interface.h"
#include "wire.h"

#define PROTO_MAGIC 0x43415658u /* "CAVX" */
/* 2: console id in HELLO and in the LAN announcement */
#define PROTO_VERSION 2
#define PROTO_DEFAULT_PORT 25566
/* upper bound for a single frame (a compressed chunk is far below this) */
#define PROTO_MAX_FRAME (512u * 1024u)
#define PROTO_FRAME_HEADER 5
#define PROTO_MAX_LOCAL_PLAYERS 4
#define PROTO_NAME_LEN 16
/* raw chunk transfer block: ids (n) + metadata, sky, torch (n / 2 each) */
#define PROTO_CHUNK_MAX_RAW (16 * 128 * 16 * 5 / 2)

enum proto_msg {
	PMSG_HELLO = 1,
	PMSG_WELCOME = 2,
	PMSG_REJECT = 3,
	PMSG_PING = 4,
	PMSG_PONG = 5,
	PMSG_BYE = 6,
	PMSG_SERVER_RPC = 16, /* client -> server */
	PMSG_CLIENT_RPC = 17, /* server -> client */
};

enum proto_reject_reason {
	PREJECT_VERSION = 1,
	PREJECT_FULL = 2,
	PREJECT_BAD_HELLO = 3,
	PREJECT_DENIED = 4,
};

struct proto_hello {
	uint16_t version;
	char game_version[32];
	uint8_t num_local;
	char names[PROTO_MAX_LOCAL_PLAYERS][PROTO_NAME_LEN + 1];
	char console_id[17]; /* identity of the console (save file key) */
	/* player id per local player (local or account), "" if the slot has
	 * none (save file key "p_<id>");
	 * trailing field, older hosts simply do not read it */
	char profile_ids[PROTO_MAX_LOCAL_PLAYERS][17];
};

struct proto_welcome {
	uint8_t num_local;
	uint16_t net_ids[PROTO_MAX_LOCAL_PLAYERS];
};

struct proto_reject {
	uint8_t reason; /* enum proto_reject_reason */
	char message[64];
};

enum proto_result {
	PROTO_OK,
	PROTO_ERROR, /* malformed data -> drop the connection */
	PROTO_RETRY, /* valid, but a resource (chunk buffer) is not free yet */
};

/* Frame helpers: begin reserves the header, end patches the length. */
size_t proto_frame_begin(struct wire_buf* b, enum proto_msg type);
void proto_frame_end(struct wire_buf* b, size_t frame_start);

/* Parses the header of the next complete frame in data. Returns 1 if a full
 * frame is available (type, payload, total size filled in), 0 if more data
 * is needed, -1 if the frame is invalid (too large / empty). */
int proto_frame_peek(const uint8_t* data, size_t len, uint8_t* type,
					 const uint8_t** payload, size_t* payload_len,
					 size_t* frame_len);

void proto_write_hello(struct wire_buf* b, const struct proto_hello* h);
bool proto_read_hello(struct wire_reader* r, struct proto_hello* h);
void proto_write_welcome(struct wire_buf* b, const struct proto_welcome* w);
bool proto_read_welcome(struct wire_reader* r, struct proto_welcome* w);
void proto_write_reject(struct wire_buf* b, const struct proto_reject* j);
bool proto_read_reject(struct wire_reader* r, struct proto_reject* j);

/* RPC payloads (without frame header). net_player_id replaces the in-process
 * player_id on the wire. */
bool proto_write_server_rpc(struct wire_buf* b, const struct server_rpc* call,
							uint16_t net_player_id);
/* load_world.name is initialized (string_init) on success; the receiver owns
 * it, exactly like an in-process SRPC_LOAD_WORLD. */
enum proto_result proto_read_server_rpc(struct wire_reader* r,
										struct server_rpc* call,
										uint16_t* net_player_id);

bool proto_write_client_rpc(struct wire_buf* b, const struct client_rpc* call,
							uint16_t net_player_id);
/* CRPC_CHUNK needs a transfer buffer of PROTO_CHUNK_MAX_RAW bytes: alloc()
 * may return NULL (pool empty) -> PROTO_RETRY, the frame must be kept and
 * decoded again later. release() gives a buffer back on decode errors. */
enum proto_result proto_read_client_rpc(struct wire_reader* r,
										struct client_rpc* call,
										uint16_t* net_player_id,
										uint8_t* (*alloc)(void),
										void (*release)(uint8_t*));

#endif
