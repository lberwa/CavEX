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

/* No-op graphics, display list, input and sound layer for the dedicated
 * server build (cavex_server). The server never renders, reads input or
 * plays sound; these stubs only satisfy the linker so the shared game code
 * links without OpenGL, GLFW, GLEW or ALSA. Only built into cavex_server. */

#ifdef CAVEX_HEADLESS

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../sound/sound.h"
#include "displaylist.h"
#include "gfx.h"
#include "input.h"

/* ----------------------------------------------------------------- gfx */

void gfx_setup(void) { }
void gfx_apply_render_scale(int pct) { (void)pct; }
int gfx_window_width(void) { return 854; }
int gfx_window_height(void) { return 480; }
void gfx_update_light(float daytime, const float* light_lookup) {
	(void)daytime;
	(void)light_lookup;
}
float gfx_lookup_light(uint8_t light) {
	(void)light;
	return 1.0F;
}
void gfx_finish(bool vsync) { (void)vsync; }
void gfx_flip_buffers(float* gpu_wait, float* vsync_wait) {
	if(gpu_wait)
		*gpu_wait = 0.0F;
	if(vsync_wait)
		*vsync_wait = 0.0F;
}
void gfx_bind_texture(struct tex_gfx* tex) { (void)tex; }
void gfx_bind_texture_virtual(struct tex_gfx* tex) { (void)tex; }
void gfx_bind_texture_pixels(struct tex_gfx* tex) { (void)tex; }
void gfx_set_block_atlas_size(size_t atlas_size) { (void)atlas_size; }
void gfx_clear_buffers(uint8_t r, uint8_t g, uint8_t b) {
	(void)r;
	(void)g;
	(void)b;
}
int gfx_width(void) { return 854; }
int gfx_height(void) { return 480; }
int gfx_gui_width(void) { return 854; }
int gfx_gui_height(void) { return 480; }
void gfx_pointer_to_gui(float* x, float* y) {
	(void)x;
	(void)y;
}
void gfx_crosshair(struct tex_gfx* tex, int x, int y, int tx, int ty, int sx,
				   int sy, int width, int height) {
	(void)tex; (void)x; (void)y; (void)tx; (void)ty; (void)sx; (void)sy;
	(void)width; (void)height;
}
void gfx_copy_framebuffer(uint8_t* dest, size_t* width, size_t* height) {
	(void)dest;
	if(width)
		*width = 0;
	if(height)
		*height = 0;
}
void gfx_copy_world_framebuffer(uint8_t* dest, size_t* width, size_t* height) {
	gfx_copy_framebuffer(dest, width, height);
}
void gfx_begin_panorama_capture(int scale) { (void)scale; }
void gfx_end_panorama_capture(void) { }
void gfx_matrix_projection(mat4 proj, bool is_perspective) {
	(void)proj;
	(void)is_perspective;
}
void gfx_matrix_modelview(mat4 mv) { (void)mv; }
void gfx_matrix_texture(bool enable, mat4 tex) {
	(void)enable;
	(void)tex;
}
void gfx_mode_world(void) { }
void gfx_mode_gui(void) { }
void gfx_mode_gui_viewport(uint32_t width, uint32_t height) {
	(void)width;
	(void)height;
}
void gfx_viewport(int32_t x, int32_t y, int32_t width, int32_t height) {
	(void)x; (void)y; (void)width; (void)height;
}
void gfx_viewport_reset(void) { }
void gfx_fog_color(uint8_t r, uint8_t g, uint8_t b) {
	(void)r;
	(void)g;
	(void)b;
}
void gfx_fog_pos(float dx, float dz, float distance) {
	(void)dx;
	(void)dz;
	(void)distance;
}
void gfx_fog(bool enable) { (void)enable; }
void gfx_blending(enum gfx_blend mode) { (void)mode; }
void gfx_alpha_test(bool enable) { (void)enable; }
void gfx_write_buffers(bool color, bool depth, bool depth_test) {
	(void)color;
	(void)depth;
	(void)depth_test;
}
void gfx_depth_range(float depth_near, float depth_far) {
	(void)depth_near;
	(void)depth_far;
}
void gfx_depth_func(enum depth_func func) { (void)func; }
void gfx_texture(bool enable) { (void)enable; }
void gfx_lighting(bool enable) { (void)enable; }
void gfx_hurt_flash(float amount) { (void)amount; }
void gfx_cull_func(enum cull_func func) { (void)func; }
void gfx_scissor(bool enable, uint32_t x, uint32_t y, uint32_t width,
				 uint32_t height) {
	(void)enable; (void)x; (void)y; (void)width; (void)height;
}
void gfx_draw_lines(size_t vertex_count, const int16_t* vertices,
					const uint8_t* colors) {
	(void)vertex_count;
	(void)vertices;
	(void)colors;
}
void gfx_draw_quads(size_t vertex_count, const int16_t* vertices,
					const uint8_t* colors, const uint16_t* texcoords) {
	(void)vertex_count;
	(void)vertices;
	(void)colors;
	(void)texcoords;
}
void gfx_draw_quads_flt(size_t vertex_count, const float* vertices,
						const uint8_t* colors, const float* texcoords) {
	(void)vertex_count;
	(void)vertices;
	(void)colors;
	(void)texcoords;
}

