/* Shared application state and screen entry points */
#ifndef RK_APP_H
#define RK_APP_H

#include "api.h"
#include "config.h"
#include "dict.h"
#include "html.h"
#include "input.h"
#include "search.h"
#include "store.h"
#include "sync.h"
#include "typeset.h"
#include "ui.h"

#include <stdbool.h>
#include <time.h>

typedef enum {
	SCR_LIBRARY,
	SCR_LABELS,
	SCR_BROWSE,
	SCR_SETTINGS,   /* the menu, and its pages: */
	SCR_KEEP,       /* articles to keep */
	SCR_SYNCING,
	SCR_READING,
	SCR_DEVICE,     /* this Kindle: storage, exit, updates */
	SCR_SERVER,
	SCR_READER,
	SCR_CONTENTS,
	SCR_END,
	SCR_LOG,
} screen_id;

typedef enum {
	OV_NONE,
	OV_SORT,        /* library sort menu */
	OV_ITEM,        /* per-article actions */
	OV_LABEL_PICK,  /* choose a label (for rule, browse, item) */
	OV_MENU,        /* reader menu */
	OV_TEXT,        /* reading settings */
	OV_LIGHT,       /* frontlight */
	OV_SELECT,      /* highlight toolbar */
	OV_LINK,        /* reader: a tapped link */
	OV_DICT,        /* reader: what the dictionaries say */
	OV_KEYBOARD,    /* note editor in the reader */
	OV_COLLECTION,  /* pick a Readeck collection for the sync rule */
	OV_INPUT,       /* type a search or a link to save (library, Browse, Contents) */
	OV_FONT,        /* reader: pick a font (DejaVu, the Kindle's, My fonts) */
} overlay_id;

enum { LABEL_FOR_RULE = 1, LABEL_FOR_BROWSE, LABEL_FOR_ITEM, LABEL_FOR_LIBRARY };
enum { INPUT_SEARCH = 1, INPUT_LINK, INPUT_FIND, INPUT_FIND_HERE, INPUT_NOTE }; /* the server, a link, the Kindle, this article, a note on it */

typedef struct {
	rk_config cfg;
	rk_store  st;
	char      tmp[512];
	screen_id screen, prev_screen;
	overlay_id ov;
	bool      running;
	int       partials;
	bool      woke;
	bool      asleep;     /* the sleep screen is up: nothing draws over it */
	bool      wifi_ours;  /* we turned Wi-Fi on for something other than a sync, and it's still on */

	/* status */
	char      status[200];
	char      err[300];
	char      err_detail[1024];
	bool      err_open;
	time_t    synced_at;
	time_t    sync_tried_at; /* last sync started, whether or not it worked */
	bool      sync_failed;   /* ...and it didn't */
	bool      sync_quiet;    /* running one started by itself on wake: being offline isn't worth a banner */
	char      sync_msg[160]; /* background sync progress; "" when idle */
	char      sync_note[120]; /* quiet note from the last sync, e.g. articles it couldn't download */

	/* library */
	int       lib_filter;  /* 0 all, 1 in progress, 2 pinned, 3 favourites, 4 label, 5 found */
	char      lib_search[200];
	struct { char id[64]; char snippet[200]; }* found; /* what that search found */
	size_t    nfound;
	char      lib_label[128];
	size_t    lib_page;
	size_t*   vis;
	size_t    nvis;
	bool      hl_unsent;   /* some highlight or link is waiting to go up */
	char      item_id[64]; /* item for OV_ITEM / labels */
	int       label_for;
	size_t    label_page;

	/* browse */
	int       br_tab;      /* 0 reading list, 1 archived, 2 all */
	bool      br_oldest, br_favs;
	char      br_label[128];
	int       br_offset;
	long      br_total;
	jval*     br_items;
	char      br_msg[200];
	char      br_search[200]; /* full-text search, "" none */
	char      input[600];     /* OV_INPUT text */
	int       input_for;      /* INPUT_* */

	/* collections (sync settings) */
	jval*     colls;
	char      coll_msg[200];

	/* server setup */
	char      srv_server[512];
	char      srv_token[512];
	int       srv_focus;   /* 0 server, 1 token */
	bool      srv_use_token;
	bool      kb_shift, kb_sym;
	int       srv_stage;   /* 0 enter, 1 showing code, 2 done, 3 confirm: unsent changes for the old server,
	                       * 4 signed in: shows that, and no keyboard */
	char      srv_new_token[512]; /* stage 3: what we'd sign in with */
	int       srv_unsent;
	oauth_flow flow;
	time_t    next_poll;
	char      srv_msg[300];
	char      ip[64];
	char      setup_pin[8];

	/* reader */
	rk_item*  item;
	char      rid[64];
	doc       d;
	ts_layout L;
	size_t    page;
	char      img_dir[1200];
	rk_highlights hl;
	bool      selecting;
	uint32_t  sel_b0, sel_o0, sel_b1, sel_o1, anchor_b, anchor_o, anchor_e; /* anchor: the word held first */
	long      sel_hl;      /* existing highlight being edited, -1 = new */
	char      sel_color[16];
	char      note[4096];
	int       contents_tab;   /* 0 headings, 1 highlights, 2 find */
	char      find[200];      /* what to find in this article */
	size_t    contents_page;
	uint32_t  link;           /* OV_LINK: which of the article's links */
	bool      came_from_end;
} app_t;

