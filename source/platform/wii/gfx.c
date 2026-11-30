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

#include <assert.h>
#include <gccore.h>
#include <malloc.h>
#include <math.h>
#include <string.h>
#include <ogc/machine/processor.h> /* _CPU_ISR_Disable/Restore */

#include "../../graphics/texture_atlas.h"
#include "../../util.h"
#include "../gfx.h"
#include "../texture.h"

#define FIFO_SIZE (256 * 1024)

/*static*/ GXRModeObj* screenMode; // TODO: rename
static void* frameBuffer[3];
static mqmsg_t frame = NULL;
static mqbox_t frame_draw;
static mqbox_t frame_empty;
static void* fifoBuffer = NULL;
static uint8_t colors[256 * 3] ATTRIBUTE_ALIGN(32);

static bool gfx_matrix_texture_prev = false;
static bool gfx_fog_prev = false;

static uint32_t gfx_depth_last = GX_TRUE;
static uint32_t gfx_depth_test_last = GX_TRUE;
static uint32_t gfx_depth_func_last = GX_LEQUAL;

static int gfx_screen_width = 802;
/* GX texture coordinates are fixed-point.  Keep the source-space divisor for
 * both axes so non-power-of-two textures (for example the 780x560 creative
 * inventory) can be converted to the fixed-point range exactly. */
static float gfx_texcoord_div_x = 256.0f;
static float gfx_texcoord_div_y = 256.0f;
/* signed: the split-screen cover viewport can have a negative origin */
static int current_vp_x = 0;
static int current_vp_y = 0;
static int current_vp_w = 0;
static int current_vp_h = 0;

// Forward declarations (C99 forbids implicit function declarations).
void gfx_set_texcoord_div(float div);

/* Fuer Overlay-Module: den vom Host initialisierten Grafik-Kontext herausgeben.
   Als void*, damit gfx.h keine GX-Header braucht. */
void* gfx_wii_screenmode(void) {
	return screenMode;
}
void* gfx_wii_backbuffer(void) {
	return frame;
}

static void gfx_apply_texcoord_frac(uint8_t frac) {
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_U16, frac); // Block-Pfad: U16 erlaubt >256er-Atlas
	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_TEX0, GX_TEX_ST, GX_U16, frac); // GUI-Quads: frac muss zur gebundenen Textur passen (z.B. 512er-Atlas in gutil_bg)
	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX0, GX_TEX_ST, GX_U8, frac);
}

/* Use the next fixed-point precision that can represent the complete texture.
 * Pixel coordinates are scaled separately in gfx_draw_quads(). */
static uint8_t gfx_frac_for_width(uint32_t w) {
	uint8_t f = 0;
	while((1u << f) < w && f < 15)
		f++;
	return f;
}

/*static void* thread_vsync(void* user) {
	void* current_frame = NULL;

	while(1) {
		mqmsg_t input_frame;
		MQ_Receive(frame_draw, &input_frame, MQ_MSG_BLOCK);

		VIDEO_SetNextFramebuffer(input_frame);
		VIDEO_Flush();

		if(current_frame)
			MQ_Send(frame_empty, current_frame, MQ_MSG_BLOCK);

		current_frame = input_frame;

		VIDEO_WaitVSync();
	}

	return NULL;
}*/

static volatile mqmsg_t current_frame = NULL;

static void copy_buffers(u32 cnt) {
	mqmsg_t input_frame;

	if(MQ_Receive(frame_draw, &input_frame, MQ_MSG_NOBLOCK)) {
		VIDEO_SetNextFramebuffer(input_frame);
		VIDEO_Flush();

		if(current_frame)
			MQ_Send(frame_empty, current_frame, MQ_MSG_BLOCK);

		current_frame = input_frame;
	}
}

int gfx_width() {
	return gfx_screen_width;
}

int gfx_height() {
	return 480;
}

int gfx_gui_width(void) {
	return gfx_width();
}

int gfx_gui_height(void) {
	return gfx_height();
}

int gfx_window_width(void)  { return gfx_width();  }
int gfx_window_height(void) { return gfx_height(); }


void gfx_pointer_to_gui(float* x, float* y) {
	/* Wii: the IR pointer is already in screen/GUI space */
	(void)x;
	(void)y;
}

