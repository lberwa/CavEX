/*
	Copyright (c) 2022 ByteBit/xtreme8000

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

#ifndef SERVER_LOCAL
#define SERVER_LOCAL

#include "../m-lib/m-string.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../item/inventory.h"
#include "../world.h"
#include "level_archive.h"
#include "server_world.h"
#include "../entity/entity.h"
#include "client_interface.h"
#include "server_interface.h"
#include "chunk_set.h"

#define MAX_REGIONS 4
/* obere Grenze in Chunks. Auf der Wii war 5 fuer 2-Spieler-Splitscreen NICHT
 * tragbar: der Governor kletterte bis 5, dessen Working-Set-Peak beanspruchte
 * die gesamte (nie zurueckkehrende) MEM2-Arena -> Absturz. Bei cap=96 sehen zwei
 * getrennte Spieler ohnehin schon bei vd=3 je ~49 Chunks (98 > cap), hoeher
 * bringt getrennt nichts. Der PC hat kein solches Limit -> dort der urspr. Wert. */
#ifdef PLATFORM_WII
#define MAX_VIEW_DISTANCE 7 // in chunks, obere Grenze (Wii-RAM)
#else
#define MAX_VIEW_DISTANCE 15 // in chunks, obere Grenze (PC)
#endif
/* Untere Grenze der Sichtweite. vd=1 (nur der eigene + 4 Nachbar-Chunks) ist ein
 * kaputter Grenzfall: der Spieler ueberrennt beim Laufen das Nachladen sofort und
 * das Spiel stuerzt still ins HBC. Bei 1 ist ohnehin nur ~16 Bloecke Sicht, also
 * unspielbar -> Minimum 2 (= MAX_HIGH_DETAIL_VIEW_DISTANCE). */
#define MIN_VIEW_DISTANCE 2
/* used until the client reported its view distance (SRPC_CLIENT_SETTINGS) */
#define SERVER_DEFAULT_VIEW_DISTANCE 3
#define MAX_HIGH_DETAIL_VIEW_DISTANCE 2

/* Harte Obergrenze gleichzeitig geladener Server-Chunks (Wii-RAM-Schutz).
 * Jeder Chunk kostet ~80KB Server + Client-Mesh; empirisch geht ab ~140 Chunks
 * der MEM2-Speicher aus. 96 lässt komfortablen Puffer und ist die einzige
 * ZUVERLÄSSIGE Grenze (Speicher-Messungen lügen bei Fragmentierung). */
#ifndef SERVER_CHUNK_HARD_CAP
#define SERVER_CHUNK_HARD_CAP 96
#endif

/* Dynamisch reduzierte Sichtweite (Wii-RAM-Schutz). Startet bei
 * MAX_VIEW_DISTANCE, wird vom Haupt-Thread bei RAM-Druck verkleinert.
 * Volatile reicht: ein Schreiber (Main-Thread), ein Leser (Server-Thread). */
extern volatile int g_effective_view_distance;

/* Debug-Nachrichten aus dem Server-Thread an den Main-Thread übertragen.
 * Pro Frame aus dem Main-Thread aufrufen (thread-safe über Ring-Buffer). */
void cdbg_flush(void);
#define MAX_CHUNKS ((MAX_VIEW_DISTANCE * 2 + 2) * (MAX_VIEW_DISTANCE * 2 + 2))
#define MAX_HIGH_DETAIL_CHUNKS ((MAX_HIGH_DETAIL_VIEW_DISTANCE * 2 + 2) * (MAX_HIGH_DETAIL_VIEW_DISTANCE * 2 + 2))
#define MAX_CHESTS 256
#define MAX_CHEST_SLOTS 54
#define MAX_DISPENSERS 256
#define MAX_FURNACES 256
#define MAX_BREWING_STANDS 256
#define MAX_ENCHANTING_TABLES 256
#define MAX_SIGNS 256
#define MAX_BUTTONS 256
#define MAX_REPEATERS 256
#define MAX_REDSTONE_OPENABLES 256
#define MAX_NOTEBLOCKS 256

