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

#ifndef BLOCK_CHEST_H
#define BLOCK_CHEST_H

/* chest metadata: bits 0-1 facing, then the halves of a double chest. The
 * left half is the anchor (its position is the chest's storage position);
 * the right half sits at anchor + chest_pair_offset(facing). */
#define CHEST_DOUBLE_LEFT 0x04
#define CHEST_DOUBLE_RIGHT 0x08
#define CHEST_DOUBLE_MASK (CHEST_DOUBLE_LEFT | CHEST_DOUBLE_RIGHT)

#endif