extern app_t A;

/* actions (hit-box ids) */
enum {
	ACT_NONE = 0,
	/* library */
	A_LIB_BROWSE = 100, A_LIB_SYNC, A_LIB_SETTINGS, A_LIB_EXIT, A_LIB_FILTER, A_LIB_LABELS, A_LIB_SORT, A_LIB_OPEN,
	A_LIB_HOLD_HINT, A_LIB_PREV, A_LIB_NEXT, A_SORT_PICK, A_OV_CLOSE, A_ERR_RETRY, A_ERR_DETAILS, A_ERR_DISMISS,
	A_ITEM_OPEN, A_ITEM_FAV, A_ITEM_READ, A_ITEM_PIN, A_ITEM_LABELS, A_ITEM_REFRESH, A_ITEM_ARCHIVE, A_ITEM_REMOVE, A_ITEM_NOTE,
	A_LABEL_PICK, A_LABEL_PREV, A_LABEL_NEXT, A_LABEL_ANY, A_LIB_CLEAR_LABEL, A_LIB_FIND,
	/* labels screen */
	A_LABELS_BACK = 200, A_LABELS_FAVS, A_LABELS_PICK,
	/* browse */
	A_BR_BACK = 300, A_BR_TAB, A_BR_SORT, A_BR_LABEL, A_BR_FAVS, A_BR_GET, A_BR_GET_PAGE, A_BR_PREV, A_BR_NEXT, A_BR_RETRY,
	A_BR_SEARCH, A_BR_CLEAR_SEARCH, A_BR_SAVE_LINK, A_IN_GO, A_IN_CANCEL,
	/* settings */
	A_ST_BACK = 400, A_ST_GO, A_SS_MODE, A_SS_DEC, A_SS_INC, A_SS_POOL, A_SS_LABEL, A_SS_FAVS, A_SS_SHUFFLE,
	A_SS_FINISH, A_SS_ENDSCREEN, A_SS_ONOPEN, A_SS_ONEXIT, A_SS_SYNCNOW, A_SS_IMAGES, A_SS_COLL, A_COLL_PICK, A_COLL_NONE,
	A_DV_CLEAR_IMG = 500, A_DV_CLEAR_ALL, A_DV_SCHED, A_DV_EXIT, A_DV_WIFI, A_DV_UPDATE, A_DV_LOG, A_DV_RELAUNCH,
	/* server */
	A_SV_BACK = 600, A_SV_FOCUS, A_SV_CONNECT, A_SV_TOGGLE_TOKEN, A_SV_CANCEL, A_SV_KEY, A_SV_SIGNOUT, A_SV_SWITCH, A_SV_STAY, A_SV_CHANGE,
	/* reader */
	A_RD_LIBRARY = 700, A_RD_CONTENTS, A_RD_TEXT, A_RD_LIGHT, A_RD_FINISH, A_RD_ARCHIVE, A_RD_SLIDER, A_RD_START,
	A_TX_ROW, A_TX_DONE, A_FONT_PICK, A_FONT_BACK, A_LT_BRIGHT, A_LT_WARM, A_LT_PRESET, A_LT_DONE,
	A_SEL_COLOR, A_SEL_SAVE, A_SEL_NOTE, A_SEL_CANCEL, A_SEL_REMOVE, A_SEL_DICT, A_DICT_PREV, A_DICT_NEXT, A_DICT_CLOSE, A_LINK_SAVE, A_LINK_OPEN, A_LINK_CANCEL,
	A_CT_BACK, A_CT_TAB, A_CT_GO, A_CT_GOTO, A_CT_PREV, A_CT_NEXT, A_CT_FIND, A_CT_NOTE,
	A_END_ARCHIVE, A_END_READ, A_END_LEAVE, A_END_FAV, A_END_BACK, A_END_NEXT,
	A_LOG_BACK,
};