void gfx_crosshair(struct tex_gfx* tex, int x, int y, int tx, int ty, int sx,
				   int sy, int width, int height) {
	/* Wii draws the crosshair directly with MODE_INVERT (single framebuffer) */
	(void)tex;
	(void)x;
	(void)y;
	(void)tx;
	(void)ty;
	(void)sx;
	(void)sy;
	(void)width;
	(void)height;
}

void gfx_setup() {
	VIDEO_Init();
	screenMode = VIDEO_GetPreferredMode(NULL);
	frameBuffer[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(screenMode));
	frameBuffer[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(screenMode));
	frameBuffer[2] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(screenMode));

	MQ_Init(&frame_draw, 3);
	MQ_Init(&frame_empty, 3);

	MQ_Send(frame_empty, frameBuffer[0], MQ_MSG_BLOCK);
	MQ_Send(frame_empty, frameBuffer[1], MQ_MSG_BLOCK);
	frame = frameBuffer[2];

	if(CONF_GetAspectRatio() == CONF_ASPECT_16_9) {
		screenMode->viWidth = 678;
		gfx_screen_width = 802;
	} else {
		screenMode->viWidth = 672;
		gfx_screen_width = 640;
	}

	if(VIDEO_GetCurrentTvMode() == VI_PAL
	   || VIDEO_GetCurrentTvMode() == VI_MPAL) {
		screenMode->viXOrigin = (VI_MAX_WIDTH_PAL - screenMode->viWidth) / 2;
	} else {
		screenMode->viXOrigin = (VI_MAX_WIDTH_NTSC - screenMode->viWidth) / 2;
	}

	s8 hoffset = 0;
	CONF_GetDisplayOffsetH(&hoffset);
	screenMode->viXOrigin += hoffset;

	VIDEO_Configure(screenMode);
	VIDEO_SetNextFramebuffer(frameBuffer[0]);
	VIDEO_SetPreRetraceCallback(copy_buffers);
	VIDEO_SetBlack(false);
	VIDEO_Flush();

	fifoBuffer = MEM_K0_TO_K1(memalign(32, FIFO_SIZE));
	memset(fifoBuffer, 0, FIFO_SIZE);

	GX_Init(fifoBuffer, FIFO_SIZE);
	gfx_clear_buffers(255, 255, 255);
	GX_SetViewport(0, 0, screenMode->fbWidth, screenMode->efbHeight, 0, 1);
	current_vp_x = 0;
	current_vp_y = 0;
	current_vp_w = screenMode->fbWidth;
	current_vp_h = screenMode->efbHeight;
	GX_SetDispCopyYScale(
		GX_GetYScaleFactor(screenMode->efbHeight, screenMode->xfbHeight));
	GX_SetScissor(0, 0, screenMode->fbWidth, screenMode->efbHeight);
	GX_SetDispCopySrc(0, 0, screenMode->fbWidth, screenMode->efbHeight);
	GX_SetDispCopyDst(screenMode->fbWidth, screenMode->xfbHeight);
	GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);
	GX_SetFieldMode(screenMode->field_rendering,
					((screenMode->viHeight == 2 * screenMode->xfbHeight) ?
						 GX_ENABLE :
						 GX_DISABLE));

	GX_SetCullMode(GX_CULL_BACK);
	GX_CopyDisp(frameBuffer[0], GX_TRUE);
	GX_SetDispCopyGamma(GX_GM_1_0);

	GX_InvalidateTexAll();
	GX_ClearVtxDesc();
	GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
	GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);
	GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);

	// blocks
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_S16, 8);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGB, GX_RGB8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_U16, 8); // Block-Pfad: U16 (frac wird per gfx_set_*_div gesetzt)

	// entities, particles
	GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);

	// gui, font drawing
	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_POS, GX_POS_XYZ, GX_S16, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_TEX0, GX_TEX_ST, GX_U16, 8);

	// blocks etc with direct color
	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_POS, GX_POS_XYZ, GX_S16, 8);
	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX0, GX_TEX_ST, GX_U8, 8);

	GX_SetArray(GX_VA_CLR0, colors, 3 * sizeof(uint8_t));
	GX_SetNumChans(1);
	GX_SetNumTexGens(1);
	GX_SetNumTevStages(1);
	gfx_texture(true);
	gfx_alpha_test(true);

	tex_init();
	gfx_bind_texture(&texture_terrain);
	tex_gfx_bind(&texture_fog, GX_TEXMAP1);

	GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX1);
	GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);

	GX_SetLineWidth(12, GX_TO_ZERO);

	GX_DrawDone();
}

