/* Tiny immediate-mode widget kit: every draw registers hit boxes; taps are looked up afterwards. */
#ifndef RK_UI_H
#define RK_UI_H

#include "gfx.h"

#include <stdbool.h>

extern float UI_S; /* scale from the 632-px-wide mockups to the screen */
#define S(v) ((int) ((v) * UI_S + 0.5f))

typedef struct {
	int x, y, w, h;
	int action, arg;
} hit;

void ui_set_scale(void);
void ui_reset_hits(void);
void ui_hit(int x, int y, int w, int h, int action, int arg);
const hit* ui_find(int x, int y);

typedef enum { BTN_OUTLINE, BTN_PRIMARY, BTN_THIN, BTN_PLAIN, BTN_SELECTED } btn_style;

void ui_button(int x, int y, int w, int h, const char* label, btn_style st, int px, int action, int arg);
/* segmented control: n options, selected index; taps report action with arg = index */
void ui_segmented(int x, int y, int w, int h, const char* const* labels, int n, int selected, int px, int action);
/* header bar with optional back button and up to 4 right buttons; returns bar height */
int  ui_header(const char* title, const char* back, int back_action, const char* const* right, int nright,
               const int* right_actions, const int* right_widths);
void ui_label(int x, int y, int w, const char* text, uint8_t flags, int px, int align);
int  ui_para(int x, int y, int w, const char* text, uint8_t flags, int px); /* wrapped; returns height */
void ui_hline(int x, int y, int w, int thick, uint8_t gray);
void ui_progress(int x, int y, int w, int h, int pct);
void ui_qr(const char* text, int x, int y, int size);
int  ui_line_h(int px);
/* the end of a text being typed, as much as fits in w: the cursor stays in sight */
const char* ui_tail(const char* s, int w, uint8_t flags, int px);

#endif