/* main.c */
void app_redraw(bool full);
void app_refresh(bool full);
void app_refresh_part(int y, int h); /* only these lines: quickly now, and neatly once it's quiet */
void app_status(const char* msg);
long app_ms(void);              /* a clock for measuring, in ms */
void app_save_soon(void);       /* save the library once the screen has been drawn, without waiting for it */
void app_sync(bool full);       /* full: in the background; false: push only, blocking (exit) */
void app_sync_auto(void);       /* on wake: sync if the last one is old enough, without a fuss */
bool app_syncing(void);
bool app_wifi(void);            /* make sure Wi-Fi is on, remembering if that was us... */
void app_wifi_done(void);       /* ...so it can go off again (if that's the setting) */
void lib_draw_sync_line(void);
void app_set_screen(screen_id s);
void app_save_settings(void);     /* once it's quiet */
void app_save_settings_now(void);
void app_fonts_changed(void);     /* load them again, whatever they were */
void app_apply_reading_settings(void);
int  app_body_px(void);
void app_clock(char* out, size_t n);
void app_battery(char* out, size_t n);
int  app_kindle_fonts(const char** names, int max); /* Kindle font families present on this device */
bool app_has_own_font(void);                       /* a font in fonts/own/ (or own_font) */

/* screens_lib.c */
void lib_draw(void);
void lib_action(const hit* h, const in_event* ev);
void lib_hold(int x, int y);
void labels_draw(void);
void labels_action(const hit* h);
void browse_open(void);
void browse_draw(void);
void browse_action(const hit* h);
void label_pick_draw(void);
void label_pick_action(const hit* h);
void log_draw(void);
void item_length(const rk_item* it, char* out, size_t n); /* "24 min", or "picture" */
void ask_open(int what, const char* text); /* the keyboard at the bottom, with a line to type in */
void ask_draw(void);
void note_open(const rk_item* it);         /* edit its note: A.note */
int  ask_action(const hit* h);             /* 1: go (A.input), -1: cancelled, 0: still typing */
int  lib_build_visible(void);
rk_item* lib_next_unread(const char* id); /* what follows this article in the library, NULL if nothing's left */

/* screens_settings.c */
void settings_draw(void);
void settings_action(const hit* h); /* NULL: a tap beside everything */
void server_open(void);
void server_close(void);
void server_draw(void);
void server_action(const hit* h);
void server_tick(void);
void server_fd(void);
void keyboard_draw(int y, int h);
void keyboard_type(char* buf, size_t n, int key);
bool keyboard_is_enter(int key); /* the keyboard's Next/Go key */
bool keyboard_changed(void);     /* did the last key change the keys themselves (shift, symbols)? */

/* screens_reader.c */
void reader_open(rk_item* it);
void reader_close(void);
void reader_draw(void);
void reader_event(const in_event* ev);
void reader_action(const hit* h, const in_event* ev);
void reader_relayout(void);
void reader_refit(bool fonts); /* the same, if the settings or fonts now make a difference to the layout */
void reader_save(void);
/* the reading settings, also shown on the Reading page: each row's choices, and picking one */
extern const char* const READING_LABELS[10];
int  reading_row(int r, const char* opts[3], int* sel);
void reading_set(int r, int i);
void font_sheet_draw(void);
bool font_pick(const hit* h); /* false: nothing picked */
void reader_idle(void);
void reader_reload_highlights(void); /* a background sync may have changed them */
void contents_draw(void);
void contents_action(const hit* h);
void end_draw(void);
void end_action(const hit* h);
void sleep_draw(void);
void finish_article(finish_action how, bool next);

#endif
