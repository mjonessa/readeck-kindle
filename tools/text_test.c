/* Draws a few hundred strings in every face and many sizes, and writes their widths and the screens.
 * Run it once as it is and once with RK_FBINK_TEXT=1 (FBInk draws everything): the two have to be
 * the same, pixel for pixel. usage: text-test <fonts dir> <output prefix> */
#include "../src/gfx.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char** argv)
{
	static const char* const S[] = {
		"The quick brown fox jumps over the lazy dog", "AVAST To. Wave, Yes! f\xC3\xBCr \xC3\x85ngstr\xC3\xB6m", "fluffy officejj", "j",
		"trailing spaces  ", "  leading", "\xE2\x80\x9Cquotes\xE2\x80\x9D \xE2\x80\x94 dash\xE2\x80\xA6", "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xB7\xCE\xBD\xCE\xB9\xCE\xBA\xCE\xAC \xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9",
		"\xE6\xBC\xA2\xE5\xAD\x97 missing", "x\xC2\xB2 + \xE2\x88\x9A" "2 \xE2\x89\xA4 \xE2\x88\x9E", "a\nline break", "bad \xFF\xC3 bytes", "\xCC\x81" "combining e\xCC\x81 A\xCC\x8A\xCC\x81",
		"W", "1,234.56 %", "soft\xC2\xADhyphen zero\xE2\x80\x8Bwidth", "a long line that will not fit in the space there is for it so it has to be wrapped or cut short somewhere along the way",
		"\xE2\x98\x85 star \xE2\x8C\xAB",
	};
	if (argc < 3 || gfx_open(300)) return 1;
	const char* n[9] = { "DejaVuSerif.ttf", "DejaVuSerif-Italic.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSerif-BoldItalic.ttf",
		                 "DejaVuSans.ttf", "DejaVuSans-Oblique.ttf", "DejaVuSans-Bold.ttf", "DejaVuSans-BoldOblique.ttf", "DejaVuSansMono.ttf" };
	char        p[9][600];
	const char* f[9];
	for (int i = 0; i < 9; i++) { snprintf(p[i], 600, "%s/%s", argv[1], n[i]); f[i] = p[i]; }
	gfx_load_fonts(f, f[8]);
	gfx_load_body_font(f + 4);
	for (int page = 0; page < 24; page++) {
		gfx_set_dark(page % 4 == 3);
		gfx_set_rotation(page % 8 == 5);
		gfx_clear();
		gfx_fill(0, 300, G.W, 400, 0xB0); /* letters over a highlight */
		int y = 4;
		for (int i = 0; y < G.H - 4; i++) {
			const char* s  = S[(i * 7 + page) % (int) (sizeof(S) / sizeof(S[0]))];
			int         px = 11 + (i * 5 + page * 3) % 60, x = (i * 37 + page) % 500, w;
			uint8_t     fl = (uint8_t) ((i * 3 + page) % 32);
			if (i % 3 == 0) w = gfx_text(x, y, G.W - x - 200, s, fl, px, i % 4 % 3);
			else if (i % 3 == 1) w = gfx_text_box(x, y, G.W - x, px * 2, s, fl, px, false, false);
			else { gfx_fill(x, y, 500, px, 0x00); w = gfx_text_inverse(x, y, 500, s, fl, px, AL_CENTER); }
			printf("%d %d %d\n", page, w, gfx_text_width(s, fl, px));
			y += px;
		}
		char out[700];
		snprintf(out, sizeof(out), "%s%02d.pgm", argv[2], page);
		gfx_screenshot(out);
	}
	gfx_close();
	return 0;
}
