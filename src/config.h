/* Configuration: config.ini (hand-edited, optional) + settings.json (changed in the app).
 * settings.json wins for anything it contains. The token lives in data/token (0600). */
#ifndef RK_CONFIG_H
#define RK_CONFIG_H

#include <stdbool.h>

typedef enum { RULE_NEWEST, RULE_OLDEST, RULE_RANDOM, RULE_ALL } rule_mode;
typedef enum { POOL_UNREAD, POOL_READING, POOL_ALL } rule_pool;
typedef enum { SHUFFLE_SYNC, SHUFFLE_DAILY, SHUFFLE_NEVER } rule_shuffle;
typedef enum { FINISH_ARCHIVE, FINISH_READ, FINISH_NONE } finish_action;
typedef enum { SORT_ADDED_DESC, SORT_ADDED_ASC, SORT_LEN_ASC, SORT_LEN_DESC, SORT_PROGRESS, SORT_SITE, SORT_TITLE, SORT_SHUFFLE, SORT__COUNT } lib_sort;
typedef enum { FONT_SERIF, FONT_SANS, FONT_OWN, FONT_KINDLE } font_family;
typedef enum { SPACING_TIGHT, SPACING_NORMAL, SPACING_LOOSE } line_spacing;
typedef enum { MARGIN_NARROW, MARGIN_NORMAL, MARGIN_WIDE } margin_size;
typedef enum { ORIENT_PORTRAIT, ORIENT_LANDSCAPE, ORIENT_AUTO } orientation;
typedef enum { SCHED_OFF, SCHED_NIGHTLY, SCHED_6H } sync_schedule;

typedef struct {
	/* connection */
	char server[512];
	char token[512];
	char ca_bundle[512];
	char curl[256];
	char update_repo[256]; /* owner/repo on GitHub with release zips */

	/* paths */
	char base_dir[512];
	char data_dir[512];
	char fonts_dir[512];
	char dict_dir[512]; /* more dictionaries, besides data/dict and KOReader's */
	char own_font[512]; /* regular face of "My fonts"; siblings found by name */
	char kindle_font[64];  /* FONT_KINDLE: a family from kindle_fonts_dir, e.g. "Bookerly" */
	char kindle_fonts_dir[512]; /* the Kindle's own fonts (default /usr/java/lib/fonts) */

	/* sync rule */
	rule_mode    rule;
	int          rule_count;
	rule_pool    pool;
	char         rule_label[128]; /* "" = any */
	char         rule_collection[64];       /* Readeck collection id: when set it replaces pool/label/favourites */
	char         rule_collection_name[128];
	bool         rule_favs;
	rule_shuffle shuffle;
	bool         sync_on_start, sync_on_exit;
	int          sync_open_after_min; /* sync on open only if the last sync is older than this (0 = always) */
	int          max_articles;        /* the most RULE_ALL keeps */
	bool         download_images;

	/* end of article */
	finish_action finish;
	bool          show_end_screen;

	/* library */
	lib_sort sort;

	/* reading */
	font_family  font;
	int          font_size_pt;
	line_spacing spacing;
	margin_size  margins;
	bool         justify;
	bool         dark;
	orientation  orient;
	int          landscape_cols; /* 1 or 2 */
	bool         swap_page_keys;
	bool         show_images;

	/* device */
	sync_schedule schedule;
	bool          wifi_off_after_sync;
	bool          exit_to_home;
	int           dpi; /* 0 = auto (300 on Oasis) */

	char framework_mode[16];
} rk_config;

void config_defaults(rk_config* c, const char* base_dir);
int  config_load(rk_config* c, const char* ini_path);  /* key = value */
int  settings_load(rk_config* c);                      /* data/settings.json + data/token */
int  settings_save(const rk_config* c);
void config_normalise_server(char* server);

const char* rule_summary(const rk_config* c, char* buf, int n); /* "newest 50 unread" */

#endif
