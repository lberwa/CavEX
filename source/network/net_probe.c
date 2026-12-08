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

/* Network diagnostics (PC only):
 *   net_probe             listen for LAN announcements for 5 seconds
 *   net_probe <host> [p]  join as a client, print what the host sends until
 *                         the world is loaded, then idle 3 s and leave */

#ifdef PROTO_TESTING

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "net_conn.h"
#include "net_lan.h"
#include "net_socket.h"
#include "protocol.h"

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static uint8_t* probe_alloc(void) {
	return malloc(PROTO_CHUNK_MAX_RAW);
}

static void probe_release(uint8_t* b) {
	free(b);
}

static int listen_lan(void) {
	if(!net_lan_browse_start()) {
		printf("cannot open UDP port %d\n", NET_LAN_PORT);
		return 1;
	}
	printf("listening for LAN worlds on UDP %d ...\n", NET_LAN_PORT);
	uint32_t start = now_ms();
	size_t last = (size_t)-1;
	while(now_ms() - start < 5000) {
		struct net_lan_world w[NET_LAN_MAX_WORLDS];
		size_t n = net_lan_browse_poll(w, now_ms());
		if(n != last) {
			for(size_t i = 0; i < n; i++)
				printf("  %s:%u  '%s'  players=%u  proto=%u\n", w[i].address,
					   w[i].port, w[i].name, w[i].players, w[i].version);
			last = n;
		}
		usleep(100 * 1000);
	}
	net_lan_browse_stop();
	return 0;
}