/* Stellt CavEX' GX/Video nach einer Python-Uebernahme (rendering_adopt) wieder
   her. Python macht ein eigenes GX_Init (fremder FIFO) und uebernimmt die
   Videoausgabe -> danach zeichnet CavEX in einen unsichtbaren Zustand. Hier
   wird die GX-Pipeline auf CavEX' FIFO zurueckgesetzt und neu konfiguriert
   (wie in gfx_setup, aber OHNE VIDEO_Init/Framebuffer-Alloc/MQ/tex_init --
   die sind einmalig und bleiben gueltig). */
extern void sdlog(const char *msg);

void gfx_wii_restore(void) {
	/* Frame-Pipeline auf definierten Zustand zuruecksetzen. Nach Pythons
	   Video-Uebernahme kann frame_empty leer sein -> gfx_flip_buffers wuerde
	   in MQ_Receive(frame_empty, BLOCK) ewig haengen (eingefrorenes Menue).
	   IRQ aus, damit copy_buffers (VI-Retrace-Callback) nicht dazwischenfunkt. */
	{
		u32 level;
		mqmsg_t tmp;
		_CPU_ISR_Disable(level);
		current_frame = NULL;
		while(MQ_Receive(frame_draw, &tmp, MQ_MSG_NOBLOCK)) { }
		while(MQ_Receive(frame_empty, &tmp, MQ_MSG_NOBLOCK)) { }
		MQ_Send(frame_empty, frameBuffer[0], MQ_MSG_BLOCK);
		MQ_Send(frame_empty, frameBuffer[1], MQ_MSG_BLOCK);
		frame = frameBuffer[2];
		_CPU_ISR_Restore(level);
	}
	/* Video-Ausgabe wieder auf CavEX' Pipeline (Callback ggf. neu setzen). */
	VIDEO_SetPreRetraceCallback(copy_buffers);
	VIDEO_SetNextFramebuffer(frameBuffer[0]);
	VIDEO_Flush();
	/* KEIN GX_Init! Der GP blieb die ganze Zeit auf CavEX' FIFO (Python macht
	   kein GX_Init mehr) -> nur den GX-State neu setzen. Ein GX_Init hier
	   wuerde den GP-Finish-Mechanismus stoeren -> GX_WaitDrawDone haengt. */
	gfx_clear_buffers(255, 255, 255);
	GX_SetViewport(0, 0, screenMode->fbWidth, screenMode->efbHeight, 0, 1);
	current_vp_x = 0;
	current_vp_y = 0;
	current_vp_w = screenMode->fbWidth;
	current_vp_h = screenMode->efbHeight;
	GX_SetDispCopyYScale(
		GX_GetYScaleFactor(screenMode->efbHeight, screenMode->xfbHeight));
	GX_SetScissor(0, 0, screenMode->fbWidth, screenMode->efbHeight);
	GX_SetDispCopySrc(0, 0, screenMode->fbWidth, screenMode->efbHeight);
	GX_SetDispCopyDst(screenMode->fbWidth, screenMode->xfbHeight);
	GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);
	GX_SetFieldMode(screenMode->field_rendering,
					((screenMode->viHeight == 2 * screenMode->xfbHeight) ?
						 GX_ENABLE :
						 GX_DISABLE));

	GX_SetCullMode(GX_CULL_BACK);
	GX_CopyDisp(frameBuffer[0], GX_TRUE);
	GX_SetDispCopyGamma(GX_GM_1_0);

	GX_InvalidateTexAll();
	GX_ClearVtxDesc();
	GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
	GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX8);
	GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);

	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_S16, 8);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGB, GX_RGB8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_U16, 8);

	GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT1, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);

	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_POS, GX_POS_XYZ, GX_S16, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT2, GX_VA_TEX0, GX_TEX_ST, GX_U16, 8);

	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_POS, GX_POS_XYZ, GX_S16, 8);
	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
	GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX0, GX_TEX_ST, GX_U8, 8);

	GX_SetArray(GX_VA_CLR0, colors, 3 * sizeof(uint8_t));
	GX_SetNumChans(1);
	GX_SetNumTexGens(1);
	GX_SetNumTevStages(1);
	gfx_texture(true);
	gfx_alpha_test(true);

	/* Texturen NICHT neu laden (tex_init) -- nur die vorhandenen rebinden. */
	gfx_bind_texture(&texture_terrain);
	tex_gfx_bind(&texture_fog, GX_TEXMAP1);

	GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX1);
	GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);

	GX_SetLineWidth(12, GX_TO_ZERO);

	/* Nur flushen (nicht-blockierend). Ein blockierendes GX_DrawDone haengt
	   hier nach Pythons GX-Nutzung. Die eigentliche GPU-Sync macht der normale
	   Loop (gfx_finish: GX_SetDrawDone, gfx_flip_buffers: GX_WaitDrawDone). */
	GX_Flush();
}

