/* The setup menu's fonts (services/mvc2_setup.c): where each glyph is in the
 * player's own game textures. Coordinates only, no pixels; measured
 * 2026-11-03 from the iOS game's files (the fill and outline columns of each
 * glyph).
 * Draw rule for all three fonts (pen = left edge of the glyph's fill):
 *   copy the rectangle {x,y,w,h} to (pen - lsb, line top); pen += fw + TRACK;
 *   a space adds SPACE.
 * Each string is put together in an RGBA buffer with the per-channel maximum
 * of premultiplied colour (so an outline never covers a neighbour's fill),
 * then drawn with vertex colour = tint (GL_MODULATE). */
#ifndef MVC2_SETUP_FONTS_H
#define MVC2_SETUP_FONTS_H

#include <stdint.h>
typedef struct { uint8_t ch, src; uint16_t x, y; uint8_t w, h, lsb, fw; } mfont_glyph;

/* ---- L: label font (titles, badge, pill labels, values). White fill, black outline.
 * src 0 = mvsc2/DM15TEX.BIN container entry 1 (TIM2 at file offset 0x104e0, 256x256, 8-bit index, RGBA32 CLUT, CSM1)
 * src 1 = mvsc2/DM0CTEX.BIN container entry 6 (TIM2 at file offset 0x2bab0, 256x256, same format)
 * rect height 22, baseline (bottom of the white fill) = rect top + 18, game scale about 1.25 on 960x544. */
#define MFONT_L_TRACK 2
#define MFONT_L_SPACE 7
#define MFONT_L_BASE  18
static const mfont_glyph mfont_L[] = {
	{ 'A', 0,   3, 206, 21, 22, 2, 16 },
	{ 'B', 0,  25, 206, 17, 22, 3, 12 },
	{ 'C', 0,  44, 206, 20, 22, 3, 14 },
	{ 'D', 0,  65, 206, 19, 22, 3, 13 },
	{ 'E', 0,  86, 206, 17, 22, 2, 12 },
	{ 'F', 0, 104, 206, 17, 22, 3, 12 },
	{ 'G', 0, 123, 206, 20, 22, 3, 15 },
	{ 'H', 0, 145, 206, 19, 22, 2, 14 },
	{ 'I', 0, 165, 206,  9, 22, 3,  3 },
	{ 'J', 0, 175, 206, 16, 22, 3, 10 },
	{ 'K', 0, 192, 206, 20, 22, 3, 14 },
	{ 'L', 0, 213, 206, 18, 22, 3, 12 },
	{ 'M', 0, 232, 206, 21, 22, 2, 17 },
	{ 'N', 0,   3, 229, 18, 22, 2, 14 },
	{ 'O', 0,  23, 229, 20, 22, 2, 16 },
	{ 'P', 0,  45, 229, 17, 22, 2, 12 },
	{ 'Q', 0,  63, 229, 21, 22, 3, 15 },
	{ 'R', 0,  85, 229, 18, 22, 3, 12 },
	{ 'S', 0, 105, 229, 17, 22, 2, 13 },
	{ 'T', 0, 124, 229, 19, 22, 2, 14 },
	{ 'U', 0, 144, 229, 18, 22, 2, 14 },
	{ 'V', 0, 164, 229, 20, 22, 2, 15 },
	{ 'W', 0, 185, 229, 24, 22, 2, 19 },
	{ 'X', 0, 210, 229, 21, 22, 3, 15 },
	{ 'Y', 0, 233, 229, 20, 22, 2, 16 },
	{ 'Z', 0,   3, 183, 17, 22, 2, 12 },
	{ '.', 0,  30, 183,  9, 22, 3,  3 },
	{ ',', 0,  49, 183,  9, 22, 3,  3 },
	{ '"', 0,  69, 183, 10, 22, 2,  6 },
	{ '&', 0,  88, 183, 21, 22, 3, 16 },
	{ '_', 0, 115, 183, 16, 22, 2, 12 },
	{ '!', 0, 139, 183,  9, 22, 3,  3 },
	{ '?', 0, 154, 183, 18, 22, 3, 13 },
	{ '%', 0, 165, 150, 22, 22, 3, 17 },
	{ '0', 1,   4, 193, 17, 22, 3, 12 },
	{ '1', 1,  31, 193, 12, 22, 3,  6 },
	{ '2', 1,  53, 193, 16, 22, 2, 12 },
	{ '3', 1,  76, 193, 17, 22, 3, 11 },
	{ '4', 1, 100, 193, 17, 22, 2, 12 },
	{ '5', 1, 124, 193, 17, 22, 3, 11 },
	{ '6', 1, 148, 193, 16, 22, 2, 12 },
	{ '7', 1, 172, 193, 15, 22, 2, 11 },
	{ '8', 1, 195, 193, 17, 22, 3, 11 },
	{ '9', 1, 219, 193, 17, 22, 3, 11 },
	{ '+', 1, 193, 145, 22, 22, 3, 17 },
	{ '-', 1, 217, 145, 22, 22, 3, 17 },
	{ ':', 1, 244,  97,  9, 22, 3,  3 },
};