/* -------------------------------------------------------------- textures */

/* like platform/pc/texture.c without the OpenGL upload; the pixel data is
 * kept so tex_gfx_lookup() works */
void tex_init_pre(void) { }

void tex_gfx_load(struct tex_gfx* tex, void* img, size_t width, size_t height,
				  enum tex_format type, bool linear) {
	(void)linear;
	tex->fmt = type;
	tex->data = img;
	tex->width = width;
	tex->height = height;
}

void tex_gfx_wrap_mode(struct tex_gfx* tex, bool repeat) {
	(void)tex;
	(void)repeat;
}

void tex_gfx_bind(struct tex_gfx* tex, int slot) {
	(void)tex;
	(void)slot;
}

void tex_gfx_lookup(struct tex_gfx* tex, int x, int y, uint8_t* color) {
	memcpy(color,
		   tex->data
			   + (((unsigned int)x % tex->width)
				  + ((unsigned int)y % tex->height) * tex->width)
				   * 4,
		   4);
}

/* -------------------------------------------------------- display lists */

void displaylist_init(struct displaylist* l, size_t vertices,
					  size_t vertex_size) {
	(void)vertices;
	(void)vertex_size;
	if(l)
		memset(l, 0, sizeof(*l));
}
void displaylist_destroy(struct displaylist* l) { (void)l; }
void displaylist_reset(struct displaylist* l) { (void)l; }
void displaylist_finalize(struct displaylist* l, uint16_t vtxcnt) {
	(void)l;
	(void)vtxcnt;
}
void displaylist_render(struct displaylist* l) { (void)l; }
void displaylist_render_immediate(struct displaylist* l, uint16_t vtxcnt) {
	(void)l;
	(void)vtxcnt;
}
void displaylist_pos(struct displaylist* l, int16_t x, int16_t y, int16_t z) {
	(void)l; (void)x; (void)y; (void)z;
}
void displaylist_color(struct displaylist* l, uint8_t index) {
	(void)l;
	(void)index;
}
void displaylist_texcoord(struct displaylist* l, uint16_t s, uint16_t t) {
	(void)l;
	(void)s;
	(void)t;
}

/* ---------------------------------------------------------------- input */

void input_init(void) { }
void input_poll(void) { }
int input_mouse_wheel_delta(void) { return 0; }
void input_mouse_wheel_event(double yoffset) { (void)yoffset; }
bool input_symbol(enum input_button b, int* symbol, int* symbol_help,
				  enum input_category* category, int player) {
	(void)b; (void)symbol; (void)symbol_help; (void)category; (void)player;
	return false;
}
bool input_pressed(enum input_button b, int player) {
	(void)b;
	(void)player;
	return false;
}
bool input_released(enum input_button b, int player) {
	(void)b;
	(void)player;
	return false;
}
bool input_held(enum input_button b, int player) {
	(void)b;
	(void)player;
	return false;
}
bool input_joystick(float dt, float* x, float* y, int player) {
	(void)dt; (void)x; (void)y; (void)player;
	return false;
}
void input_pointer_enable(bool enable) { (void)enable; }
bool input_pointer(float* x, float* y, float* angle, int player) {
	(void)x; (void)y; (void)angle; (void)player;
	return false;
}
int which_controller(int chan) {
	(void)chan;
	return 0;
}
bool rinput_pressed(enum input_button b, int player) {
	(void)b;
	(void)player;
	return false;
}

/* PC window / input loop (platform/pc/pc_input.c) */
void pc_init(void) { }
void pc_update(void) { }

/* ---------------------------------------------------------------- sound */

void sound_init(void) { }
bool sound_play_bg(enum mp3_sound sound[16]) {
	(void)sound;
	return false;
}
bool sound_play(enum pcm_sound sound) {
	(void)sound;
	return false;
}
bool sound_play_at(enum pcm_sound sound, float wx, float wy, float wz) {
	(void)sound; (void)wx; (void)wy; (void)wz;
	return false;
}
bool sound_play_at_vol(enum pcm_sound sound, float wx, float wy, float wz,
					   float vol_scale) {
	(void)sound; (void)wx; (void)wy; (void)wz; (void)vol_scale;
	return false;
}
bool sound_play_at_pitch(enum pcm_sound sound, float wx, float wy, float wz,
						 float vol_scale, float pitch) {
	(void)sound; (void)wx; (void)wy; (void)wz; (void)vol_scale; (void)pitch;
	return false;
}
void sound_stop_bg(void) { }
void sound_stop_effects(void) { }
void sound_resume_bg(void) { }
void sound_set_volume_bg(float volume) { (void)volume; }
void sound_update(void) { }

#else
/* only part of the dedicated server build */
typedef int headless_stubs_unused;
#endif /* CAVEX_HEADLESS */