void gfx_update_light(float daytime, const float* light_lookup) {
	assert(daytime > -GLM_FLT_EPSILON && daytime < 1.0F + GLM_FLT_EPSILON
		   && light_lookup);

	for(int sky = 0; sky < 16; sky++) {
		for(int torch = 0; torch < 16; torch++) {
			uint8_t gray
				= roundf(fmaxf(light_lookup[torch], light_lookup[sky] * daytime)
						 * 255.0F);
			colors[(torch * 16 + sky) * 3 + 0] = gray;
			colors[(torch * 16 + sky) * 3 + 1] = gray;
			colors[(torch * 16 + sky) * 3 + 2] = gray;
		}
	}

	DCStoreRange(colors, sizeof(colors));
	GX_InvVtxCache();
}

float gfx_lookup_light(uint8_t light) {
	return (float)colors[light * 3] / 255.0F;
}

void gfx_clear_buffers(uint8_t r, uint8_t g, uint8_t b) {
	GX_SetCopyClear((GXColor) {r, g, b, 255}, GX_MAX_Z24);
}

void gfx_finish(bool vsync) {
	assert(frame);

	GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
	GX_SetColorUpdate(GX_TRUE);
	GX_CopyDisp(frame, GX_TRUE);
	GX_SetDrawDone();

	if(!vsync) {
		GX_WaitDrawDone();
		VIDEO_SetNextFramebuffer(frame);
		VIDEO_Flush();
	}
}

void gfx_flip_buffers(float* gpu_wait, float* vsync_wait) {
	assert(frame);

	ptime_t gpu_wait_start = time_get();
	GX_WaitDrawDone();
	ptime_t gpu_wait_end = time_get();

	MQ_Send(frame_draw, frame, MQ_MSG_BLOCK);
	MQ_Receive(frame_empty, &frame, MQ_MSG_BLOCK);

	if(vsync_wait)
		*vsync_wait = time_diff_s(gpu_wait_end, time_get());
	if(gpu_wait)
		*gpu_wait = time_diff_s(gpu_wait_start, gpu_wait_end);
}

void gfx_bind_texture(struct tex_gfx* tex) {
	assert(tex);
	tex_gfx_bind(tex, GX_TEXMAP0);
	gfx_texcoord_div_x = tex->width > 0 ? (float)tex->width : 256.0f;
	gfx_texcoord_div_y = tex->height > 0 ? (float)tex->height : 256.0f;
	uint32_t max_dim = tex->width > tex->height ? tex->width : tex->height;
	gfx_apply_texcoord_frac(gfx_frac_for_width(max_dim));
}

void gfx_set_block_atlas_size(size_t atlas_size) {
	gfx_apply_texcoord_frac(gfx_frac_for_width((uint32_t)atlas_size));
}

void gfx_bind_texture_virtual(struct tex_gfx* tex) {
	assert(tex);
	tex_gfx_bind(tex, GX_TEXMAP0);
	gfx_set_texcoord_div(256.0f);
}

void gfx_bind_texture_pixels(struct tex_gfx* tex) {
	gfx_bind_texture(tex);
}

float gfx_get_texcoord_div(void) {
	return gfx_texcoord_div_x;
}

