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

#ifndef GUI_UTIL_H
#define GUI_UTIL_H

#include <stdbool.h>
#include <stdint.h>

#include "../item/items.h"
#include "../platform/input.h"
#include "../platform/texture.h"

typedef enum {
	BUTTON_BUTTON,
	BUTTON_TOGGLE,
	BUTTON_SCROLLER
} button_type;

struct button {
	int x;
	int y;
	int width;
	int height;
	const char *text;
	bool choosen;
	bool enable;
	button_type type;
};

int gutil_control_icon(int x, enum input_button b, const char* str);
void gutil_set_gui_scale(int scale);
int gutil_get_gui_scale(void);
void gutil_texquad_col(int x, int y, int tx, int ty, int sx, int sy, int width,
					   int height, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void gutil_texquad(int x, int y, int tx, int ty, int sx, int sy, int width,
				   int height);
void gutil_texquad_rt(int x, int y, int tx, int ty, int sx, int sy, int width,
					  int height);
void gutil_texquad_rt_any(int x, int y, float angle, int tx, int ty, int sx,
						  int sy, float width, float height);
/* centred text line of at most max_width pixels: drawn smaller if needed,
 * cut with ".." if it still does not fit */
void gutil_text_fit(int center_x, int y, const char* str, int scale,
					int max_width);
/* solid rectangle (no texture) */
void gutil_rect(int x, int y, int width, int height, uint8_t r, uint8_t g,
				uint8_t b, uint8_t a);
/* QR code of text with its white border, at most max_size pixels wide;
 * returns the drawn size (0 if the text does not fit a QR code) */
int gutil_qr(int x, int y, int max_size, const char* text);
void gutil_bg(void);
void gutil_bg_block(int texat_id);
void gutil_bg_panorama(void);
void gutil_window(int x, int y, int width, int height, char title[]);
void gutil_reset_font(struct tex_gfx* tex);
int  gutil_font_width(const char* str, int scale);
void gutil_text(int x, int y, const char* str, int scale, bool shadow);
void gutil_license(int width, int height);
int  gutil_text_col(int col); 
/*
{0x00, 0x00, 0x00}, {0x00, 0x00, 0xAA}, {0x00, 0xAA, 0x00},
{0x00, 0xAA, 0xAA}, {0xAA, 0x00, 0x00}, {0xAA, 0x00, 0xAA},
{0xFF, 0xAA, 0x00}, {0xAA, 0xAA, 0xAA}, {0x55, 0x55, 0x55},
{0x55, 0x55, 0xFF}, {0x55, 0xFF, 0x55}, {0x55, 0xFF, 0xFF},
{0xFF, 0x55, 0x55}, {0xFF, 0x55, 0xFF}, {0xFF, 0xFF, 0x55},
{0xFF, 0xFF, 0xFF},
*/

void gutil_draw_item(struct item_data* item, int x, int y, int layer);

void gutil_button_reset(int player, bool ptr_avail, float px, float py);
void gutil_button(int x, int y, int width, int height, 
				  const char* text, void (*func)(int), 
				  int arg, int pos_x, int pos_y);
void gutil_button_toggle(int x, int y, bool enable, void (*func)(int),
						   int arg, int pos_x, int pos_y);
void gutil_button_render(void);
void gutil_button_update(void);
void gutil_button_new_menu(void);

/* Fit a fixed-size menu layout into a (possibly small) viewport, e.g. a
 * split-screen quadrant. If the viewport is smaller than the design size, the
 * GUI projection is scaled down uniformly. out_w/out_h receive the virtual
 * layout size (use them instead of width/height for positioning). Must be
 * paired with gutil_fit_end(). Draw backgrounds before calling begin. */
float gutil_fit_begin(int width, int height, int design_w, int design_h,
					  int* out_w, int* out_h);
/* Convert a pointer position from viewport space into the fitted layout space. */
void gutil_fit_pointer(float* x, float* y);
void gutil_fit_end(int width, int height);

#endif
