/*
 * Copyright 2006-2008, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */


#include "accelerant_protos.h"
#include "accelerant.h"

#include <string.h>

#include <OS.h>


// #pragma mark - generation 9: a picture with alpha on a plane of its own


#define PLANE_CURSOR_MODE_64_ARGB		0x27
#define PLANE_CURSOR_SIZE				64
#define PLANE_CURSOR_PICTURE_SIZE \
	(PLANE_CURSOR_SIZE * PLANE_CURSOR_SIZE * 4)
#define PLANE_CURSOR_WATERMARK			(0x0140 | REGS_NORTH_PLANE_CONTROL)
#define PLANE_CURSOR_BUFFER_CONFIG		(0x017c | REGS_NORTH_PLANE_CONTROL)
#define PLANE_BUFFER_CONFIG				(0x027c | REGS_NORTH_PLANE_CONTROL)
#define PLANE_OFFSET					0x100
#define PLANE_COUNT						4
#define PLANE_WATERMARK_ENABLED			(1UL << 31)
#define PLANE_WATERMARK_LINES_SHIFT		14
#define PLANE_BUFFER_MASK				0x7ff
	// the share of the pipe's data buffer the cursor gets, in blocks
#define PLANE_CURSOR_BUFFER_BLOCKS		64
#define PIPE_COUNT						3

// two pictures: the one the plane is not showing is drawn into, then shown
static addr_t sPictures;
static bool sPicturesFailed;
static uint32 sPictureShown;
static int32 sCursorX;
static int32 sCursorY;


static bool
plane_cursor()
{
	return gInfo->shared_info->hardware_cursor_enabled;
}


/*!	The cursor plane needs a share of the pipe's data buffer and a watermark
	before it can be turned on. The firmware shows no cursor and gives the
	whole buffer to the first plane: the cursor takes the end of that.
*/
static bool
plane_cursor_prepare(uint32 offset)
{
	// the watermark, as Linux works it out for a plane that is not tiled:
	// what the pipe reads in 8 microseconds, and one block
	uint32 clock = gInfo->shared_info->current_mode.timing.pixel_clock;
	if (clock == 0)
		clock = 148500;
	uint32 blocks = clock / 16000 + 2;
	if (blocks > PLANE_CURSOR_BUFFER_BLOCKS - 8)
		blocks = PLANE_CURSOR_BUFFER_BLOCKS - 8;
	uint32 watermark = PLANE_WATERMARK_ENABLED
		| ((blocks + 2) / 3) << PLANE_WATERMARK_LINES_SHIFT | blocks;

	uint32 config = read32(PLANE_CURSOR_BUFFER_CONFIG + offset);
	uint32 start = config & PLANE_BUFFER_MASK;
	uint32 end = (config >> 16) & PLANE_BUFFER_MASK;
	if (end < start + PLANE_CURSOR_BUFFER_BLOCKS - 1) {
		// only the first plane may be in use: nobody has told the others
		// where the buffer ends
		for (uint32 i = 1; i < PLANE_COUNT; i++) {
			if ((read32(INTEL_DISPLAY_A_CONTROL + offset + i * PLANE_OFFSET)
					& DISPLAY_CONTROL_ENABLED) != 0)
				return false;
		}

		uint32 plane = read32(PLANE_BUFFER_CONFIG + offset);
		start = plane & PLANE_BUFFER_MASK;
		end = (plane >> 16) & PLANE_BUFFER_MASK;
		if (end < start + 4 * PLANE_CURSOR_BUFFER_BLOCKS)
			return false;

		// The plane lets go at the next frame, once its surface register is
		// written; the cursor must not have the blocks before that.
		end -= PLANE_CURSOR_BUFFER_BLOCKS;
		write32(PLANE_BUFFER_CONFIG + offset, end << 16 | start);
		write32(INTEL_DISPLAY_A_SURFACE + offset,
			read32(INTEL_DISPLAY_A_SURFACE + offset));
		snooze(50000);

		write32(PLANE_CURSOR_BUFFER_CONFIG + offset,
			(end + PLANE_CURSOR_BUFFER_BLOCKS) << 16 | (end + 1));
	}

	// takes effect with the next write of the cursor's base register
	if (read32(PLANE_CURSOR_WATERMARK + offset) != watermark)
		write32(PLANE_CURSOR_WATERMARK + offset, watermark);
	return true;
}


/*!	Shows the current picture at the current place, on every pipe that
	shows the desktop.
*/
static bool
plane_cursor_update(bool prepare)
{
	intel_shared_info& info = *gInfo->shared_info;
	int32 x = sCursorX - info.cursor_hot_x;
	int32 y = sCursorY - info.cursor_hot_y;
	if (x < 0)
		x = -x | CURSOR_POSITION_NEGATIVE;
	if (y < 0)
		y = -y | CURSOR_POSITION_NEGATIVE;

	bool shown = false;
	for (uint32 pipe = 0; pipe < PIPE_COUNT; pipe++) {
		uint32 offset = pipe * INTEL_DISPLAY_OFFSET;
		if ((read32(INTEL_DISPLAY_A_CONTROL + offset)
				& DISPLAY_CONTROL_ENABLED) == 0)
			continue;
		if (prepare && !plane_cursor_prepare(offset))
			continue;

		write32(INTEL_CURSOR_CONTROL + offset,
			info.cursor_visible ? PLANE_CURSOR_MODE_64_ARGB : 0);
		write32(INTEL_CURSOR_POSITION + offset, (y << 16) | x);
		// this one makes the plane take all of the above, at the next frame
		write32(INTEL_CURSOR_BASE + offset, sPictures
			+ sPictureShown * PLANE_CURSOR_PICTURE_SIZE
			- (addr_t)info.graphics_memory);
		shown = true;
	}
	return shown;
}