void gfx_set_texcoord_div(float div) {
	gfx_texcoord_div_x = (div > 0.0f) ? div : 256.0f;
	gfx_texcoord_div_y = gfx_texcoord_div_x;
	gfx_apply_texcoord_frac(
		gfx_frac_for_width((uint32_t)gfx_texcoord_div_x));
}

void gfx_copy_framebuffer(uint8_t* dest, size_t* width, size_t* height) {
	assert(width && height);

	*width = screenMode->fbWidth;
	*height = screenMode->efbHeight;

	if(!dest)
		return;

	size_t length
		= GX_GetTexBufferSize(*width, *height, GX_TF_RGBA8, GX_FALSE, 0);
	uint8_t* buffer = memalign(32, length);

	if(!buffer)
		return;

	GX_SetTexCopySrc(0, 0, *width, *height);
	GX_SetTexCopyDst(*width, *height, GX_TF_RGBA8, GX_FALSE);
	GX_CopyTex(buffer, GX_FALSE);
	GX_PixModeSync();
	GX_SetDrawDone();
	DCInvalidateRange(buffer, length);
	GX_WaitDrawDone();

	uint8_t* src = buffer;

	for(size_t y = 0; y < *height; y += 4) {
		for(size_t x = 0; x < *width; x += 4) {
			for(size_t by = 0; by < 4; by++) {
				for(size_t bx = 0; bx < 4; bx++) {
					uint8_t* col = dest + (x + bx + (y + by) * (*width)) * 4;
					col[3] = *(src++);
					col[0] = *(src++);
				}
			}

			for(size_t by = 0; by < 4; by++) {
				for(size_t bx = 0; bx < 4; bx++) {
					uint8_t* col = dest + (x + bx + (y + by) * (*width)) * 4;
					col[1] = *(src++);
					col[2] = *(src++);
				}
			}
		}
	}

	free(buffer);
}

void gfx_copy_world_framebuffer(uint8_t* dest, size_t* width, size_t* height) {
	assert(width && height);

	int x = current_vp_x;
	int y = current_vp_y;
	int w = current_vp_w;
	int h = current_vp_h;

	if(w <= 0 || h <= 0) {
		x = 0;
		y = 0;
		w = screenMode->fbWidth;
		h = screenMode->efbHeight;
	}
	if(x < 0) {
		w += x;
		x = 0;
	}
	if(y < 0) {
		h += y;
		y = 0;
	}
	if(x + w > screenMode->fbWidth)
		w = screenMode->fbWidth - x;
	if(y + h > screenMode->efbHeight)
		h = screenMode->efbHeight - y;
	if(w < 0)
		w = 0;
	if(h < 0)
		h = 0;

	*width = (size_t)w;
	*height = (size_t)h;

	if(!dest)
		return;

	size_t length = GX_GetTexBufferSize(*width, *height, GX_TF_RGBA8, GX_FALSE, 0);
	uint8_t* buffer = memalign(32, length);

	if(!buffer)
		return;

	GX_SetTexCopySrc(x, y, *width, *height);
	GX_SetTexCopyDst(*width, *height, GX_TF_RGBA8, GX_FALSE);
	GX_CopyTex(buffer, GX_FALSE);
	GX_PixModeSync();
	GX_SetDrawDone();
	DCInvalidateRange(buffer, length);
	GX_WaitDrawDone();

	uint8_t* src = buffer;

	for(size_t y = 0; y < *height; y += 4) {
		for(size_t x = 0; x < *width; x += 4) {
			for(size_t by = 0; by < 4; by++) {
				for(size_t bx = 0; bx < 4; bx++) {
					uint8_t* col = dest + (x + bx + (y + by) * (*width)) * 4;
					col[3] = *(src++);
					col[0] = *(src++);
				}
			}

			for(size_t by = 0; by < 4; by++) {
				for(size_t bx = 0; bx < 4; bx++) {
					uint8_t* col = dest + (x + bx + (y + by) * (*width)) * 4;
					col[1] = *(src++);
					col[2] = *(src++);
				}
			}
		}
	}

	free(buffer);
}

void gfx_begin_panorama_capture(int size) {
	(void)size;
}

void gfx_end_panorama_capture(void) {
}

