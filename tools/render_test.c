/* Host check of the typesetter on the fake framebuffer: renders pages to PGM */
#include "../src/gfx.h"
#include "../src/html.h"
#include "../src/json.h"
#include "../src/typeset.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int hl(void* u, uint32_t b, uint32_t o) { (void) u; (void) o; return b == 4 ? 1 : -1; }
int main(int argc, char** argv)
{
	if (gfx_open(300)) { puts("no fb"); return 1; }
	const char* F = argv[2];
	char r[4][600]; const char* reg[4];
	const char* n[4] = { "DejaVuSerif.ttf", "DejaVuSerif-Italic.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSerif-BoldItalic.ttf" };
	for (int i = 0; i < 4; i++) { snprintf(r[i], 600, "%s/%s", F, n[i]); reg[i] = r[i]; }
	char mono[600]; snprintf(mono, 600, "%s/DejaVuSansMono.ttf", F);
	gfx_load_fonts(reg, mono);
	char* html = read_file(argv[1], NULL);
	doc d = { 0 };
	doc_add(&d, B_TITLE, 0, "A test article with a fairly long title", 39);
	doc_add(&d, B_META, 0, "example.org", 11);
	html_to_doc(html, &d);
	ts_params p = { .x = 60, .y = 60, .w = G.W - 120, .h = G.H - 160, .cols = argc > 4 ? atoi(argv[4]) : 1, .gap = 70,
	                .body_px = 46, .spacing = 1.45f, .justify = argc > 5, .images = true, .img_dir = argv[3] };
	if (p.cols == 2) { gfx_set_rotation(1); p.w = G.W - 120; p.h = G.H - 160; p.body_px = 40; }
	ts_layout L;
	ts_layout_doc(&d, &p, &L);
	printf("%zu blocks, %zu boxes, %zu pages, screen %dx%d\n", d.n, L.nboxes, L.npages, G.W, G.H);
	for (size_t i = 0; i < d.n && i < 8; i++) printf("  [%d] path=%s raw0=%u len=%zu nruns=%zu %.40s\n", d.v[i].type, d.v[i].path, d.v[i].raw ? d.v[i].raw[0] : 0, d.v[i].len, d.v[i].nruns, d.v[i].text);
	for (size_t pg = 0; pg < 2 && pg < L.npages; pg++) {
		gfx_clear();
		ts_draw_page(&d, &L, pg, hl, NULL, 2, 6, 2, 30);
		char out[64]; snprintf(out, sizeof out, "/tmp/page%zu.pgm", pg);
		gfx_screenshot(out);
	}
	long h = ts_hit(&L, 0, 300, L.boxes[L.page_start[0] + 3].y + 10);
	printf("hit box %ld\n", h);
	ts_free(&L); doc_free(&d); free(html); gfx_close();
}