#define MAX_OXYGEN 351
#define OXYGEN_THRESHOLD 0

/* Max fluid (water/lava) cell changes buffered per world tick. Fluid spreading
 * reads the OLD world state and queues changes here; they are applied all at
 * once after the tick (double-buffer / cellular-automaton). If a single step
 * produces more changes than this, the surplus is simply handled next step. */
#define MAX_FLUID_CHANGES 4096

/* Max fluid cells scheduled for a flow update in one round. Only water next to
 * a recent block change is scheduled, so this bounds the active "wavefront". */
#define MAX_FLUID_UPDATES 8192
/* Open-addressing dedup table for the schedule; power of two, > MAX_FLUID_UPDATES
 * so it never fills past ~50% load. Without dedup the buffer overflows with
 * duplicate wakes during recession and real cells get dropped (never dry up). */
#define FLUID_HASH_SIZE 16384

struct complex_block_pos {
	int x, y, z;
};

/* the items of a deleted player, waiting until the area of its last
 * position is loaded to become a chest there (see deleted_players.h) */
#define MAX_PENDING_CHESTS 16
struct pending_chest {
	char key[SRPC_PLAYER_KEY_LEN]; /* its save, removed once placed */
	enum world_dim dimension;
	int x, y, z; /* feet */
	struct item_data items[MAX_CHEST_SLOTS];
	int item_count;
	/* the chest stands; the save goes once the world is saved with it */
	bool placed;
};

struct fluid_change {
	w_coord_t x, y, z;
	struct block_data blk;
};

struct fluid_pos {
	w_coord_t x, y, z;
};

struct furnace_data {
	struct complex_block_pos pos;
	struct item_data items[FURNACE_SIZE_STORAGE];
	uint16_t burn_time;
	uint16_t burn_total;
	uint16_t cook_time;
	uint16_t cook_total;
};

struct brewing_stand_data {
	struct complex_block_pos pos;
	struct item_data items[BREWING_STAND_SIZE_STORAGE];
	uint16_t brew_time;
	uint16_t brew_total;
};

struct enchanting_table_data {
	struct complex_block_pos pos;
	struct item_data items[ENCHANTING_TABLE_SIZE_STORAGE];
};

struct button_state {
	struct complex_block_pos pos;
	uint8_t timer;
};

struct repeater_state {
	struct complex_block_pos pos;
	uint8_t timer;
	uint8_t target_type;
};

struct redstone_openable_state {
	struct complex_block_pos pos;
	bool powered;
	bool hinge_left;
	uint8_t closed_dir;
};

struct noteblock_state {
	struct complex_block_pos pos;
	bool powered;
};

struct server_placement_record {
	bool valid;
	uint32_t id;
	w_coord_t x, y, z;
	struct block_data old_block;
	struct block_data new_block;
	uint8_t slot;
	struct item_data item_before;
};