void gfx_mode_world() {
	/* GUI-/Sky-Renderpfade dürfen keine aktive Texturmatrix in den
	 * Terrain-Pass übernehmen. */
	gfx_matrix_texture(false, NULL);
	gfx_write_buffers(true, true, true);
}

void gfx_mode_gui() {
	gfx_fog(false);

	Mtx44 projection;

	guOrtho(projection, 0, gfx_height(), 0, gfx_width(), -256, 256);
	GX_LoadProjectionMtx(projection, GX_ORTHOGRAPHIC);
	gfx_matrix_modelview(GLM_MAT4_IDENTITY);

	gfx_lighting(false);
	gfx_blending(MODE_BLEND);
	gfx_alpha_test(true);
	gfx_write_buffers(true, false, false);
}

void gfx_mode_gui_viewport(uint32_t width, uint32_t height) {
	gfx_fog(false);

	Mtx44 projection;

	guOrtho(projection, 0, (f32)height, 0, (f32)width, -256, 256);
	GX_LoadProjectionMtx(projection, GX_ORTHOGRAPHIC);
	gfx_matrix_modelview(GLM_MAT4_IDENTITY);

	gfx_lighting(false);
	gfx_blending(MODE_BLEND);
	gfx_alpha_test(true);
	gfx_write_buffers(true, false, false);
}

void gfx_viewport(int32_t x, int32_t y, int32_t width, int32_t height) {
	float scale_x = (float)screenMode->fbWidth / (float)gfx_width();
	float scale_y = (float)screenMode->efbHeight / (float)gfx_height();
	int phys_x = (int)lroundf((float)x * scale_x);
	int phys_y = (int)lroundf((float)y * scale_y);
	int phys_w = (int)lroundf((float)width * scale_x);
	int phys_h = (int)lroundf((float)height * scale_y);

	current_vp_x = phys_x;
	current_vp_y = phys_y;
	current_vp_w = phys_w;
	current_vp_h = phys_h;
	/* The origin may be negative for the split-screen cover viewport (the top
	 * player's full-screen view is centered on its strip, so it starts above
	 * the EFB). GX_SetViewport takes f32 and handles that. */
	GX_SetViewport((f32)phys_x, (f32)phys_y, (f32)phys_w, (f32)phys_h, 0.0f,
	               1.0f);
	/* GX_SetScissor takes unsigned EFB pixels, so a negative origin must be
	 * clamped (and the width/height shrunk by the clipped amount). The caller
	 * usually sets the real per-player scissor via gfx_scissor() right after;
	 * this keeps GX from ever seeing a wrapped negative in the meantime. */
	int sx = phys_x < 0 ? 0 : phys_x;
	int sy = phys_y < 0 ? 0 : phys_y;
	int sw = phys_x < 0 ? phys_w + phys_x : phys_w;
	int sh = phys_y < 0 ? phys_h + phys_y : phys_h;
	if(sw < 0)
		sw = 0;
	if(sh < 0)
		sh = 0;
	GX_SetScissor(sx, sy, sw, sh);
}

void gfx_viewport_reset(void) {
	current_vp_x = 0;
	current_vp_y = 0;
	current_vp_w = screenMode->fbWidth;
	current_vp_h = screenMode->efbHeight;
	GX_SetViewport(0.0f, 0.0f, (f32)screenMode->fbWidth,
	               (f32)screenMode->efbHeight, 0.0f, 1.0f);
	GX_SetScissor(0, 0, screenMode->fbWidth, screenMode->efbHeight);
}

void gfx_matrix_projection(mat4 proj, bool is_perspective) {
	assert(proj);

	mat4 convert;
	glm_translate_make(convert, (vec3) {0, 0, -1});
	convert[3][3] = 2.0F;
	glm_mat4_mul(convert, proj, convert);
	glm_mat4_transpose(convert);

	GX_LoadProjectionMtx(convert,
						 is_perspective ? GX_PERSPECTIVE : GX_ORTHOGRAPHIC);
}

void gfx_matrix_modelview(mat4 mv) {
	assert(mv);

	mat4 convert;
	glm_mat4_transpose_to(mv, convert);
	GX_LoadPosMtxImm(convert, GX_PNMTX0);
}

