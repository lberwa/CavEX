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

#ifndef CHUNK_SET_H
#define CHUNK_SET_H

/* Small open-addressing hash set of chunk coordinates (per dimension), used
 * to remember which chunks a remote client already has. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../world.h"

struct chunk_set_entry {
	int32_t x, z;
	int8_t dim;
	uint8_t state; /* 0 = empty, 1 = used, 2 = deleted */
};

struct chunk_set {
	struct chunk_set_entry* slots;
	size_t cap;   /* power of two */
	size_t count; /* used entries */
	size_t tombs; /* deleted entries */
};

void chunk_set_init(struct chunk_set* s);
void chunk_set_free(struct chunk_set* s);
bool chunk_set_has(const struct chunk_set* s, enum world_dim dim, int32_t x,
				   int32_t z);
/* returns false on allocation failure */
bool chunk_set_add(struct chunk_set* s, enum world_dim dim, int32_t x,
				   int32_t z);
void chunk_set_remove(struct chunk_set* s, enum world_dim dim, int32_t x,
					  int32_t z);

/* iteration: for(size_t i = 0; i < s->cap; i++) if(chunk_set_used(s, i)) */
static inline bool chunk_set_used(const struct chunk_set* s, size_t i) {
	return s->slots && s->slots[i].state == 1;
}

#endif