struct server_player {
	double x, y, z;
	float rx, ry;
	enum world_dim dimension;
	bool has_pos;
	bool finished_loading;
	struct inventory inventory;
	struct inventory* active_inventory;
	struct item_data ender_chest_items[CHEST_SIZE_STORAGE];
	short health;
	uint8_t food;
	float saturation;
	float exhaustion;
	int food_tick;
	bool sprinting;
	bool flying;
	int oxygen;
	int spawn_x, spawn_y, spawn_z;
	float vel_y, old_vel_y;
	float fall_distance;
	bool creative;
	int portal_ticks;
	int portal_ticks_sent; /* last value sent via CRPC_PORTAL_TICKS */
	struct server_placement_record last_placement;
	int view_distance;     /* requested by the client (SRPC_CLIENT_SETTINGS) */
	/* Slot in use: local split-screen players occupy 0..num_players-1, remote
	 * players slots >= SERVER_INITIAL_PLAYER_SLOTS. Inactive slots are
	 * skipped by all gameplay loops. */
	bool active;
	bool remote;
	char name[17];
	char save_key[24]; /* remote players: save file key (console id) */
	/* what the other clients were last told about this player
	 * (CRPC_SPAWN_PLAYER / PLAYER_MOVE / PLAYER_EQUIP) */
	bool vis_spawned;
	enum world_dim vis_dim;
	float vis_pos[3];
	float vis_yaw, vis_pitch;
	struct item_data vis_equip[5];
	bool portal_pending_active;
	int portal_pending_x, portal_pending_z;
	/* Ticks seit Beginn des Ladescreens; garantiert eine Mindest-Anzeigedauer
	 * damit der Ladescreen auch bei bereits geladenen Ziel-Chunks sichtbar ist
	 * (z.B. Rückweg Nether→Oberwelt). */
	int portal_pending_ticks;
	/* true = Ladescreen ist ein Respawn (kein Portal-Bau, direkt zum Spawnpunkt). */
	bool portal_pending_respawn;
	/* Portal-Cooldown: true wenn der Spieler nach einem Teleport im Portal
	 * steht. Verhindert sofortiges Zurück-Teleportieren; wird gelöscht sobald
	 * der Spieler einmal außerhalb eines Portal-Blocks war. */
	bool portal_cooldown;
};

/* Dimension-Index: 0 = Overworld, 1 = Nether */
#define WDIM_IDX(dim) ((dim) == WORLD_DIM_NETHER ? 1 : 0)
/* Welt des Spielers pid */
#define PWORLD(s, pid) (&(s)->worlds[WDIM_IDX((s)->players[pid]->dimension)])
/* Welt des aktuell verarbeiteten Spielers */
#define AWORLD(s) PWORLD(s, (s)->active_player_id)


/* A remote connection (one console/PC) with its local players. Chunks are
 * replicated per connection, so split-screen players share them. */
struct server_remote_client {
	uint32_t conn_id;
	int nslots;
	uint16_t slots[4];
	struct chunk_set sent;
	/* chunks sent but not yet imported by the client (SRPC_CHUNK_ACK) */
	int chunks_in_flight;
};

struct server_local {
	struct random_gen rand_src;
	/* Player slots, indexed by player id. Each player is allocated on its own
	 * so pointers to a player stay valid when the table grows; the number of
	 * slots is unlimited (server_local_ensure_players). */
	struct server_player** players;
	int players_cap;
	/* Number of active players (from SRPC_LOAD_WORLD / SRPC_CLIENT_SETTINGS).
	 * The server never reads the client's gstate. */
	int num_players;
	/* save key of each local slot ("p_<player id>", "" = not saved) */
	char local_keys[SRPC_LOCAL_SLOTS][SRPC_PLAYER_KEY_LEN];
	bool debug_no_damage;
	/* dedicated server: no local player; player 0 only anchors the world
	 * load and is deactivated afterwards */
	bool headless;
	/* remote connections (network host) */
	struct server_remote_client* remote_clients;
	int remote_count;
	int remote_cap;
	/* host tuning (SRPC_SERVER_CONFIG) */
	int chunk_build_per_tick;
	int chunk_build_budget_ms;
	struct item_data creative_saved_items[CREATIVE_INVENTORY_SIZE];
	// Player id of the RPC currently being processed (used by block/inventory
	// callbacks that don't carry player context yet).
	uint8_t active_player_id;
	bool placement_sync_pending;
	uint32_t placement_sync_id;
	uint8_t placement_sync_player_id;
	/* Valid only while processing one placement callback. This prevents a
	 * delayed placement packet from being checked against an unrelated later
	 * player position. */
	bool placement_player_pos_valid;
	double placement_player_x, placement_player_y, placement_player_z;
	bool placement_hit_valid;
	float placement_hit_x, placement_hit_y, placement_hit_z;
	bool suppress_block_particles;
	struct server_world worlds[2]; /* [0]=Overworld, [1]=Nether */
	bool world_initialized;
	/* set for a freshly created world: snap the spawn/player onto solid ground
	 * once the spawn area has been generated */
	bool find_spawn;
	/* true while the spawn area is still being generated/loaded -> the server
	 * thread ticks without the idle delay for maximum generation speed */
	bool loading;
	dict_entity_t entities;
	struct complex_block_pos chest_pos[MAX_CHESTS];
	struct item_data chest_items[MAX_CHESTS][MAX_CHEST_SLOTS];
	struct pending_chest pending_chests[MAX_PENDING_CHESTS];
	int pending_chest_count;
	struct complex_block_pos dispenser_pos[MAX_DISPENSERS];
	struct item_data dispenser_items[MAX_DISPENSERS][DISPENSER_SIZE_STORAGE];
	bool dispenser_powered[MAX_DISPENSERS];
	bool dispenser_state_initialized[MAX_DISPENSERS];
	struct furnace_data furnaces[MAX_FURNACES];
	struct brewing_stand_data brewing_stands[MAX_BREWING_STANDS];
	struct enchanting_table_data enchanting_tables[MAX_ENCHANTING_TABLES];
	struct button_state buttons[MAX_BUTTONS];
	struct repeater_state repeaters[MAX_REPEATERS];
	struct redstone_openable_state redstone_openables[MAX_REDSTONE_OPENABLES];
	struct noteblock_state noteblocks[MAX_NOTEBLOCKS];
	struct complex_block_pos sign_pos[MAX_SIGNS];
	char sign_texts[MAX_SIGNS][SIGN_SIZE];
	uint64_t world_time;
	string_t level_name;
	struct level_archive level;
	bool paused;