/* ---- D: description font (mixed case, paragraphs). mvsc2/MEMORYFONT.TM2 picture 0, 512x512, 8-bit index.
 * The file has BLACK glyphs with a WHITE rim: invert RGB (255 - c, keep alpha) when building the texture.
 * Grid: 24x24 cells, 16 per row. Row 0 "0123456789ABCDEF", 1 "GHIJKLMNOPQRSTUV", 2 "WXYZabcdefghijkl",
 * 3 "mnopqrstuvwxyz", 4 ". ? / : - ( ) , ... ' open-dq close-dq (R) ! ? +"; rows 5-8 repeat 0-9 A-Z a-z condensed.
 * x/w = columns of the cell with alpha > 8; lsb/fw = columns of the (inverted) white stroke.
 * rect height 24 (cell), baseline = rect top + 19, scale 1.0. */
#define MFONT_D_TRACK 2
#define MFONT_D_SPACE 5
#define MFONT_D_BASE  19
static const mfont_glyph mfont_D[] = {
	{ '0', 0,   5,   0, 15, 24, 3,  9 },
	{ '1', 0,  30,   0, 10, 24, 3,  5 },
	{ '2', 0,  54,   0, 14, 24, 2,  9 },
	{ '3', 0,  78,   0, 13, 24, 2,  9 },
	{ '4', 0, 101,   0, 14, 24, 2, 10 },
	{ '5', 0, 125,   0, 14, 24, 2,  9 },
	{ '6', 0, 150,   0, 13, 24, 2,  9 },
	{ '7', 0, 173,   0, 14, 24, 3,  8 },
	{ '8', 0, 198,   0, 14, 24, 2,  9 },
	{ '9', 0, 221,   0, 14, 24, 3,  9 },
	{ 'A', 0, 243,   0, 18, 24, 3, 12 },
	{ 'B', 0, 270,   0, 15, 24, 2, 10 },
	{ 'C', 0, 292,   0, 17, 24, 3, 11 },
	{ 'D', 0, 317,   0, 16, 24, 2, 12 },
	{ 'E', 0, 341,   0, 14, 24, 2, 10 },
	{ 'F', 0, 365,   0, 15, 24, 3, 10 },
	{ 'G', 0,   4,  24, 16, 24, 2, 12 },
	{ 'H', 0,  28,  24, 16, 24, 3, 11 },
	{ 'I', 0,  56,  24,  8, 24, 3,  3 },
	{ 'J', 0,  77,  24, 13, 24, 3,  8 },
	{ 'K', 0, 101,  24, 16, 24, 2, 12 },
	{ 'L', 0, 126,  24, 14, 24, 2, 10 },
	{ 'M', 0, 148,  24, 18, 24, 3, 12 },
	{ 'N', 0, 172,  24, 16, 24, 2, 11 },
	{ 'O', 0, 196,  24, 17, 24, 2, 13 },
	{ 'P', 0, 221,  24, 15, 24, 3, 10 },
	{ 'Q', 0, 243,  24, 18, 24, 3, 12 },
	{ 'R', 0, 269,  24, 15, 24, 2, 10 },
	{ 'S', 0, 293,  24, 15, 24, 2, 11 },
	{ 'T', 0, 316,  24, 16, 24, 2, 12 },
	{ 'U', 0, 341,  24, 15, 24, 2, 11 },
	{ 'V', 0, 364,  24, 16, 24, 2, 12 },
	{ 'W', 0,   2,  48, 21, 24, 3, 15 },
	{ 'X', 0,  28,  48, 17, 24, 2, 12 },
	{ 'Y', 0,  52,  48, 17, 24, 2, 13 },
	{ 'Z', 0,  76,  48, 15, 24, 3, 10 },
	{ 'a', 0, 101,  48, 15, 24, 3, 10 },
	{ 'b', 0, 125,  48, 15, 24, 3,  9 },
	{ 'c', 0, 149,  48, 13, 24, 2,  9 },
	{ 'd', 0, 173,  48, 14, 24, 2, 10 },
	{ 'e', 0, 197,  48, 14, 24, 2, 10 },
	{ 'f', 0, 223,  48, 11, 24, 2,  7 },
	{ 'g', 0, 244,  48, 15, 24, 3, 10 },
	{ 'h', 0, 269,  48, 14, 24, 3,  9 },
	{ 'i', 0, 296,  48,  8, 24, 2,  3 },
	{ 'j', 0, 319,  48,  9, 24, 2,  5 },
	{ 'k', 0, 342,  48, 13, 24, 2,  9 },
	{ 'l', 0, 368,  48,  7, 24, 2,  3 },
	{ 'm', 0,   3,  72, 19, 24, 2, 15 },
	{ 'n', 0,  29,  72, 14, 24, 2,  9 },
	{ 'o', 0,  54,  72, 13, 24, 2,  9 },
	{ 'p', 0,  77,  72, 14, 24, 3,  9 },
	{ 'q', 0, 100,  72, 14, 24, 3,  9 },
	{ 'r', 0, 127,  72, 12, 24, 3,  7 },
	{ 's', 0, 149,  72, 12, 24, 2,  8 },
	{ 't', 0, 174,  72, 11, 24, 2,  7 },
	{ 'u', 0, 196,  72, 14, 24, 3,  9 },
	{ 'v', 0, 220,  72, 15, 24, 3, 10 },
	{ 'w', 0, 242,  72, 20, 24, 3, 14 },
	{ 'x', 0, 269,  72, 15, 24, 2, 10 },
	{ 'y', 0, 293,  72, 14, 24, 2, 10 },
	{ 'z', 0, 318,  72, 12, 24, 2,  8 },
	{ '.', 0,   3,  96,  7, 24, 2,  3 },
	{ '?', 0,  29,  96, 14, 24, 2, 10 },
	{ '/', 0,  54,  96, 14, 24, 3,  8 },
	{ ':', 0,  81,  96,  8, 24, 3,  3 },
	{ '-', 0, 104,  96, 10, 24, 3,  5 },
	{ '(', 0, 132,  96, 10, 24, 2,  6 },
	{ ')', 0, 149,  96, 10, 24, 2,  6 },
	{ ',', 0, 171,  96,  8, 24, 2,  4 },
	{ 0x85, 0, 195,  96, 18, 24, 2, 14 },
	{ '\'', 0, 221,  96,  8, 24, 2,  4 },
	{ 0x93, 0, 249,  96, 12, 24, 3,  7 },
	{ 0x94, 0, 267,  96, 11, 24, 2,  7 },
	{ 0xae, 0, 292,  96, 16, 24, 2, 12 },
	{ '!', 0, 320,  96,  8, 24, 2,  3 },
	{ '+', 0, 364,  96, 16, 24, 2, 12 },
};  /* 0x85 = ellipsis, 0x93 / 0x94 = curly double quotes (map '"' to 0x93), 0xae = registered sign */

