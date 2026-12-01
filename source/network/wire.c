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

#include "wire.h"

void wire_init(struct wire_buf* b) {
	assert(b);
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
	b->oom = false;
}

void wire_free(struct wire_buf* b) {
	assert(b);
	free(b->data);
	wire_init(b);
}

void wire_reset(struct wire_buf* b) {
	assert(b);
	b->len = 0;
	b->oom = false;
}

uint8_t* wire_reserve(struct wire_buf* b, size_t n) {
	assert(b);
	if(b->oom)
		return NULL;

	if(b->len + n > b->cap) {
		size_t cap = b->cap ? b->cap : 256;
		while(cap < b->len + n)
			cap *= 2;
		uint8_t* data = realloc(b->data, cap);
		if(!data) {
			b->oom = true;
			return NULL;
		}
		b->data = data;
		b->cap = cap;
	}

	uint8_t* out = b->data + b->len;
	b->len += n;
	return out;
}

void wire_consume(struct wire_buf* b, size_t n) {
	assert(b && n <= b->len);
	memmove(b->data, b->data + n, b->len - n);
	b->len -= n;
}

/* IMPORTANT (Wii): wire data sits at arbitrary, mostly unaligned offsets.
 * With -Ofast GCC merges byte-wise big-endian accesses (the PowerPC's native
 * order) plus a memcpy type pun into ONE word/float load or store, e.g.
 * lfsx straight from the receive buffer -- an unaligned floating point
 * access raises an alignment exception on Broadway and crashes. All buffer
 * accesses therefore go through volatile byte pointers, and floats are
 * converted via a union in registers / on the aligned stack. */
typedef volatile uint8_t vbyte;

union wire_f32_bits {
	float f;
	uint32_t u;
};

union wire_f64_bits {
	double f;
	uint64_t u;
};

static void put_u16(uint8_t* dst, uint16_t v) {
	vbyte* p = dst;
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void put_u32(uint8_t* dst, uint32_t v) {
	vbyte* p = dst;
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint16_t get_u16(const uint8_t* src) {
	const vbyte* p = src;
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get_u32(const uint8_t* src) {
	const vbyte* p = src;
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
		| ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

void wire_put_u32_at(uint8_t* dst, uint32_t v) {
	put_u32(dst, v);
}

uint32_t wire_peek_u32(const uint8_t* src) {
	return get_u32(src);
}

void wire_u8(struct wire_buf* b, uint8_t v) {
	uint8_t* p = wire_reserve(b, 1);
	if(p)
		p[0] = v;
}

void wire_u16(struct wire_buf* b, uint16_t v) {
	uint8_t* p = wire_reserve(b, 2);
	if(p)
		put_u16(p, v);
}

void wire_u32(struct wire_buf* b, uint32_t v) {
	uint8_t* p = wire_reserve(b, 4);
	if(p)
		put_u32(p, v);
}

void wire_u64(struct wire_buf* b, uint64_t v) {
	wire_u32(b, (uint32_t)(v >> 32));
	wire_u32(b, (uint32_t)v);
}

void wire_i8(struct wire_buf* b, int8_t v) {
	wire_u8(b, (uint8_t)v);
}

void wire_i16(struct wire_buf* b, int16_t v) {
	wire_u16(b, (uint16_t)v);
}

void wire_i32(struct wire_buf* b, int32_t v) {
	wire_u32(b, (uint32_t)v);
}

void wire_bool(struct wire_buf* b, bool v) {
	wire_u8(b, v ? 1 : 0);
}

void wire_f32(struct wire_buf* b, float v) {
	union wire_f32_bits c;
	c.f = v;
	wire_u32(b, c.u);
}

void wire_f64(struct wire_buf* b, double v) {
	union wire_f64_bits c;
	c.f = v;
	wire_u64(b, c.u);
}

void wire_bytes(struct wire_buf* b, const void* data, size_t n) {
	uint8_t* p = wire_reserve(b, n);
	if(p && n)
		memcpy(p, data, n);
}

void wire_str(struct wire_buf* b, const char* s) {
	size_t n = s ? strlen(s) : 0;
	if(n > 0xFFFF)
		n = 0xFFFF;
	wire_u16(b, (uint16_t)n);
	wire_bytes(b, s, n);
}

void wire_reader_init(struct wire_reader* r, const void* data, size_t len) {
	assert(r);
	r->data = data;
	r->len = len;
	r->pos = 0;
	r->err = false;
}

size_t wire_remaining(const struct wire_reader* r) {
	return r->err ? 0 : r->len - r->pos;
}

const uint8_t* wire_get_view(struct wire_reader* r, size_t n) {
	if(r->err || r->len - r->pos < n) {
		r->err = true;
		return NULL;
	}
	const uint8_t* p = r->data + r->pos;
	r->pos += n;
	return p;
}

uint8_t wire_get_u8(struct wire_reader* r) {
	const uint8_t* p = wire_get_view(r, 1);
	return p ? p[0] : 0;
}

uint16_t wire_get_u16(struct wire_reader* r) {
	const uint8_t* p = wire_get_view(r, 2);
	return p ? get_u16(p) : 0;
}

uint32_t wire_get_u32(struct wire_reader* r) {
	const uint8_t* p = wire_get_view(r, 4);
	return p ? get_u32(p) : 0;
}

uint64_t wire_get_u64(struct wire_reader* r) {
	uint64_t hi = wire_get_u32(r);
	uint64_t lo = wire_get_u32(r);
	return (hi << 32) | lo;
}

int8_t wire_get_i8(struct wire_reader* r) {
	return (int8_t)wire_get_u8(r);
}

int16_t wire_get_i16(struct wire_reader* r) {
	return (int16_t)wire_get_u16(r);
}

int32_t wire_get_i32(struct wire_reader* r) {
	return (int32_t)wire_get_u32(r);
}

bool wire_get_bool(struct wire_reader* r) {
	return wire_get_u8(r) != 0;
}

float wire_get_f32(struct wire_reader* r) {
	union wire_f32_bits c;
	c.u = wire_get_u32(r);
	return c.f;
}

double wire_get_f64(struct wire_reader* r) {
	union wire_f64_bits c;
	c.u = wire_get_u64(r);
	return c.f;
}

bool wire_get_bytes(struct wire_reader* r, void* out, size_t n) {
	const uint8_t* p = wire_get_view(r, n);
	if(!p)
		return false;
	if(n)
		memcpy(out, p, n);
	return true;
}

size_t wire_get_str(struct wire_reader* r, char* out, size_t out_size) {
	assert(out && out_size > 0);
	size_t n = wire_get_u16(r);
	const uint8_t* p = wire_get_view(r, n);
	if(!p) {
		out[0] = 0;
		return 0;
	}
	size_t copy = n < out_size - 1 ? n : out_size - 1;
	memcpy(out, p, copy);
	out[copy] = 0;
	return copy;
}