status_t
intel_set_cursor_bitmap(uint16 width, uint16 height, uint16 hotX, uint16 hotY,
	color_space colorSpace, uint16 bytesPerRow, const uint8* bitmapData)
{
	// The picture comes with its colors already multiplied by its alpha,
	// which is what the plane wants.
	if (width == 0 || height == 0 || width > PLANE_CURSOR_SIZE
		|| height > PLANE_CURSOR_SIZE || colorSpace != B_RGBA32
		|| bytesPerRow < width * 4 || bitmapData == NULL)
		return B_BAD_VALUE;

	if (sPictures == 0) {
		if (sPicturesFailed)
			return B_NO_MEMORY;
		if (intel_allocate_memory(2 * PLANE_CURSOR_PICTURE_SIZE, 0, sPictures)
				!= B_OK) {
			sPictures = 0;
			sPicturesFailed = true;
			return B_NO_MEMORY;
		}
	}

	uint32 next = 1 - sPictureShown;
	uint8* picture = (uint8*)sPictures + next * PLANE_CURSOR_PICTURE_SIZE;
	memset(picture, 0, PLANE_CURSOR_PICTURE_SIZE);
	for (uint32 y = 0; y < height; y++) {
		memcpy(picture + y * PLANE_CURSOR_SIZE * 4,
			bitmapData + y * bytesPerRow, width * 4);
	}

	sPictureShown = next;
	gInfo->shared_info->cursor_hot_x = hotX;
	gInfo->shared_info->cursor_hot_y = hotY;

	if (!plane_cursor_update(true)) {
		// no pipe could take it: the caller draws the cursor itself
		intel_show_cursor(false);
		return B_ERROR;
	}
	return B_OK;
}


// #pragma mark - older generations: two colors


status_t
intel_set_cursor_shape(uint16 width, uint16 height, uint16 hotX, uint16 hotY,
	uint8* andMask, uint8* xorMask)
{
	if (width > 64 || height > 64)
		return B_BAD_VALUE;

	write32(INTEL_CURSOR_CONTROL, 0);
		// disable cursor

	// In two-color mode, the data is ordered as follows (always 64 bit per
	// line):
	//	plane 1: line 0 (AND mask)
	//	plane 0: line 0 (XOR mask)
	//	plane 1: line 1 (AND mask)
	//	...
	//
	// If the planes add to the value 0x2, the corresponding pixel is
	// transparent, for 0x3 it inverts the background, so only the first
	// two palette entries will be used (since we're using the 2 color mode).

	uint8* data = gInfo->shared_info->cursor_memory;
	uint8 byteWidth = (width + 7) / 8;

	for (int32 y = 0; y < height; y++) {
		for (int32 x = 0; x < byteWidth; x++) {
			data[16 * y + x] = andMask[byteWidth * y + x];
			data[16 * y + x + 8] = xorMask[byteWidth * y + x];
		}
	}

	// set palette entries to white/black
	write32(INTEL_CURSOR_PALETTE + 0, 0x00ffffff);
	write32(INTEL_CURSOR_PALETTE + 4, 0);

	gInfo->shared_info->cursor_format = CURSOR_FORMAT_2_COLORS;

	write32(INTEL_CURSOR_CONTROL,
		CURSOR_ENABLED | gInfo->shared_info->cursor_format);
	write32(INTEL_CURSOR_SIZE, height << 12 | width);

	write32(INTEL_CURSOR_BASE,
		(uint32)gInfo->shared_info->physical_graphics_memory
		+ gInfo->shared_info->cursor_buffer_offset);

	// changing the hot point changes the cursor position, too

	if (hotX != gInfo->shared_info->cursor_hot_x
		|| hotY != gInfo->shared_info->cursor_hot_y) {
		int32 x = read32(INTEL_CURSOR_POSITION);
		int32 y = x >> 16;
		x &= 0xffff;
		
		if (x & CURSOR_POSITION_NEGATIVE)
			x = -(x & CURSOR_POSITION_MASK);
		if (y & CURSOR_POSITION_NEGATIVE)
			y = -(y & CURSOR_POSITION_MASK);

		x += gInfo->shared_info->cursor_hot_x;
		y += gInfo->shared_info->cursor_hot_y;

		gInfo->shared_info->cursor_hot_x = hotX;
		gInfo->shared_info->cursor_hot_y = hotY;

		intel_move_cursor(x, y);
	}

	return B_OK;
}


void
intel_move_cursor(uint16 _x, uint16 _y)
{
	if (plane_cursor()) {
		sCursorX = _x;
		sCursorY = _y;
		if (sPictures != 0)
			plane_cursor_update(false);
		return;
	}

	int32 x = (int32)_x - gInfo->shared_info->cursor_hot_x;
	int32 y = (int32)_y - gInfo->shared_info->cursor_hot_x;

	if (x < 0)
		x = -x | CURSOR_POSITION_NEGATIVE;
	if (y < 0)
		y = -y | CURSOR_POSITION_NEGATIVE;

	write32(INTEL_CURSOR_POSITION, (y << 16) | x);
}


void
intel_show_cursor(bool isVisible)
{
	if (plane_cursor()) {
		gInfo->shared_info->cursor_visible = isVisible;
		if (sPictures != 0)
			plane_cursor_update(false);
		return;
	}

	if (gInfo->shared_info->cursor_visible == isVisible)
		return;

	write32(INTEL_CURSOR_CONTROL, (isVisible ? CURSOR_ENABLED : 0)
		| gInfo->shared_info->cursor_format);
	write32(INTEL_CURSOR_BASE,
		(uint32)gInfo->shared_info->physical_graphics_memory
		+ gInfo->shared_info->cursor_buffer_offset);

	gInfo->shared_info->cursor_visible = isVisible;
}

