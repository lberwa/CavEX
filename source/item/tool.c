/*
	Copyright (c) 2023 ByteBit/xtreme8000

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

#include "../block/blocks.h"

int tool_tier_divider(enum tool_tier tier) {
	switch(tier) {
		case TOOL_TIER_WOOD: return 2;
		case TOOL_TIER_STONE: return 4;
		case TOOL_TIER_IRON: return 6;
		case TOOL_TIER_DIAMOND: return 8;
		case TOOL_TIER_GOLD: return 12;
		default: return 1;
	}
}

int tool_dig_delay_ms(struct block* type, struct item* it) {
	assert(type);

	if(type->digging.hardness < 0)
		return -1;
	if(type->digging.hardness == 0)
		return 0;

	enum tool_type item_type = it ? it->tool.type : TOOL_TYPE_ANY;
	enum tool_tier item_tier
		= (it && item_type != TOOL_TYPE_ANY) ? it->tool.tier : TOOL_TIER_ANY;

	int delay = type->digging.hardness;

	if(type->digging.tool == item_type && item_tier >= type->digging.min) {
		delay /= tool_tier_divider(
			item_tier > type->digging.best ? type->digging.best : item_tier);
	} else if(item_type == TOOL_TYPE_SWORD) {
		delay = delay * 2 / 3;
	} else if(type->digging.min != TOOL_TIER_ANY) {
		delay = delay * 10 / 3;
	}

	return (delay + 49) / 50 * 50; // round up to next tick
}

/* Attack damage (half hearts) per tier, in the order
 * wood, stone, iron, gold, diamond. */
static int tool_tier_index(enum tool_tier tier) {
	switch(tier) {
		case TOOL_TIER_WOOD: return 0;
		case TOOL_TIER_STONE: return 1;
		case TOOL_TIER_IRON: return 2;
		case TOOL_TIER_GOLD: return 3;
		case TOOL_TIER_DIAMOND: return 4;
		default: return -1;
	}
}

int tool_attack_damage(struct item* it) {
	static const int sword[] = {5, 6, 7, 5, 8};
	static const int axe[] = {4, 5, 6, 4, 7};
	static const int other[] = {1, 2, 2, 2, 3}; // hoe, shovel, pickaxe

	if(!it)
		return 1;

	int idx = tool_tier_index(it->tool.tier);
	if(idx < 0)
		return 1;

	switch(it->tool.type) {
		case TOOL_TYPE_SWORD: return sword[idx];
		case TOOL_TYPE_AXE: return axe[idx];
		case TOOL_TYPE_PICKAXE:
		case TOOL_TYPE_SHOVEL:
		case TOOL_TYPE_HOE: return other[idx];
		default: return 1;
	}
}

int tool_wear_on_block_break(struct block* type, struct item* it) {
	if(!it || !it->has_damage)
		return 0;

	// Instantly breakable blocks (torches, flowers, ...) do not wear tools.
	if(type && type->digging.hardness == 0)
		return 0;

	// Digging tools lose 1 point per block, a sword (wrong use) loses 2.
	// (Tilling with a hoe costs 1 point, handled on the server.)
	switch(it->tool.type) {
		case TOOL_TYPE_PICKAXE:
		case TOOL_TYPE_SHOVEL:
		case TOOL_TYPE_AXE:
		case TOOL_TYPE_HOE: return 1;
		case TOOL_TYPE_SWORD: return 2;
		default: return 0;
	}
}

int tool_wear_on_attack(struct item* it) {
	if(!it || !it->has_damage)
		return 0;

	switch(it->tool.type) {
		case TOOL_TYPE_SWORD: return 1;
		case TOOL_TYPE_PICKAXE:
		case TOOL_TYPE_SHOVEL:
		case TOOL_TYPE_AXE:
		case TOOL_TYPE_HOE: return 2;
		default: return 0;
	}
}
