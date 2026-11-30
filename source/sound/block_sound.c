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

/* Client-side block sounds (dig/place/step). The server never plays sounds
 * itself; it sends CRPC_PLAY_SOUND and the client calls these helpers. */

#include <stdlib.h>

#include "../block/blocks.h"
#include "block_sound.h"
#include "sound.h"

void play_dig_sound_at(enum block_type type, float x, float y, float z, float vol_scale) {
    static const enum pcm_sound stone[]  = {pcm_dig_stone1, pcm_dig_stone2,
                                             pcm_dig_stone3, pcm_dig_stone4};
    static const enum pcm_sound wood[]   = {pcm_dig_wood1,  pcm_dig_wood2,
                                             pcm_dig_wood3,  pcm_dig_wood4};
    static const enum pcm_sound grass[]  = {pcm_dig_grass1, pcm_dig_grass2,
                                             pcm_dig_grass3, pcm_dig_grass4};
    static const enum pcm_sound cloth[]  = {pcm_dig_cloth1, pcm_dig_cloth2,
                                             pcm_dig_cloth3, pcm_dig_cloth4};
    static const enum pcm_sound gravel[] = {pcm_dig_gravel1, pcm_dig_gravel2,
                                             pcm_dig_gravel3, pcm_dig_gravel4};
    static const enum pcm_sound snow[] = {pcm_step_snow1, pcm_step_snow2,
                                          pcm_step_snow3, pcm_step_snow4};
    static const enum pcm_sound sand[] = {pcm_dig_sand1, pcm_dig_sand1,
                                          pcm_dig_sand1, pcm_dig_sand1};

    const enum pcm_sound *tbl = stone;
    int cnt = 4;

    if(type == BLOCK_GRAVEL) {
        tbl = gravel; cnt = 4;
    } else if(type == BLOCK_SNOW || type == BLOCK_SNOW_BLOCK) {
        tbl = snow;
        cnt = 4;
    } else if(type != BLOCK_AIR && blocks[type] && blocks[type]->getMaterial) {
        struct block_data bd = {.type = type, .metadata = 0};
        struct block_info bi = {.block = &bd, .neighbours = NULL,
                                .neighbours_ext = NULL, .x = 0, .y = 0, .z = 0};
        switch(blocks[type]->getMaterial(&bi)) {
            case MATERIAL_WOOD:    tbl = wood;   cnt = 4; break;
            case MATERIAL_WOOL:    tbl = cloth;  cnt = 4; break;
            case MATERIAL_ORGANIC: tbl = grass;  cnt = 4; break;
            case MATERIAL_SAND:    tbl = sand; cnt = 4; break;
            case MATERIAL_GLASS:
                sound_play_at_vol((enum pcm_sound)(pcm_glass1 + rand() % 3),
                                  x, y, z, vol_scale);
                return;
            case MATERIAL_STONE:
            default:               tbl = stone;  cnt = 4; break;
        }
    }

    sound_play_at_vol(tbl[rand() % cnt], x, y, z, vol_scale);
}

void play_place_sound_at(enum block_type type, float x, float y, float z,
                         float vol_scale) {
    if(type == BLOCK_AIR)
        return;
    if(type == BLOCK_GLASS || type == BLOCK_GLASS_PANE) {
        sound_play_at_vol((enum pcm_sound)(pcm_glass1 + rand() % 3),
                          x, y, z, vol_scale);
        return;
    }
    play_dig_sound_at(type, x, y, z, vol_scale);
}

void play_step_sound_at(enum block_type type, float x, float y, float z, float vol_scale) {
    static const enum pcm_sound stone[]  = {pcm_step_stone1, pcm_step_stone2,
                                             pcm_step_stone3, pcm_step_stone4};
    static const enum pcm_sound wood[]   = {pcm_step_wood1,  pcm_step_wood2,
                                             pcm_step_wood3,  pcm_step_wood4};
    static const enum pcm_sound grass[]  = {pcm_step_grass1, pcm_step_grass2,
                                             pcm_step_grass3, pcm_step_grass4};
    static const enum pcm_sound cloth[]  = {pcm_step_cloth1, pcm_step_cloth2,
                                             pcm_step_cloth3, pcm_step_cloth4};
    static const enum pcm_sound gravel[] = {pcm_step_gravel1, pcm_step_gravel2,
                                             pcm_step_gravel3, pcm_step_gravel4};
    static const enum pcm_sound sand[]   = {pcm_step_sand1,   pcm_step_sand2,
                                             pcm_step_sand3,   pcm_step_sand4};
    static const enum pcm_sound snow[]   = {pcm_step_snow1,   pcm_step_snow2,
                                             pcm_step_snow3,   pcm_step_snow4};

    const enum pcm_sound *tbl = stone;
    int cnt = 4;

    if(type == BLOCK_GRAVEL) {
        tbl = gravel; cnt = 4;
    } else if(type == BLOCK_SNOW || type == BLOCK_SNOW_BLOCK) {
        tbl = snow;   cnt = 4;
    } else if(type != BLOCK_AIR && blocks[type] && blocks[type]->getMaterial) {
        struct block_data bd = {.type = type, .metadata = 0};
        struct block_info bi = {.block = &bd, .neighbours = NULL,
                                .neighbours_ext = NULL, .x = 0, .y = 0, .z = 0};
        switch(blocks[type]->getMaterial(&bi)) {
            case MATERIAL_WOOD:    tbl = wood;   cnt = 4; break;
            case MATERIAL_WOOL:    tbl = cloth;  cnt = 4; break;
            case MATERIAL_ORGANIC: tbl = grass;  cnt = 4; break;
            case MATERIAL_SAND:    tbl = sand;   cnt = 4; break;
            case MATERIAL_GLASS:
            case MATERIAL_STONE:
            default:               tbl = stone;  cnt = 4; break;
        }
    }

    sound_play_at_vol(tbl[rand() % cnt], x, y, z, vol_scale);
}
