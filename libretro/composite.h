/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { COMPOSITE_OFF, COMPOSITE, COMPOSITE_SVIDEO };

#define COMPOSITE_SCALE 3
#define COMPOSITE_MOST 512

// A line of RGB565 pixels, `columns` of the console's (two pixels each when hires), decoded into
// COMPOSITE_SCALE pixels a column. `line` counts from 0 down the picture; `shift` is the frame's
// carrier phase, in lines.
void compositeLine(int mode, bool pal, unsigned line, unsigned shift, const uint16_t* in, unsigned columns, bool hires,
                   uint16_t* out);

// Returns the tables compositeLine decodes with, built for mode and pal, and how many values each holds.
// NTSC has one table with luma and chroma combined, laid out [phase 3][part 3][value 128][56]. PAL keeps
// luma and chroma in separate tables, each [flip 2][phase 6][part 3][value 128][56]. A part is a column's
// whole pixel, or the left or right pixel of a hires pair. The 128 values are red's 32, green's 64 and
// blue's 32 in a row. In each row of 56, the 33 values (red, green and blue for 11 output pixels) start
// at index 6.
size_t compositeTables(int mode, bool pal, const int16_t** luma, const int16_t** chroma);

// When the standalone app sets compositeGpu, its GPU does the filter's decoding (app/composite-vk.c). A
// frame the core would have filtered goes out unfiltered, and compositeShown says how to decode it the way
// filterFrame would. Its mode is COMPOSITE_OFF for a frame the core filtered itself (one with crosshairs
// drawn over it) or didn't filter at all.
struct CompositeShown {
	int mode;
	bool pal, hires, interlace;
	// The frame's carrier phase in lines (each field of an interlaced frame has its own), and how much of a
	// line's brightness its scanline keeps, in 256ths.
	unsigned shift, scanlines;
	// The frame's RGB565 rows (both fields' when interlaced), pitch pixels apart. Each row holds `columns`
	// console columns, two pixels each when hires. x, y, width and height give the part shown, in columns
	// and in a field's lines.
	const uint16_t* picture;
	unsigned pitch, columns, rows;
	unsigned x, y, width, height;
};
extern bool compositeGpu;
extern struct CompositeShown compositeShown;
