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

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "chunk_set.h"

static size_t chunk_set_hash(int8_t dim, int32_t x, int32_t z) {
	uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)z * 19349663u
		^ (uint32_t)(dim + 1) * 83492791u;
	return (size_t)(h ^ (h >> 16));
}

void chunk_set_init(struct chunk_set* s) {
	assert(s);
	s->slots = NULL;
	s->cap = 0;
	s->count = 0;
	s->tombs = 0;
}

void chunk_set_free(struct chunk_set* s) {
	assert(s);
	free(s->slots);
	chunk_set_init(s);
}

static struct chunk_set_entry* chunk_set_find(const struct chunk_set* s,
											  int8_t dim, int32_t x, int32_t z) {
	if(!s->slots)
		return NULL;
	size_t mask = s->cap - 1;
	for(size_t i = chunk_set_hash(dim, x, z) & mask, n = 0; n < s->cap;
		i = (i + 1) & mask, n++) {
		struct chunk_set_entry* e = s->slots + i;
		if(e->state == 0)
			return NULL;
		if(e->state == 1 && e->x == x && e->z == z && e->dim == dim)
			return e;
	}
	return NULL;
}

static bool chunk_set_grow(struct chunk_set* s, size_t cap) {
	struct chunk_set_entry* old = s->slots;
	size_t old_cap = s->cap;

	s->slots = calloc(cap, sizeof(*s->slots));
	if(!s->slots) {
		s->slots = old;
		return false;
	}
	s->cap = cap;
	s->count = 0;
	s->tombs = 0;

	for(size_t i = 0; i < old_cap; i++)
		if(old[i].state == 1)
			chunk_set_add(s, (enum world_dim)old[i].dim, old[i].x, old[i].z);
	free(old);
	return true;
}

bool chunk_set_has(const struct chunk_set* s, enum world_dim dim, int32_t x,
				   int32_t z) {
	return chunk_set_find(s, (int8_t)dim, x, z) != NULL;
}

bool chunk_set_add(struct chunk_set* s, enum world_dim dim, int32_t x,
				   int32_t z) {
	if(chunk_set_find(s, (int8_t)dim, x, z))
		return true;
	if((s->count + s->tombs + 1) * 4 >= s->cap * 3
	   && !chunk_set_grow(s, s->cap ? s->cap * 2 : 64))
		return false;

	size_t mask = s->cap - 1;
	size_t i = chunk_set_hash((int8_t)dim, x, z) & mask;
	while(s->slots[i].state == 1)
		i = (i + 1) & mask;
	if(s->slots[i].state == 2)
		s->tombs--;
	s->slots[i] = (struct chunk_set_entry) {
		.x = x, .z = z, .dim = (int8_t)dim, .state = 1};
	s->count++;
	return true;
}

void chunk_set_remove(struct chunk_set* s, enum world_dim dim, int32_t x,
					  int32_t z) {
	struct chunk_set_entry* e = chunk_set_find(s, (int8_t)dim, x, z);
	if(e) {
		e->state = 2;
		s->count--;
		s->tombs++;
	}
}