void gfx_matrix_texture(bool enable, mat4 tex) {
	if(enable) {
		assert(tex);

		mat4 convert;
		glm_mat4_transpose_to(tex, convert);
		GX_LoadTexMtxImm(convert, GX_TEXMTX0, GX_MTX2x4);
	}

	if(enable != gfx_matrix_texture_prev)
		GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0,
						  enable ? GX_TEXMTX0 : GX_IDENTITY);
	gfx_matrix_texture_prev = enable;
}

void gfx_fog_color(uint8_t r, uint8_t g, uint8_t b) {
	GX_SetTevColor(GX_TEVREG0, (GXColor) {r, g, b, 255});
}

void gfx_fog_pos(float dx, float dz, float distance) {
	assert(distance > 0);

	if(gfx_fog_prev) {
		float dist = 1.0F / (distance * 2.0F);
		GX_LoadTexMtxImm((mat4) {{dist, 0, 0, dx * dist + 0.5F},
								 {0, 0, dist, dz * dist + 0.5F},
								 {0, 0, 0, 0},
								 {0, 0, 0, 1}},
						 GX_TEXMTX1, GX_MTX2x4);
	}
}

void gfx_fog(bool enable) {
	if(enable != gfx_fog_prev) {
		GX_SetNumTexGens(enable ? 2 : 1);
		GX_SetNumTevStages(enable ? 2 : 1);

		if(enable) {
			GX_SetTevOp(GX_TEVSTAGE1, GX_DECAL);
			GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR0A0);
			GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_C0, GX_CC_TEXA,
							 GX_CC_ZERO);
		}
	}

	gfx_fog_prev = enable;
}

void gfx_blending(enum gfx_blend mode) {
	switch(mode) {
		case MODE_BLEND:
			GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA,
							GX_LO_NOOP);
			break;
		case MODE_BLEND2:
			GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_ONE, GX_LO_NOOP);
			break;
		case MODE_BLEND3:
			GX_SetBlendMode(GX_BM_BLEND, GX_BL_DSTCLR, GX_BL_SRCCLR,
							GX_LO_NOOP);
			break;
		case MODE_INVERT:
			GX_SetBlendMode(GX_BM_LOGIC, GX_BL_ZERO, GX_BL_ZERO, GX_LO_INV);
			break;
		case MODE_OFF:
			GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_NOOP);
			break;
	}
}

void gfx_alpha_test(bool enable) {
	if(enable) {
		GX_SetAlphaCompare(GX_GEQUAL, 16, GX_AOP_AND, GX_ALWAYS, 0);
		GX_SetZCompLoc(GX_FALSE);
	} else {
		GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0);
		GX_SetZCompLoc(GX_TRUE);
	}
}

void gfx_write_buffers(bool color, bool depth, bool depth_test) {
	GX_SetColorUpdate(color ? GX_TRUE : GX_FALSE);

	gfx_depth_last = depth ? GX_TRUE : GX_FALSE;
	gfx_depth_test_last = depth_test ? GX_TRUE : GX_FALSE;

	GX_SetZMode(gfx_depth_test_last, gfx_depth_func_last, gfx_depth_last);
}

void gfx_depth_range(float near, float far) {
	GX_SetViewport((f32)current_vp_x, (f32)current_vp_y, (f32)current_vp_w,
				   (f32)current_vp_h, near, far);
}

void gfx_depth_func(enum depth_func func) {
	switch(func) {
		default:
		case MODE_LEQUAL: gfx_depth_func_last = GX_LEQUAL; break;
		case MODE_EQUAL: gfx_depth_func_last = GX_EQUAL; break;
	}

	GX_SetZMode(gfx_depth_test_last, gfx_depth_func_last, gfx_depth_last);
}

void gfx_texture(bool enable) {
	GX_SetTevOp(GX_TEVSTAGE0, enable ? GX_MODULATE : GX_PASSCLR);
}

void gfx_lighting(bool enable) {
	GX_SetVtxDesc(GX_VA_CLR0, enable ? GX_INDEX8 : GX_DIRECT);
}