	/* Portal-Registrierung: bekannte Portale in Overworld [0] und Nether [1].
	 * Ermöglicht effiziente Portalsuche ohne Chunk-Scan. */
#define MAX_PORTAL_ENTRIES 256
	struct {
		int x, y, z;
		bool valid;
	} portal_registry[2][MAX_PORTAL_ENTRIES];

	ptime_t last_tick;
	/* pending fluid changes for this tick (see MAX_FLUID_CHANGES) */
	struct fluid_change fluid_changes[MAX_FLUID_CHANGES];
	int fluid_change_count;
	/* water cells scheduled for a flow update (see MAX_FLUID_UPDATES) */
	struct fluid_pos fluid_sched[MAX_FLUID_UPDATES];
	int fluid_sched_count;
	/* dedup table: fluid_sched index + 1 per slot, 0 = empty (see FLUID_HASH_SIZE) */
	int32_t fluid_hash[FLUID_HASH_SIZE];
};

/* Server statistics for the debug overlay and loading screens. Owned and
 * written by the server thread; the UI only reads it while the server runs
 * in-process (a remote server's stats are not visible). */
struct server_stats {
	struct {
		bool active;         /* a chunk is currently being generated */
		int percent;         /* progress 0..100 of the current chunk */
		int chunk_x, chunk_z;
		unsigned long built; /* chunks finished this session */
		float chunks_per_sec; /* generated chunks/s while generator is busy */
	} gen;
	/* work time of the last game tick and the smoothed effective tick rate */
	float tick_ms, tps;
	/* why chunks are (not) loading, for the debug overlay */
	struct {
		const char* stop; /* why the last tick stopped loading */
		int loaded, cap, view_distance;
		int free_mb;      /* Wii: memory the governor counts, -1 = unknown */
		unsigned long corrupt, no_memory;
		int bad_x, bad_z; /* last chunk that could not be read */
		const char* bad_reason;
		unsigned long read_failures; /* every failed read, retries too */
	} chunks;
	/* most chunks in flight to one remote connection (flow control) */
	int remote_chunks_in_flight;
	/* active players, refreshed once a second by the server thread (for the
	 * dedicated server console; other threads must not walk players[]) */
	int player_count;
	char player_list[512];
	bool world_ready; /* world loaded and the spawn area generated */
};

