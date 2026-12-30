#include "ui.h"

#include "../third_party/qrcodegen/qrcodegen.h"

#include <string.h>

float UI_S = 2.0f;

#define MAX_HITS 256
static hit hits[MAX_HITS];
static int nhits;

void ui_set_scale(void)
{
	int m = G.W < G.H ? G.W : G.H;
	UI_S  = (float) m / 632.0f;
}

void ui_reset_hits(void) { nhits = 0; }

void ui_hit(int x, int y, int w, int h, int action, int arg)
{
	if (nhits >= MAX_HITS) return;
	hits[nhits++] = (hit){ x, y, w, h, action, arg };
}

const hit* ui_find(int x, int y)
{
	for (int i = nhits - 1; i >= 0; i--) {
		const hit* h = &hits[i];
		if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) return h;
	}
	return NULL;
}

const char* ui_tail(const char* s, int w, uint8_t flags, int px)
{
	while (*s && gfx_text_width(s, flags, px) > w) {
		s++;
		while ((*s & 0xC0) == 0x80) s++;
	}
	return s;
}

int ui_line_h(int px) { return px * 135 / 100; }

void ui_button(int x, int y, int w, int h, const char* label, btn_style st, int px, int action, int arg)
{
	bool dark = st == BTN_PRIMARY || st == BTN_SELECTED;
	if (dark) gfx_fill(x, y, w, h, 0x00);
	else if (st == BTN_OUTLINE) gfx_frame(x, y, w, h, S(2) > 2 ? S(2) : 2, 0x00);
	else if (st == BTN_THIN) gfx_frame(x, y, w, h, 2, 0x00);
	if (label && *label) {
		if (dark) {
			gfx_text_inverse(x + S(6), y + (h - px) / 2, w - S(12), label, 0, px, AL_CENTER);
		} else {
			gfx_text(x + S(6), y + (h - px) / 2, w - S(12), label, 0, px, AL_CENTER);
		}
	}
	if (action) ui_hit(x, y, w, h, action, arg);
}

void ui_segmented(int x, int y, int w, int h, const char* const* labels, int n, int sel, int px, int action)
{
	if (n <= 0) return;
	int gap = S(4);
	int bw  = (w - gap * (n - 1)) / n;
	for (int i = 0; i < n; i++) {
		int bx = x + i * (bw + gap);
		ui_button(bx, y, i == n - 1 ? x + w - bx : bw, h, labels[i], i == sel ? BTN_SELECTED : BTN_OUTLINE, px, action, i);
	}
}

int ui_header(const char* title, const char* back, int back_action, const char* const* right, int nright,
              const int* right_actions, const int* right_widths)
{
	int hh = S(64);
	int px = S(16);
	int x  = 0;
	gfx_fill(0, 0, G.W, hh, 0xFF);
	if (back) {
		int bw = S(140);
		gfx_text(S(16), (hh - px) / 2, bw - S(20), back, 0, px, AL_LEFT);
		ui_hit(0, 0, bw, hh, back_action, 0);
		gfx_fill(bw, 0, 2, hh, 0xBB);
		x = bw;
	}
	int rx = G.W;
	for (int i = nright - 1; i >= 0; i--) {
		int bw = right_widths ? right_widths[i] : S(100);
		rx -= bw;
		gfx_fill(rx, 0, 2, hh, 0xBB);
		gfx_text(rx + S(6), (hh - px) / 2, bw - S(12), right[i], 0, px, AL_CENTER);
		ui_hit(rx, 0, bw, hh, right_actions[i], 0);
	}
	if (title) gfx_text(x + S(20), (hh - S(22)) / 2, rx - x - S(30), title, TX_BOLD, S(22), AL_LEFT);
	gfx_fill(0, hh - S(2), G.W, S(2), 0x00);
	return hh;
}

void ui_label(int x, int y, int w, const char* text, uint8_t flags, int px, int align)
{
	gfx_text(x, y, w, text, flags, px, align);
}

int ui_para(int x, int y, int w, const char* text, uint8_t flags, int px)
{
	int h = gfx_text_box(x, y, w, G.H - y, text, flags, px, false, true);
	gfx_text_box(x, y, w, G.H - y, text, flags, px, false, false);
	return h > 0 ? h : 0;
}

void ui_hline(int x, int y, int w, int t, uint8_t g) { gfx_fill(x, y, w, t, g); }

void ui_progress(int x, int y, int w, int h, int pct)
{
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	gfx_fill(x, y, w, h, 0xDD);
	gfx_fill(x, y, w * pct / 100, h, 0x00);
}

void ui_qr(const char* text, int x, int y, int size)
{
	static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
	if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
	                          qrcodegen_Mask_AUTO, true))
		return;
	int n    = qrcodegen_getSize(qr);
	int quiet = 2;
	int cell = size / (n + 2 * quiet);
	if (cell < 1) cell = 1;
	int ox = x + (size - cell * n) / 2, oy = y + (size - cell * n) / 2;
	gfx_fill(x, y, size, size, 0xFF);
	for (int r = 0; r < n; r++)
		for (int c = 0; c < n; c++)
			if (qrcodegen_getModule(qr, c, r)) gfx_fill(ox + c * cell, oy + r * cell, cell, cell, 0x00);
}