void gfx_hurt_flash(float amount) {
	static uint8_t colors_hurt[256 * 3] ATTRIBUTE_ALIGN(32);

	if(amount <= 0.0F) {
		GX_SetArray(GX_VA_CLR0, colors, 3 * sizeof(uint8_t));
		return;
	}

	if(amount > 1.0F)
		amount = 1.0F;

	/* Same light table, but pushed towards red. */
	for(int k = 0; k < 256; k++) {
		int gray = colors[k * 3];
		int r = gray + (int)(amount * 110.0F);
		colors_hurt[k * 3 + 0] = r > 255 ? 255 : r;
		colors_hurt[k * 3 + 1] = gray * (1.0F - amount * 0.75F);
		colors_hurt[k * 3 + 2] = gray * (1.0F - amount * 0.75F);
	}

	DCStoreRange(colors_hurt, sizeof(colors_hurt));
	GX_InvVtxCache();
	GX_SetArray(GX_VA_CLR0, colors_hurt, 3 * sizeof(uint8_t));
}

void gfx_cull_func(enum cull_func func) {
	switch(func) {
		case MODE_NONE: GX_SetCullMode(GX_CULL_NONE); break;
		case MODE_BACK: GX_SetCullMode(GX_CULL_BACK); break;
		case MODE_FRONT: GX_SetCullMode(GX_CULL_FRONT); break;
	}
}

void gfx_scissor(bool enable, uint32_t x, uint32_t y, uint32_t width,
				 uint32_t height) {
	if(enable) {
		GX_SetScissor(x, y, width, height);
	} else {
		GX_SetScissor(0, 0, 0x3FF, 0x3FF);
	}
}

void gfx_draw_lines(size_t vertex_count, const int16_t* vertices,
					const uint8_t* colors) {
	assert(vertices && colors);

	GX_Begin(GX_LINES, GX_VTXFMT3, vertex_count);

	for(size_t k = 0; k < vertex_count; k++) {
		GX_Position3s16(vertices[k * 3 + 0], vertices[k * 3 + 1],
						vertices[k * 3 + 2]);
		GX_Color4u8(colors[k * 4 + 0], colors[k * 4 + 1], colors[k * 4 + 2],
					colors[k * 4 + 3]);
		GX_TexCoord2u8(0, 0);
	}

	GX_End();
}

void gfx_draw_quads(size_t vertex_count, const int16_t* vertices,
					const uint8_t* colors, const uint16_t* texcoords) {
	assert(vertices && colors && texcoords);

	GX_Begin(GX_QUADS, GX_VTXFMT2, vertex_count);
	uint8_t frac = gfx_frac_for_width((uint32_t)fmaxf(
		gfx_texcoord_div_x, gfx_texcoord_div_y));
	float fixed_scale = (float)(1u << frac);

	for(size_t k = 0; k < vertex_count; k++) {
		GX_Position3s16(vertices[k * 3 + 0], vertices[k * 3 + 1],
						vertices[k * 3 + 2]);
		GX_Color4u8(colors[k * 4 + 0], colors[k * 4 + 1], colors[k * 4 + 2],
					colors[k * 4 + 3]);
		uint32_t s = (uint32_t)lroundf(
			(float)texcoords[k * 2 + 0] * fixed_scale / gfx_texcoord_div_x);
		uint32_t t = (uint32_t)lroundf(
			(float)texcoords[k * 2 + 1] * fixed_scale / gfx_texcoord_div_y);
		if(s > UINT16_MAX) s = UINT16_MAX;
		if(t > UINT16_MAX) t = UINT16_MAX;
		GX_TexCoord2u16((u16)s, (u16)t);
	}

	GX_End();
}

void gfx_draw_quads_flt(size_t vertex_count, const float* vertices,
						const uint8_t* colors, const float* texcoords) {
	assert(vertices && colors && texcoords);

	GX_Begin(GX_QUADS, GX_VTXFMT1, vertex_count);

	for(size_t k = 0; k < vertex_count; k++) {
		GX_Position3f32(vertices[k * 3 + 0], vertices[k * 3 + 1],
						vertices[k * 3 + 2]);
		GX_Color4u8(colors[k * 4 + 0], colors[k * 4 + 1], colors[k * 4 + 2],
					colors[k * 4 + 3]);
		GX_TexCoord2f32(texcoords[k * 2 + 0], texcoords[k * 2 + 1]);
	}

	GX_End();
}

void gfx_apply_render_scale(int pct) {
	(void)pct;
}
