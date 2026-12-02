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

#ifndef SERVER_OUT_H
#define SERVER_OUT_H

/* Server -> client message routing. Every server-side send goes through
 * here instead of clin_rpc_send(): depending on the message type it is
 * delivered to the local client (split-screen players, slots 0..3), to the
 * connection of a remote player, or to everyone. */

#include <stdbool.h>
#include <stdint.h>

#include "client_interface.h"

/* net id used for messages addressed to every player */
#define SVOUT_BROADCAST 0xFFFFu
/* slots below this belong to the local client */
#define SVOUT_LOCAL_SLOTS 4

enum svout_route {
	SVOUT_ROUTE_PLAYER, /* only the client owning call->player_id */
	SVOUT_ROUTE_ALL,    /* every client */
	SVOUT_ROUTE_LOCAL,  /* local client only (chunk stream of the host) */
};

enum svout_route svout_route_of(const struct client_rpc* call);

/* Remote delivery (installed by the network host while hosting). target is a
 * server slot or SVOUT_BROADCAST. Must copy everything it keeps; returns
 * false if the message could not be queued (only possible with !block). */
typedef bool (*svout_remote_fn)(uint16_t target, const struct client_rpc* call,
								bool block);
void svout_set_remote(svout_remote_fn fn);

/* Optional per-connection fan-out for broadcasts (installed by the server):
 * returns true if it delivered the message to the interested remote
 * connections itself, false to fall back to a plain broadcast. */
typedef bool (*svout_fanout_fn)(const struct client_rpc* call, bool block);
void svout_set_fanout(svout_fanout_fn fn);

/* Dedicated server: there is no local client, nothing may go into the
 * local client inbox (it would fill up and block the server). Chunk
 * transfer blocks of the local stream are returned to the pool instead. */
void svout_set_local(bool enabled);

void svout_rpc_send(struct client_rpc* call);
/* never blocks; false if nothing could be delivered */
bool svout_rpc_try_send(struct client_rpc* call);

#endif
