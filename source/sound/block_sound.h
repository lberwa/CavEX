/*
	Copyright (c) 2022-2026 ByteBit/xtreme8000, lberwa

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

#ifndef BLOCK_SOUND_H
#define BLOCK_SOUND_H

#include "../block/blocks.h"

/* Client-side only: pick a material-dependent random sound and play it. */
void play_dig_sound_at(enum block_type type, float x, float y, float z,
					   float vol_scale);
void play_place_sound_at(enum block_type type, float x, float y, float z,
						 float vol_scale);
void play_step_sound_at(enum block_type type, float x, float y, float z,
						float vol_scale);

#endif
