/* Drawing on the e-ink screen through FBInk: text, rectangles, images, refreshes. */
#ifndef RK_GFX_H
#define RK_GFX_H

#include <stdbool.h>
#include <stdint.h>

enum { TX_BOLD = 1, TX_ITALIC = 2, TX_MONO = 4, TX_LINK = 8, TX_BODY = 16 }; /* TX_BODY: article text, in the reading font */
enum { AL_LEFT, AL_CENTER, AL_RIGHT };

typedef struct {
	int  W, H;     /* logical screen size (current rotation) */
	int  dpi;
	int  native_w, native_h;
	int  rotation; /* 0 portrait, 1 landscape */
	int  quarter;  /* quarter turns from portrait in the driver's numbering */
	int  turn;     /* how the driver turned the picture from portrait: 0, 1 = quarter clockwise, 2, 3 = quarter counter-clockwise */
	bool dark;
	bool hw_invert;
} gfx_info;

extern gfx_info G;

int  gfx_open(int dpi_override);
void gfx_close(void);
/* family: regular/italic/bold/bolditalic paths; mono: one path (may be NULL) */
int  gfx_load_fonts(const char* const reg[4], const char* mono);
/* The reading font for TX_BODY text (regular, italic, bold, bold italic; missing faces fall back).
 * NULL or a font that won't load: article text uses the interface font. Returns 0 if it loaded. */
int  gfx_load_body_font(const char* const reg[4]);
int  gfx_set_rotation(int rotation); /* 0 or 1; returns 0 on success */
int  gfx_set_turn(int turn);         /* any of the four (Linux numbering, as G.turn), for auto-rotate */
void gfx_set_dark(bool dark);

int  gfx_text_width(const char* s, uint8_t flags, int px);            /* advance width, cached */
int  gfx_space_width(uint8_t flags, int px);
/* Single line of text at x,y (top of the glyph box); clipped to max_w. Returns drawn width. */
int  gfx_text(int x, int y, int max_w, const char* s, uint8_t flags, int px, int align);
/* Same, white text (for black buttons) */
int  gfx_text_inverse(int x, int y, int max_w, const char* s, uint8_t flags, int px, int align);
/* Wrapped text in a box; returns height used (or measured, if measure_only). */
/* Word-wrapped text in at most max_lines lines of line_h; the last line ends in "…" at a word
 * boundary if the text doesn't fit. Returns lines used (measure_only: draws nothing). */
int  gfx_text_lines(int x, int y, int w, int line_h, int max_lines, const char* s, uint8_t flags, int px, bool measure_only);
int  gfx_text_box(int x, int y, int w, int h, const char* s, uint8_t flags, int px, bool centered, bool measure_only);

void gfx_fill(int x, int y, int w, int h, uint8_t gray);
void gfx_frame(int x, int y, int w, int h, int thick, uint8_t gray);
void gfx_hatch(int x, int y, int w, int h, int kind); /* grey patterns for highlight colours */
void gfx_clear(void);
int  gfx_image(const char* path, int x, int y, int w, int h);
void gfx_image_preload(const char* path, int w, int h); /* so that drawing it takes no time. Only when the screen is idle. */
int  gfx_image_size(const char* path, int* w, int* h);  /* header parse: png/jpg/gif/bmp */

typedef enum { RF_PARTIAL, RF_FULL, RF_FAST } refresh_kind;
void gfx_refresh(refresh_kind k);
void gfx_refresh_rect(int x, int y, int w, int h, refresh_kind k);

/* host tests: dump the screen (no-op on device) */
void gfx_screenshot(const char* path);

#endif
