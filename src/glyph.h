/* Fast single-line text: each letter's shape is worked out once and kept. The output is the same,
 * pixel for pixel, as FBInk's fbink_print_ot. */
#ifndef RK_GLYPH_H
#define RK_GLYPH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { GL_UI, GL_MONO, GL_BODY, GL_SETS };

/* The screen to draw on: 8 bits a pixel */
typedef struct {
	uint8_t* px;
	size_t   size;
	int      w, h, stride;
} gl_target;

/* Faces of a set: regular, italic, bold, bold italic. NULL for one that isn't there; faces NULL to
 * drop the set. Files are read when the set is first used. */
void gl_set_fonts(int set, const char* const faces[4]);
void gl_free(void);

/* Width of s set on one line, as FBInk measures it. -1: leave this one to FBInk (it doesn't fit in
 * max_w, has line breaks, isn't valid UTF-8, or the font can't be read). */
int gl_width(int set, int face, int px, const char* s, int max_w);

/* Draw s with its top left at x, y, in a box of w x h that lies on the screen. fg: 0 black to 255.
 * Returns the height used, and the width in *tw; -1 (and nothing drawn): leave it to FBInk. */
int gl_draw(const gl_target* t, int set, int face, int px, const char* s, int x, int y, int w, int h, uint8_t fg, int* tw);

#endif