int main(int argc, char** argv) {
	if(argc < 2)
		return listen_lan();

	/* --walk: after loading, walk east for 10 s (tests chunk streaming)
	 * --goto X Y Z: after loading, fly there and report the chunks around it
	 * for 20 s */
	bool walk = argc > 3 && !strcmp(argv[3], "--walk");
	bool go = argc > 6 && !strcmp(argv[3], "--goto");
	float gx = go ? (float)atof(argv[4]) : 0, gy = go ? (float)atof(argv[5]) : 0,
		  gz = go ? (float)atof(argv[6]) : 0;
	/* chunks received around the target (7x7, index x+3 + (z+3)*7) */
	bool near_got[49] = {false};
	uint16_t port = argc > 2 ? (uint16_t)atoi(argv[2]) : PROTO_DEFAULT_PORT;
	int fd = nsock_connect(argv[1], port);
	if(fd < 0) {
		printf("cannot connect to %s:%u\n", argv[1], port);
		return 1;
	}

	struct net_conn c;
	net_conn_init(&c, fd, now_ms());
	struct proto_hello h;
	memset(&h, 0, sizeof(h));
	h.version = PROTO_VERSION;
	strcpy(h.game_version, "net_probe");
	h.num_local = 1;
	strcpy(h.names[0], "probe");
	strcpy(h.console_id, "0123456789abcdef");
	size_t f = net_conn_begin(&c, PMSG_HELLO);
	proto_write_hello(&c.out, &h);
	net_conn_end(&c, f);

	int counts[64] = {0};
	uint16_t my_slot = 0;
	float px = 0, py = 0, pz = 0;
	uint32_t last_step = 0;
	int chunks_at_load = 0;
	bool loaded = false;
	uint32_t start = now_ms(), loaded_at = 0;
	while(net_conn_pump(&c, now_ms())) {
		uint8_t type;
		struct wire_reader r;
		while(net_conn_peek(&c, &type, &r) == 1) {
			if(type == PMSG_WELCOME) {
				struct proto_welcome w;
				proto_read_welcome(&r, &w);
				my_slot = w.net_ids[0];
				printf("welcome: slot %u\n", w.net_ids[0]);
			} else if(type == PMSG_REJECT) {
				struct proto_reject j;
				proto_read_reject(&r, &j);
				printf("rejected (%u): %s\n", j.reason, j.message);
				return 1;
			} else if(type == PMSG_CLIENT_RPC) {
				struct client_rpc call;
				uint16_t id;
				struct wire_reader r0 = r;
				enum proto_result res = proto_read_client_rpc(
					&r, &call, &id, probe_alloc, probe_release);
				if(res != PROTO_OK) {
					printf("corrupt client rpc: type %d, result %d\n",
						   (int)call.type, (int)res);
					if(call.type == CRPC_CHUNK)
						printf("chunk %d %d %d size %d %d %d, frame %u bytes\n",
							   call.payload.chunk.x, call.payload.chunk.y,
							   call.payload.chunk.z, call.payload.chunk.sx,
							   call.payload.chunk.sy, call.payload.chunk.sz,
							   (unsigned)r.len);
					printf("reader pos %u err %d; first bytes:",
						   (unsigned)r.pos, (int)r.err);
					for(size_t i = 0; i < 48 && i < r0.len; i++)
						printf(" %02x", r0.data[i]);
					printf("\n");
					{
						FILE* d = fopen("stream.bin", "wb");
						if(d) {
							fwrite(c.in.data, 1, c.in.len, d);
							fclose(d);
						}
					}
					if(call.type == CRPC_CHUNK && r0.len >= 36) {
						FILE* d = fopen("chunk.bin", "wb");
						if(d) {
							fwrite(r0.data + 36, 1, r0.len - 36, d);
							fclose(d);
						}
					}
					return 1;
				}
				if(call.type < 64)
					counts[call.type]++;
				if(call.type == CRPC_CHUNK && go) {
					int dx = (int)(call.payload.chunk.x >> 4)
						- ((int)floorf(gx) >> 4);
					int dz = (int)(call.payload.chunk.z >> 4)
						- ((int)floorf(gz) >> 4);
					if(dx >= -3 && dx <= 3 && dz >= -3 && dz <= 3)
						near_got[dx + 3 + (dz + 3) * 7] = true;
				}
				if(call.type == CRPC_CHUNK) {
					free(call.payload.chunk.ids);
					/* chunk flow control: acknowledge like a real client */
					struct server_rpc ack = {
						.type = SRPC_CHUNK_ACK,
						.payload.chunk_ack.count = 1,
					};
					size_t af = net_conn_begin(&c, PMSG_SERVER_RPC);
					proto_write_server_rpc(&c.out, &ack, my_slot);
					net_conn_end(&c, af);
				}
				if(call.type == CRPC_PLAYER_POS) {
					px = call.payload.player_pos.position[0];
					py = call.payload.player_pos.position[1];
					pz = call.payload.player_pos.position[2];
				}
				if(call.type == CRPC_PLAYER_POS)
					printf("player pos %.1f %.1f %.1f (teleport=%d)\n",
						   call.payload.player_pos.position[0],
						   call.payload.player_pos.position[1],
						   call.payload.player_pos.position[2],
						   call.payload.player_pos.teleport);
				if(call.type == CRPC_WORLD_LOADED && !loaded) {
					loaded = true;
					loaded_at = now_ms();
					printf("world loaded after %u ms, %d chunks\n",
						   loaded_at - start, counts[CRPC_CHUNK]);
					chunks_at_load = counts[CRPC_CHUNK];
				}
			} else if(type == PMSG_PING) {
				uint32_t t = wire_get_u32(&r);
				size_t pf = net_conn_begin(&c, PMSG_PONG);
				wire_u32(&c.out, t);
				net_conn_end(&c, pf);
			} else if(type == PMSG_BYE) {
				printf("server said bye\n");
				net_conn_pop(&c);
				goto done;
			}
			net_conn_pop(&c);
		}
		uint32_t wait_after = walk ? 11000 : go ? 20000 : 3000;
		if(go && loaded && now_ms() - last_step >= 100) {
			last_step = now_ms();
			struct server_rpc pos = {
				.type = SRPC_PLAYER_POS,
				.payload.player_pos.x = gx,
				.payload.player_pos.y = gy,
				.payload.player_pos.z = gz,
				.payload.player_pos.flying = true,
			};
			size_t pf = net_conn_begin(&c, PMSG_SERVER_RPC);
			proto_write_server_rpc(&c.out, &pos, my_slot);
			net_conn_end(&c, pf);
		}
		if(walk && loaded && now_ms() - loaded_at < 10000
		   && now_ms() - last_step >= 50) {
			last_step = now_ms();
			px += 0.5F; /* 10 blocks per second */
			struct server_rpc pos = {
				.type = SRPC_PLAYER_POS,
				.payload.player_pos.x = px,
				.payload.player_pos.y = py,
				.payload.player_pos.z = pz,
				.payload.player_pos.flying = true,
			};
			size_t pf = net_conn_begin(&c, PMSG_SERVER_RPC);
			proto_write_server_rpc(&c.out, &pos, my_slot);
			net_conn_end(&c, pf);
		}
		if(loaded && now_ms() - loaded_at > wait_after) {
			if(go) {
				int tcx = (int)floorf(gx) >> 4, tcz = (int)floorf(gz) >> 4;
				printf("around (%.0f, %.0f) = chunk (%d, %d), # = received:\n",
					   gx, gz, tcx, tcz);
				for(int dz = -3; dz <= 3; dz++) {
					printf("  z=%4d ", tcz + dz);
					for(int dx = -3; dx <= 3; dx++)
						printf(" %c", near_got[dx + 3 + (dz + 3) * 7]
							   ? (dx == 0 && dz == 0 ? '@' : '#') : '.');
					printf("\n");
				}
				printf("         x=%d..%d\n", tcx - 3, tcx + 3);
			}
			if(walk)
				printf("walked to x=%.0f: %d new chunks, %d unloads\n", px,
					   counts[CRPC_CHUNK] - chunks_at_load,
					   counts[CRPC_UNLOAD_CHUNK]);
			break;
		}
		if(!loaded && now_ms() - start > 30000) {
			printf("timeout: world not loaded after 30 s\n");
			break;
		}
		int fds[1] = {c.fd};
		bool ww[1] = {net_conn_want_write(&c)};
		nsock_wait(fds, ww, 1, 10);
	}
done:
	printf("messages by type:");
	for(int i = 0; i < 64; i++)
		if(counts[i])
			printf(" %d:%d", i, counts[i]);
	printf("\n");
	f = net_conn_begin(&c, PMSG_BYE);
	net_conn_end(&c, f);
	net_conn_pump(&c, now_ms());
	net_conn_close(&c);
	return loaded ? 0 : 1;
}

#else
/* avoid an empty translation unit in the game build */
typedef int net_probe_unused;
#endif /* PROTO_TESTING */