/* ---- I: instruction font (yellow-lime line at the top). Cut from mvsc2/padmvsc2.png (1024x512 RGBA PNG).
 * Colours are baked: tint white. Only these characters exist (no j q v x, few capitals, no digits).
 * After copying a glyph, darken neighbour-letter fill outside columns [lsb, lsb+fw):
 * pixels with r+g > 200 there -> rgb = min(rgb, (24,20,6)).
 * rect height 17, baseline = rect top + 13, game scale 1.7 (480-point iOS UI on the 816x544 game image). */
#define MFONT_I_TRACK 1
#define MFONT_I_SPACE 5
#define MFONT_I_BASE  13
static const mfont_glyph mfont_I[] = {
	{ '.', 0,  687, 229,  6, 17, 1,  2 },  /* from "type." */
	{ 'C', 0,  821, 343, 13, 17, 3,  9 },  /* from "Choose" */
	{ 'D', 0,  903, 286, 14, 17, 3,  9 },  /* from "Dummy" */
	{ 'F', 0,  460, 419, 12, 17, 3,  8 },  /* from "Flick" */
	{ 'P', 0,  879, 248, 13, 17, 3,  9 },  /* from "Please" */
	{ 'S', 0,  843, 286, 13, 17, 3,  9 },  /* from "Set" */
	{ 'T', 0,  486, 248, 13, 17, 3,  9 },  /* from "Tap" */
	{ 'U', 0, 1002, 438, 12, 17, 1,  9 },  /* from "CPU?" */
	{ 'V', 0,  583, 438, 13, 17, 3,  9 },  /* from "View" */
	{ 'a', 0,  498, 248, 10, 17, 1,  8 },  /* from "Tap" */
	{ 'b', 0,  595, 286, 12, 17, 3,  8 },  /* from "button" */
	{ 'c', 0,  736, 324, 10, 17, 3,  6 },  /* from "choose." */
	{ 'd', 0,  854, 267, 12, 17, 1,  8 },  /* from "and" */
	{ 'e', 0,  868, 343, 12, 17, 1,  8 },  /* from "Choose" */
	{ 'g', 0,  886, 381, 12, 17, 3,  8 },  /* from "game" */
	{ 'h', 0,  745, 324, 11, 17, 1,  8 },  /* from "choose." */
	{ 'i', 0,  989, 286,  4, 17, 1,  2 },  /* from "options." */
	{ 'k', 0,  484, 419, 11, 17, 1,  7 },  /* from "Flick" */
	{ 'l', 0,  876, 324,  4, 17, 1,  2 },  /* from "Select" */
	{ 'm', 0,  925, 286, 15, 17, 1, 12 },  /* from "Dummy" */
	{ 'n', 0, 1009, 419, 10, 17, 1,  8 },  /* from "screen." */
	{ 'o', 0,  725, 324, 11, 17, 1,  7 },  /* from "to" */
	{ 'p', 0,  507, 248, 12, 17, 1,  8 },  /* from "Tap" */
	{ 'r', 0,  907, 343, 11, 17, 2,  6 },  /* from "your" */
	{ 's', 0,  744, 248, 11, 17, 3,  7 },  /* from "select." */
	{ 't', 0,  643, 229, 10, 17, 1,  6 },  /* from "assist" */
	{ 'u', 0,  915, 286, 11, 17, 2,  8 },  /* from "Dummy" */
	{ 'w', 0,  687, 248, 14, 17, 3, 10 },  /* from "wish" */
	{ 'y', 0,  952, 286, 11, 17, 1,  7 },  /* from "Dummy" */
};

#endif
