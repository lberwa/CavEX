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

#ifndef WIRE_H
#define WIRE_H

/* Endian-independent serialization for the network protocol. Everything is
 * written big-endian (network byte order), floats/doubles as their IEEE-754
 * bit patterns. Never memcpy structs onto the wire: the Wii is big-endian,
 * the PC little-endian, and struct layout/padding differ between compilers. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* growable output buffer */
struct wire_buf {
	uint8_t* data;
	size_t len;
	size_t cap;
	bool oom; /* an allocation failed; the content is incomplete */
};

void wire_init(struct wire_buf* b);
void wire_free(struct wire_buf* b);
void wire_reset(struct wire_buf* b);
/* make room for n more bytes, returns a pointer to them (NULL on OOM) */
uint8_t* wire_reserve(struct wire_buf* b, size_t n);
/* drop the first n bytes (used as a FIFO for socket I/O) */
void wire_consume(struct wire_buf* b, size_t n);

void wire_u8(struct wire_buf* b, uint8_t v);
void wire_u16(struct wire_buf* b, uint16_t v);
void wire_u32(struct wire_buf* b, uint32_t v);
void wire_u64(struct wire_buf* b, uint64_t v);
void wire_i8(struct wire_buf* b, int8_t v);
void wire_i16(struct wire_buf* b, int16_t v);
void wire_i32(struct wire_buf* b, int32_t v);
void wire_bool(struct wire_buf* b, bool v);
void wire_f32(struct wire_buf* b, float v);
void wire_f64(struct wire_buf* b, double v);
void wire_bytes(struct wire_buf* b, const void* data, size_t n);
/* u16 length + bytes (no terminator) */
void wire_str(struct wire_buf* b, const char* s);
/* big-endian u32 at an arbitrary (unaligned) address, Wii-safe */
void wire_put_u32_at(uint8_t* dst, uint32_t v);
uint32_t wire_peek_u32(const uint8_t* src);

/* bounds-checked input reader; after an error every getter returns 0 */
struct wire_reader {
	const uint8_t* data;
	size_t len;
	size_t pos;
	bool err;
};

void wire_reader_init(struct wire_reader* r, const void* data, size_t len);
size_t wire_remaining(const struct wire_reader* r);

uint8_t wire_get_u8(struct wire_reader* r);
uint16_t wire_get_u16(struct wire_reader* r);
uint32_t wire_get_u32(struct wire_reader* r);
uint64_t wire_get_u64(struct wire_reader* r);
int8_t wire_get_i8(struct wire_reader* r);
int16_t wire_get_i16(struct wire_reader* r);
int32_t wire_get_i32(struct wire_reader* r);
bool wire_get_bool(struct wire_reader* r);
float wire_get_f32(struct wire_reader* r);
double wire_get_f64(struct wire_reader* r);
/* copies n bytes; returns false (and sets err) if not enough data */
bool wire_get_bytes(struct wire_reader* r, void* out, size_t n);
/* pointer to the next n bytes without copying (NULL on error) */
const uint8_t* wire_get_view(struct wire_reader* r, size_t n);
/* reads a wire_str into out (always terminated, truncated to out_size - 1);
 * returns the length written */
size_t wire_get_str(struct wire_reader* r, char* out, size_t out_size);

#endif