extern struct server_stats server_stats;
void server_stats_reset_gen(void);

/* Ask the client(s) to play a sound. pos == NULL: non-positional, heard only
 * by player_id. Positional sounds are heard by every player in range.
 * Never blocks: the sound is dropped if the client queue is full. */
void server_local_sound(int player_id, enum sound_event_kind kind, uint16_t id,
						const float* pos, float volume);
/* Start the red hit flash of an entity on the client(s). */
void server_local_entity_hurt(uint32_t entity_id);
/* Start the death animation of an entity on the client(s). */
void server_local_entity_death(uint32_t entity_id);
/* Spawn a particle effect on the client(s). Never blocks. */
void server_local_particles(enum particle_event_kind kind, const float* pos,
							float intensity, enum world_dim dimension);
/* Dimension of a server entity (from the server world it lives in). */
enum world_dim server_local_entity_dim(const struct server_local* s,
									   const struct entity* e);
/* Slots allocated at startup (local split-screen maximum). */
#define SERVER_INITIAL_PLAYER_SLOTS 4
/* Grow the player table to at least n slots (new players are initialized). */
void server_local_ensure_players(struct server_local* s, int n);
/* Number of local split-screen players (slots 0..n-1 become active). */
void server_local_set_local_players(struct server_local* s, int n);
/* call before server_local_create() for a dedicated (headless) server */
void server_local_set_headless(bool headless);
void server_local_create(struct server_local* s);
bool server_local_try_portal(struct server_local* s, int x, int y, int z);
void server_local_collapse_portal(struct server_local* s, int x, int y, int z);
void server_local_register_portal(struct server_local* s, int x, int y, int z, enum world_dim dim);
void server_local_unregister_portal(struct server_local* s, int x, int y, int z, enum world_dim dim);
void server_local_save_portal_registry(struct server_local* s);
void server_local_load_portal_registry(struct server_local* s);
struct entity* server_local_spawn_minecart(vec3 pos, struct server_local* s);
struct entity* server_local_spawn_boat(vec3 pos, float yaw,
                                       struct server_local* s);
// Cast a fishing hook from pos in the direction given by the player look
// angles rx (pitch, degrees) and ry (yaw, degrees). owner_id must be
// (player_entity_id + 1) to avoid the id=0 sentinel clash.
struct entity* server_local_spawn_fishing_hook(vec3 pos, float rx, float ry,
                                               uint32_t owner_id,
                                               struct server_local* s);
struct entity* server_local_spawn_item(vec3 pos, struct item_data* it,
									   bool throw, struct server_local* s);
struct entity* server_local_spawn_item_velocity(vec3 pos, struct item_data* it,
											 vec3 velocity,
											 struct server_local* s);
struct entity* server_local_spawn_monster(vec3 pos, int monster_id,
									   struct server_local* s);
void server_local_spawn_block_drops(struct server_local* s,
									struct block_info* blk_info);
void server_local_send_inv_changes(uint8_t player_id, set_inv_slot_t changes,
								   struct inventory* inv, uint8_t window);
void server_local_set_player_health(struct server_local* s, int player_id, short new_health);
void server_local_set_player_food(struct server_local* s, int player_id,
							  uint8_t food, float saturation);
bool server_local_eat(struct server_local* s, int player_id, uint16_t item_id);
/* queue a fluid cell change to be applied after the current world tick */
void server_local_queue_fluid_change(struct server_local* s, w_coord_t x,
									 w_coord_t y, w_coord_t z,
									 struct block_data blk);
/* apply all queued fluid changes and reset the buffer */
void server_local_flush_fluid_changes(struct server_local* s);
/* wake a water cell so it re-evaluates its flow on the next fluid round */
void server_local_schedule_fluid(struct server_local* s, w_coord_t x,
								 w_coord_t y, w_coord_t z);
/* process one round of scheduled water flow updates */
void server_local_tick_fluids(struct server_local* s);
extern bool place_block;
#endif
