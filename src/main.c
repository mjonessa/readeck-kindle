/* Readeck for Kindle — entry point, event loop, sync and shared helpers. */
#include "app.h"
#include "device.h"
#include "gfx.h"
#include "setupd.h"

#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

app_t A;
static volatile sig_atomic_t g_quit;
static const char* shot_dir;

static void on_signal(int s) { (void) s; g_quit = 1; }

/* ------------------------------------------------------------ helpers */

void app_clock(char* out, size_t n)
{
	time_t     t  = time(NULL);
	struct tm* tm = localtime(&t);
	strftime(out, n, "%H:%M", tm);
}

long app_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* ---- what can wait until the page is on the screen ----
 * Anything that waits for the flash or another process is done once nothing has happened for a
 * moment, so a page turn never waits for it. */
#define IDLE_MS 1500
#define SAVE_MAX_MS 15000 /* someone leafing through still gets their place saved this often */

static long idle_at;     /* when to do it, 0: nothing to do */
static long unsaved_at;  /* since when the library has changes that aren't saved, 0: none */
static bool battery_old;
static bool settings_unsaved;
static int  tidy_y0, tidy_y1; /* drawn with the quick, rough refresh: done again when it's quiet */

static void idle_soon(void) { idle_at = app_ms() + IDLE_MS; }

void app_save_soon(void)
{
	if (!unsaved_at) unsaved_at = app_ms();
	idle_soon();
}

static int  battery_level = -1;
static bool battery_charging;

static void battery_read(void)
{
	battery_level    = dev_battery();
	battery_charging = battery_level >= 0 && dev_charging();
	battery_old      = false;
}

static void save_now(void)
{
	if (!unsaved_at) return;
	if (store_save_behind(&A.st)) unsaved_at = 0;
	else idle_soon(); /* the last one is still being written */
}

static void idle_run(void)
{
	long now = app_ms();
	if (unsaved_at && now - unsaved_at >= SAVE_MAX_MS) save_now();
	if (!idle_at || now < idle_at) return;
	idle_at = 0;
	bool tidy = tidy_y1 > tidy_y0 && !A.asleep;
	if (tidy) gfx_refresh_rect(0, tidy_y0, G.W, tidy_y1 - tidy_y0, RF_PARTIAL);
	tidy_y0 = tidy_y1 = 0;
	save_now();
	if (settings_unsaved) app_save_settings_now();
	if (A.asleep) return;
	if (battery_old) battery_read();
	if (A.screen == SCR_READER) reader_idle();
}

void app_battery(char* out, size_t n)
{
	/* lipc calls spawn a process each: once a minute at most, and after drawing rather than before,
	 * so what's shown can be a page old. After a sleep it could be far off: then it's read first. */
	static time_t at;
	time_t        now   = time(NULL);
	if (!at || A.woke) {
		battery_read();
		at     = now;
		A.woke = false;
	} else if (now - at >= 60) {
		battery_old = true;
		at          = now;
	}
	int  level    = battery_level;
	bool charging = battery_charging;
	if (level < 0) out[0] = '\0';
	else snprintf(out, n, "%d%%%s", level, charging ? "+" : "");
}

int app_body_px(void) { return A.cfg.font_size_pt * G.dpi / 72; }

/* The quick refresh only knows black and white, which leaves the edges of letters rough */
void app_refresh_part(int y, int h)
{
	gfx_refresh_rect(0, y, G.W, h, RF_FAST);
	if (tidy_y1 <= tidy_y0) { tidy_y0 = y; tidy_y1 = y + h; }
	if (y < tidy_y0) tidy_y0 = y;
	if (y + h > tidy_y1) tidy_y1 = y + h;
	idle_soon();
}

void app_refresh(bool full)
{
	tidy_y0 = tidy_y1 = 0;
	if (full || ++A.partials >= 6) {
		A.partials = 0;
		gfx_refresh(RF_FULL);
	} else {
		gfx_refresh(RF_PARTIAL);
	}
}

void app_status(const char* msg)
{
	if (A.asleep) return;
	int px = S(14), h = S(44), y = G.H - h;
	gfx_fill(0, y, G.W, h, 0xFF);
	gfx_fill(0, y, G.W, S(2), 0x00);
	gfx_text(S(20), y + (h - px) / 2, G.W - S(40), msg, TX_ITALIC, px, AL_CENTER);
	gfx_refresh_rect(0, y, G.W, h, RF_FAST);
}

/* Every tap on a settings screen changes something: those wait for a quiet moment, too */
void app_save_settings(void)
{
	settings_unsaved = true;
	idle_soon();
}

void app_save_settings_now(void)
{
	settings_unsaved = false;
	settings_save(&A.cfg);
}

/* The Kindle's own reading fonts, loaded where they are (never copied or shipped):
 * regular, italic, bold, bold italic in kindle_fonts_dir */
static const struct {
	const char* name;
	const char* face[4];
} KINDLE_FONTS[] = {
	{ "Bookerly", { "Bookerly-Regular.ttf", "Bookerly-Italic.ttf", "Bookerly-Bold.ttf", "Bookerly-BoldItalic.ttf" } },
	{ "Caecilia", { "Caecilia_LT_65_Medium.ttf", "Caecilia_LT_66_Medium_Italic.ttf", "Caecilia_LT_75_Bold.ttf", "Caecilia_LT_76_Bold_Italic.ttf" } },
	{ "Palatino", { "Palatino-Regular.ttf", "Palatino-Italic.ttf", "Palatino-Bold.ttf", "Palatino-BoldItalic.ttf" } },
	{ "Baskerville", { "Baskerville-Regular.ttf", "Baskerville-Italic.ttf", "Baskerville-Bold.ttf", "Baskerville-BoldItalic.ttf" } },
	{ "Helvetica", { "Helvetica_LT_65_Medium.ttf", "Helvetica_LT_66_Medium_Italic.ttf", "Helvetica_LT_75_Bold.ttf", "Helvetica_LT_76_Bold_Italic.ttf" } },
	{ "Futura", { "Futura-Medium.ttf", "Futura-MediumOblique.ttf", "Futura-Bold.ttf", "Futura-BoldOblique.ttf" } },
	{ "Amazon Ember", { "Amazon-Ember-Regular.ttf", "Amazon-Ember-RegularItalic.ttf", "Amazon-Ember-Bold.ttf", "Amazon-Ember-BoldItalic.ttf" } },
	{ "OpenDyslexic", { "OpenDyslexic-Regular.otf", "OpenDyslexic-Italic.otf", "OpenDyslexic-Bold.otf", "OpenDyslexic-BoldItalic.otf" } },
};
#define NKINDLE_FONTS ((int) (sizeof(KINDLE_FONTS) / sizeof(KINDLE_FONTS[0])))

static bool kindle_font_paths(int i, char out[4][1200])
{
	for (int k = 0; k < 4; k++) snprintf(out[k], sizeof(out[k]), "%s/%s", A.cfg.kindle_fonts_dir, KINDLE_FONTS[i].face[k]);
	return !access(out[0], R_OK);
}

static bool own_font_paths(char own[4][1200], const char* const fallback[4]);

bool app_has_own_font(void)
{
	char        o[4][1200];
	const char* fb[4] = { "", "", "", "" };
	return own_font_paths(o, fb);
}

int app_kindle_fonts(const char** names, int max)
{
	int  n = 0;
	char p[4][1200];
	for (int i = 0; i < NKINDLE_FONTS && n < max; i++)
		if (kindle_font_paths(i, p)) names[n++] = KINDLE_FONTS[i].name;
	return n;
}

/* "My fonts": own_font, or the first .ttf/.otf in fonts/own/; variants by common suffixes */
static bool own_font_paths(char own[4][1200], const char* const fallback[4])
{
	char        dir[1100];
	snprintf(dir, sizeof(dir), "%s/own", A.cfg.fonts_dir);
	const char* base        = A.cfg.own_font;
	char        found[1200] = "";
	if (!base[0]) {
		char cmd[1300];
		snprintf(cmd, sizeof(cmd), "ls -1 '%s' 2>/dev/null | grep -i -E '\\.(ttf|otf)$' | grep -v -i -E 'bold|italic|oblique' | head -n 1", dir);
		FILE* p = popen(cmd, "r");
		if (p) {
			char line[600] = "";
			if (fgets(line, sizeof(line), p)) {
				line[strcspn(line, "\r\n")] = 0;
				if (line[0]) snprintf(found, sizeof(found), "%s/%s", dir, line);
			}
			pclose(p);
		}
		base = found;
	}
	if (!base[0] || access(base, R_OK)) return false;
	snprintf(own[0], sizeof(own[0]), "%s", base);
	const char* suf[4] = { "", "Italic", "Bold", "BoldItalic" };
	for (int i = 1; i < 4; i++) {
		char  stem[1100];
		snprintf(stem, sizeof(stem), "%s", base);
		char* dot = strrchr(stem, '.');
		char  ext[16];
		snprintf(ext, sizeof(ext), "%s", dot ? dot : ".ttf");
		if (dot) *dot = 0;
		char* dash = strrchr(stem, '-');
		if (dash && (strstr(dash, "Regular") || strstr(dash, "regular"))) *dash = 0;
		snprintf(own[i], sizeof(own[i]), "%s-%s%s", stem, suf[i], ext);
		if (access(own[i], R_OK)) snprintf(own[i], sizeof(own[i]), "%s", fallback[i]);
	}
	return true;
}

/* The interface is always DejaVu (it has every symbol the UI draws): Sans if that's the choice,
 * else Serif. Article text uses the chosen font: DejaVu, "My fonts" or one of the Kindle's. */
static char fonts_loaded[2048]; /* the choice they were loaded for */

void app_fonts_changed(void) { fonts_loaded[0] = '\0'; }

/* Returns false when they're loaded already */
static bool load_fonts(void)
{
	char want[sizeof(fonts_loaded)];
	snprintf(want, sizeof(want), "%d|%s|%s", (int) A.cfg.font, A.cfg.font == FONT_OWN ? A.cfg.own_font : "",
	         A.cfg.font == FONT_KINDLE ? A.cfg.kindle_font : "");
	if (!strcmp(want, fonts_loaded)) return false;
	snprintf(fonts_loaded, sizeof(fonts_loaded), "%s", want);
	char        r[4][1200];
	const char* reg[4];
	const char* serif[4] = { "DejaVuSerif.ttf", "DejaVuSerif-Italic.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSerif-BoldItalic.ttf" };
	const char* sans[4]  = { "DejaVuSans.ttf", "DejaVuSans-Oblique.ttf", "DejaVuSans-Bold.ttf", "DejaVuSans-BoldOblique.ttf" };
	const char** names   = A.cfg.font == FONT_SANS ? sans : serif;
	for (int i = 0; i < 4; i++) {
		snprintf(r[i], sizeof(r[i]), "%s/%s", A.cfg.fonts_dir, names[i]);
		reg[i] = r[i];
	}
	char mono[1200];
	snprintf(mono, sizeof(mono), "%s/DejaVuSansMono.ttf", A.cfg.fonts_dir);
	gfx_load_fonts(reg, mono);

	static char body[4][1200];
	const char* breg[4] = { body[0], body[1], body[2], body[3] };
	bool        have    = false;
	if (A.cfg.font == FONT_OWN) have = own_font_paths(body, reg);
	if (A.cfg.font == FONT_KINDLE) {
		for (int i = 0; i < NKINDLE_FONTS && !have; i++)
			if (!strcmp(KINDLE_FONTS[i].name, A.cfg.kindle_font)) have = kindle_font_paths(i, body);
		if (!have) fprintf(stderr, "readeck: Kindle font \"%s\" not found in %s\n", A.cfg.kindle_font, A.cfg.kindle_fonts_dir);
	}
	if (have && gfx_load_body_font(breg)) {
		fprintf(stderr, "readeck: couldn't load %s; articles use DejaVu\n", body[0]);
		have = false;
	}
	if (!have) gfx_load_body_font(NULL);
	return true;
}

/* Portrait, landscape, or (auto) whichever way the accelerometer says the Kindle is held */
static void apply_orientation(void)
{
	int sensed = input_orientation();
	if (A.cfg.orient == ORIENT_AUTO && sensed >= 0) gfx_set_turn(sensed);
	else if (A.cfg.orient != ORIENT_AUTO) gfx_set_rotation(A.cfg.orient == ORIENT_LANDSCAPE ? 1 : 0);
	input_set_geometry(G.native_w, G.native_h, G.turn, A.cfg.swap_page_keys);
}

void app_apply_reading_settings(void)
{
	apply_orientation();
	gfx_set_dark(A.cfg.dark);
	ui_set_scale();
	bool fonts = load_fonts();
	if (A.screen == SCR_READER || A.screen == SCR_CONTENTS || A.screen == SCR_END) reader_refit(fonts);
}

/* ------------------------------------------------------------ sync */

static void wifi_status(const char* m) { app_status(m); }

bool app_wifi(void)
{
	bool on = false, ok = dev_wifi_ensure(30, &on, app_status);
	A.wifi_ours |= on;
	return ok;
}

void app_wifi_done(void)
{
	if (!A.wifi_ours || app_syncing()) return; /* a running sync still needs it: asked again when it ends */
	A.wifi_ours = false;
	if (A.cfg.wifi_off_after_sync) dev_wifi_off();
}

/* Doesn't save the library: that's for the caller */
static void sync_finished(int rc, const sync_result* r)
{
	A.sync_note[0] = '\0';
	A.sync_failed  = rc != 0;
	bool quiet     = A.sync_quiet && rc == -1;
	A.sync_quiet   = false;
	if (quiet) { /* nobody asked for this one, and it's tried again later */
		snprintf(A.sync_note, sizeof(A.sync_note), "offline");
		fprintf(stderr, "readeck: sync on wake: %s\n", r->error);
	} else if (rc == 0) {
		A.err[0]       = '\0';
		A.synced_at    = time(NULL);
		int n = 0;
		if (r->not_downloaded)
			n = snprintf(A.sync_note, sizeof(A.sync_note), "%d not downloaded", r->not_downloaded);
		if (r->images_missing)
			snprintf(A.sync_note + n, sizeof(A.sync_note) - (size_t) n, "%simages missing in %d", n ? " \xC2\xB7 " : "", r->images_missing);
	} else {
		snprintf(A.err, sizeof(A.err), "%s%s", r->error[0] ? r->error : "Sync didn't finish.",
		         r->pending ? (r->pending == 1 ? " Your 1 change is saved and will go up next time."
		                                       : " Your changes are saved and will go up next time.")
		                    : "");
		snprintf(A.err_detail, sizeof(A.err_detail), "%s", r->detail);
		A.err_open = false;
	}
}

/* Blocking: only for the push before exit (the app is closing anyway) */
static void sync_blocking_push(void)
{
	app_status("Sending your changes\xE2\x80\xA6");
	bool turned_on = false;
	if (!dev_wifi_ensure(30, &turned_on, wifi_status)) {
		A.wifi_ours |= turned_on;
		return;
	}
	sync_result r;
	int         rc = sync_push_only(&A.cfg, &A.st, A.tmp, &r);
	A.wifi_ours |= turned_on;
	app_wifi_done();
	sync_finished(rc, &r);
	store_save(&A.st);
}

/* ---- background sync ----
 * A full sync runs in a forked child, which gets a copy-on-write snapshot of the library. It
 * syncs that copy, saves it as library.sync.json and reports progress down a pipe; the UI stays
 * live meanwhile. When the child is done we load its library and re-apply whatever the reader
 * changed locally in the meantime (local changes win, as everywhere else), then swap it in. */

typedef struct {
	char   id[64];
	int    progress;
	double pos;
	bool   pinned, excluded, want_archive, want_mark, mark_value, downloaded;
	char*  add_labels;
	char*  del_labels;
	char*  labels;
	bool   want_note;
	char*  note;
} snap_item;

static pid_t      bg_pid = -1;
static int        bg_fd  = -1;
static int        bg_wfd = -1; /* child side */
static snap_item* snap;
static size_t     nsnap;
static char       bg_buf[512];
static size_t     bg_len;

bool app_syncing(void) { return bg_pid > 0; }

static char* labels_joined(const rk_item* it)
{
	size_t n = 1;
	for (int i = 0; i < it->nlabels; i++) n += strlen(it->labels[i]) + 1;
	char* s = calloc(1, n);
	for (int i = 0; i < it->nlabels; i++) { strcat(s, it->labels[i]); strcat(s, ","); }
	return s;
}

static void snap_free(void)
{
	for (size_t i = 0; i < nsnap; i++) {
		free(snap[i].add_labels);
		free(snap[i].del_labels);
		free(snap[i].labels);
		free(snap[i].note);
	}
	free(snap);
	snap  = NULL;
	nsnap = 0;
}

static void snap_take(void)
{
	snap_free();
	snap  = calloc(A.st.count ? A.st.count : 1, sizeof(*snap));
	nsnap = A.st.count;
	for (size_t i = 0; i < nsnap; i++) {
		const rk_item* it = &A.st.items[i];
		snap_item*     s  = &snap[i];
		snprintf(s->id, sizeof(s->id), "%s", it->id);
		s->progress     = it->progress;
		s->pos          = it->pos;
		s->pinned       = it->pinned;
		s->excluded     = it->excluded;
		s->want_archive = it->want_archive;
		s->want_mark    = it->want_mark;
		s->mark_value   = it->mark_value;
		s->downloaded   = it->downloaded;
		s->add_labels   = strdup(it->add_labels ? it->add_labels : "");
		s->del_labels   = strdup(it->del_labels ? it->del_labels : "");
		s->labels       = labels_joined(it);
		s->want_note    = it->want_note;
		s->note         = strdup(it->note);
	}
}

static const snap_item* snap_find(const char* id)
{
	static size_t at; /* they're in the library's order, which is how they're asked for */
	for (size_t k = 0; k < nsnap; k++, at++) {
		if (at >= nsnap) at = 0;
		if (!strcmp(snap[at].id, id)) return &snap[at];
	}
	return NULL;
}

static bool str_differs(const char* a, const char* b) { return strcmp(a ? a : "", b ? b : ""); }

/* did the UI change this item while the sync ran? */
static bool changed_since_snap(const rk_item* it)
{
	const snap_item* s = snap_find(it->id);
	if (!s) return true; /* added meanwhile */
	char* l    = labels_joined(it);
	bool  diff = s->progress != it->progress || s->pos != it->pos || s->pinned != it->pinned ||
	            s->excluded != it->excluded || s->want_archive != it->want_archive || s->want_mark != it->want_mark ||
	            s->mark_value != it->mark_value || s->downloaded != it->downloaded ||
	            str_differs(s->add_labels, it->add_labels) || str_differs(s->del_labels, it->del_labels) ||
	            strcmp(s->labels, l) || s->want_note != it->want_note || strcmp(s->note, it->note);
	free(l);
	return diff;
}

/* Take over what the reader did while the sync ran, and only that: the rest is newer in the sync's
 * copy. was: the item when the sync started, NULL to take everything. */
static void copy_local(rk_item* d, const rk_item* s, const snap_item* was)
{
	if (!was || was->progress != s->progress || was->pos != s->pos) {
		d->dirty      = d->dirty || (s->dirty && (!was || was->progress != s->progress));
		d->progress   = s->progress;
		d->pos        = s->pos;
		d->changed_at = s->changed_at;
	}
	if (!was || was->pinned != s->pinned) d->pinned = s->pinned;
	if (!was || was->excluded != s->excluded) d->excluded = s->excluded;
	if (!was || was->want_archive != s->want_archive) {
		d->want_archive = s->want_archive;
		d->archive_sent = s->archive_sent;
	}
	if (!was || was->want_mark != s->want_mark || was->mark_value != s->mark_value) {
		d->want_mark  = s->want_mark;
		d->mark_value = s->mark_value;
	}
	if (!was || was->want_note != s->want_note || strcmp(was->note, s->note)) {
		/* the sync has sent the note as it was, and that's what Readeck has now; or it found another
		 * there, which mustn't be lost: push_item puts the two together */
		bool sent = was && !d->want_note && !strcmp(d->note, was->note);
		item_set_str(&d->note_base, sent ? was->note : !was && !s->want_note ? s->note : s->note_base);
		item_set_str(&d->note, s->note);
		d->want_note = strcmp(d->note, d->note_base) != 0;
	}
	char* labels = labels_joined(s);
	if (!was || str_differs(was->add_labels, s->add_labels) || str_differs(was->del_labels, s->del_labels) ||
	    strcmp(was->labels, labels)) {
		item_set_str(&d->add_labels, s->add_labels);
		item_set_str(&d->del_labels, s->del_labels);
		item_set_labels(d, (const char* const*) s->labels, s->nlabels);
	}
	free(labels);
	if (s->excluded || (was && was->downloaded && !s->downloaded)) { /* removed from the Kindle meanwhile: files are gone */
		d->downloaded = s->downloaded;
		d->bytes      = s->bytes;
	}
}

static void copy_meta(rk_item* d, const rk_item* s)
{
	item_set_str(&d->title, s->title);
	item_set_str(&d->site, s->site);
	item_set_str(&d->url, s->url);
	item_set_str(&d->authors, s->authors);
	item_set_str(&d->picture, s->picture);
	item_set_str(&d->about, s->about);
	snprintf(d->published, sizeof(d->published), "%s", s->published);
	snprintf(d->updated, sizeof(d->updated), "%s", s->updated);
	snprintf(d->created, sizeof(d->created), "%s", s->created);
	d->word_count       = s->word_count;
	d->server_progress  = s->server_progress;
	d->server_marked    = s->server_marked;
	d->has_article      = s->has_article;
	d->downloaded       = s->downloaded;
	d->downloaded_words = s->downloaded_words;
	d->dl_failed        = s->dl_failed;
	d->images_done      = s->images_done;
	d->image_tries      = s->image_tries;
	d->hl_stale         = s->hl_stale;
	d->archive_sent     = s->archive_sent;
	d->bytes            = s->bytes;
	d->in_rule          = s->in_rule;
	d->in_collection    = s->in_collection;
}

static void bg_report(const char* msg, int done, int total)
{
	char line[300];
	int  n = snprintf(line, sizeof(line), "%d\t%d\t%s\n", done, total, msg);
	if (bg_wfd >= 0 && n > 0 && write(bg_wfd, line, (size_t) (n < (int) sizeof(line) ? n : (int) sizeof(line) - 1)) < 0) {}
}
static void bg_cb(void* u, const char* msg, int done, int total) { (void) u; bg_report(msg, done, total); }
static void bg_wifi_status(const char* m) { bg_report(m, 0, 0); }

static void result_path(char* p, size_t n) { snprintf(p, n, "%s/sync-result.bin", A.tmp); }

static void clear_sync_files(void)
{
	char p[1200];
	snprintf(p, sizeof(p), "%s/library.sync.json", A.st.dir);
	unlink(p);
	snprintf(p, sizeof(p), "%s/library.sync.json.bak", A.st.dir);
	unlink(p);
}

static void bg_child(void)
{
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	/* reading comes first: unpacking and downloading (curl inherits this) get what's left over */
	if (nice(10) == -1) {}
#ifdef SYS_ioprio_set
	syscall(SYS_ioprio_set, 1 /* this process */, 0, 2 << 13 | 7 /* best effort, lowest */);
#endif
	snprintf(A.st.file, sizeof(A.st.file), "library.sync.json");
	sync_result r;
	memset(&r, 0, sizeof(r));
	int  rc        = -1;
	bool turned_on = false;
	if (dev_wifi_ensure(30, &turned_on, bg_wifi_status)) {
		rc = sync_run(&A.cfg, &A.st, A.tmp, bg_cb, NULL, &r);
		if (turned_on && A.cfg.wifi_off_after_sync) dev_wifi_off();
	} else {
		snprintf(r.error, sizeof(r.error), "Wi-Fi didn't connect. Your changes are saved on the Kindle and will go up next time.");
		snprintf(r.detail, sizeof(r.detail), "Wi-Fi: not connected after 30 s\n");
		rc = -1;
		if (turned_on && A.cfg.wifi_off_after_sync) dev_wifi_off();
	}
	store_save(&A.st); /* -> library.sync.json */
	char p[1200];
	result_path(p, sizeof(p));
	FILE* f = fopen(p, "wb");
	if (f) {
		if (fwrite(&rc, sizeof(rc), 1, f) != 1 || fwrite(&r, sizeof(r), 1, f) != 1) {}
		fclose(f);
	}
	fflush(stderr);
	_exit(0);
}

void app_sync(bool full)
{
	if (!full) { sync_blocking_push(); return; }
	A.sync_quiet = false; /* asked for, even if one is running already */
	if (bg_pid > 0) return; /* already running */
	char p[1200];
	result_path(p, sizeof(p));
	unlink(p);
	clear_sync_files(); /* never merge a leftover from an earlier run */
	int fds[2];
	if (pipe(fds)) { fprintf(stderr, "readeck: pipe: %s\n", strerror(errno)); return; }
	store_save(&A.st); /* the child starts from what's on disk too */
	snap_take();
	fflush(stderr);
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		snap_free();
		fprintf(stderr, "readeck: fork: %s\n", strerror(errno));
		return;
	}
	if (pid == 0) {
		close(fds[0]);
		bg_wfd = fds[1];
		bg_child();
	}
	close(fds[1]);
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	A.sync_tried_at = time(NULL);
	bg_pid = pid;
	bg_fd  = fds[0];
	bg_len = 0;
	input_watch_sync(bg_fd);
	snprintf(A.sync_msg, sizeof(A.sync_msg), "Syncing\xE2\x80\xA6");
	if (A.screen == SCR_LIBRARY) lib_draw_sync_line();
}

static bool sync_overdue(void)
{
	long age = (long) time(NULL) - A.st.last_sync_at;
	return !A.st.last_sync_at || A.cfg.sync_open_after_min <= 0 || age < 0 || age >= (long) A.cfg.sync_open_after_min * 60L;
}

/* Woken up: someone who leaves Readeck open never goes through the sync on open. Same setting, same
 * limit. After a failure (Wi-Fi off, usually) wait as long again, rather than retry on every wake. */
void app_sync_auto(void)
{
	if (!A.cfg.sync_on_start || !A.cfg.server[0] || !A.cfg.token[0] || getenv("RK_NO_SYNC")) return;
	if (app_syncing() || A.screen == SCR_SERVER || !sync_overdue()) return;
	if (A.sync_failed) {
		long since = (long) (time(NULL) - A.sync_tried_at);
		long wait  = A.cfg.sync_open_after_min > 15 ? A.cfg.sync_open_after_min * 60L : 15 * 60L;
		if (since >= 0 && since < wait) return;
	}
	app_sync(true);
	A.sync_quiet = true;
}

static void bg_merge_and_finish(void)
{
	int st = 0;
	waitpid(bg_pid, &st, 0);
	bg_pid = -1;
	close(bg_fd);
	bg_fd = -1;
	input_watch_sync(-1);
	A.sync_msg[0] = '\0';

	int         rc = -2;
	sync_result r;
	memset(&r, 0, sizeof(r));
	char p[1200];
	result_path(p, sizeof(p));
	FILE* f = fopen(p, "rb");
	if (f) {
		if (fread(&rc, sizeof(rc), 1, f) != 1 || fread(&r, sizeof(r), 1, f) != 1) rc = -2;
		fclose(f);
		unlink(p);
	}
	rk_store nst;
	if (store_open_file(&nst, A.st.dir, "library.sync.json") == 0) {
		/* re-apply what changed here while the sync ran */
		for (size_t i = 0; i < A.st.count; i++) {
			const rk_item* old = &A.st.items[i];
			rk_item*       n   = store_find(&nst, old->id);
			/* a highlight made while the sync was dropping its article: that's a change too */
			bool hl = !n && !r.switched && hl_any_pending(&A.st, old->id);
			if (!hl && !changed_since_snap(old)) continue;
			if (!n && r.switched) continue; /* another server's article */
			const snap_item* was = n ? snap_find(old->id) : NULL;
			if (!n) { /* added here meanwhile (or dropped by the sync while being changed): keep it */
				n = store_add(&nst, old->id);
				if (!n) continue;
				copy_meta(n, old);
				char p2[1200];
				store_article_path(&A.st, old->id, p2, sizeof(p2));
				if (access(p2, F_OK)) n->downloaded = false; /* its files went with it */
			}
			copy_local(n, old, was);
		}
		nst.file[0] = '\0';
		store_close(&A.st);
		A.st = nst;
		clear_sync_files();
		if (A.rid[0]) A.item = store_find(&A.st, A.rid);
		reader_reload_highlights();
	} else {
		if (rc == 0) rc = -2;
		if (!r.error[0]) snprintf(r.error, sizeof(r.error), "The sync stopped unexpectedly.");
		snprintf(r.detail + strlen(r.detail), sizeof(r.detail) - strlen(r.detail), "sync child exit status %d\n", st);
	}
	snap_free();
	sync_finished(rc, &r);
	app_save_soon();
	save_now();
	lib_build_visible();
	if (A.screen != SCR_BROWSE && A.screen != SCR_SERVER) app_wifi_done(); /* those two do it when you leave */
	/* don't flash the page someone is reading; lists and the library show the new state */
	if (A.screen != SCR_READER && A.screen != SCR_CONTENTS && A.screen != SCR_END) app_redraw(false);
}

/* progress lines from the child: "done\ttotal\tmessage\n" */
static void bg_read(void)
{
	if (!A.asleep) dev_poke_idle(false); /* a long first sync isn't cut short by the idle timer */
	for (;;) {
		ssize_t n = read(bg_fd, bg_buf + bg_len, sizeof(bg_buf) - 1 - bg_len);
		if (n > 0) {
			bg_len += (size_t) n;
			bg_buf[bg_len] = '\0';
			char* nl;
			while ((nl = strchr(bg_buf, '\n'))) {
				*nl        = '\0';
				int   done = 0, total = 0;
				char* t1   = strchr(bg_buf, '\t');
				char* t2   = t1 ? strchr(t1 + 1, '\t') : NULL;
				if (t2) {
					done  = atoi(bg_buf);
					total = atoi(t1 + 1);
					if (total > 0) snprintf(A.sync_msg, sizeof(A.sync_msg), "%s (%d of %d)", t2 + 1, done + 1, total);
					else snprintf(A.sync_msg, sizeof(A.sync_msg), "%s\xE2\x80\xA6", t2 + 1);
				}
				size_t used = (size_t) (nl + 1 - bg_buf);
				memmove(bg_buf, nl + 1, bg_len - used + 1);
				bg_len -= used;
			}
			if (bg_len >= sizeof(bg_buf) - 1) bg_len = 0; /* overlong line: drop it */
			continue;
		}
		if (n == 0) { bg_merge_and_finish(); return; } /* child closed the pipe: done */
		if (errno == EINTR) continue;
		break; /* EAGAIN: wait for more */
	}
	if (A.screen == SCR_LIBRARY) lib_draw_sync_line();
}

/* quitting mid-sync: let it finish (it's usually close), so nothing is half-merged */
static void bg_wait(void)
{
	if (bg_pid <= 0) return;
	app_status("Finishing the sync\xE2\x80\xA6");
	fcntl(bg_fd, F_SETFL, fcntl(bg_fd, F_GETFL) & ~O_NONBLOCK);
	while (bg_pid > 0) bg_read();
}

/* ------------------------------------------------------------ screens */

void app_set_screen(screen_id s)
{
	if (A.screen == SCR_SERVER && s != SCR_SERVER) server_close();
	A.prev_screen = A.screen;
	A.screen      = s;
	A.ov          = OV_NONE;
	if (s == SCR_LIBRARY) lib_build_visible();
	app_redraw(true);
}

void app_redraw(bool full)
{
	if (A.asleep) return; /* a sync that ends now shows on waking */
	ui_reset_hits();
	gfx_clear();
	switch (A.screen) {
	case SCR_LIBRARY: lib_draw(); break;
	case SCR_LABELS: labels_draw(); break;
	case SCR_BROWSE: browse_draw(); break;
	case SCR_SETTINGS:
	case SCR_KEEP:
	case SCR_SYNCING:
	case SCR_READING:
	case SCR_DEVICE: settings_draw(); break;
	case SCR_SERVER: server_draw(); break;
	case SCR_READER: reader_draw(); break;
	case SCR_CONTENTS: contents_draw(); break;
	case SCR_END: end_draw(); break;
	case SCR_LOG: log_draw(); break;
	}
	if (A.ov == OV_LABEL_PICK) label_pick_draw();
	app_refresh(full);
	idle_soon();
}

static void dispatch_tap(const in_event* ev)
{
	const hit* h = ui_find(ev->x, ev->y);
	if (A.ov == OV_LABEL_PICK) {
		if (h && (h->action == A_LABEL_PICK || h->action == A_LABEL_PREV || h->action == A_LABEL_NEXT ||
		          h->action == A_LABEL_ANY || h->action == A_OV_CLOSE))
			label_pick_action(h);
		else { A.ov = OV_NONE; app_redraw(false); }
		return;
	}
	switch (A.screen) {
	case SCR_LIBRARY: lib_action(h, ev); break;
	case SCR_LABELS: if (h) labels_action(h); break;
	case SCR_BROWSE: if (h) browse_action(h); break;
	case SCR_SETTINGS:
	case SCR_KEEP:
	case SCR_SYNCING:
	case SCR_READING:
	case SCR_DEVICE: settings_action(h); break;
	case SCR_SERVER: if (h) server_action(h); break;
	case SCR_READER: reader_action(h, ev); break;
	case SCR_CONTENTS: if (h) contents_action(h); break;
	case SCR_END: if (h) end_action(h); break;
	case SCR_LOG: if (h) { A.screen = A.prev_screen == SCR_LOG ? SCR_LIBRARY : A.prev_screen; app_redraw(true); } break;
	}
}

static void page_event(int dir)
{
	in_event e;
	memset(&e, 0, sizeof(e));
	e.kind = dir > 0 ? IN_KEY_FWD : IN_KEY_BACK;
	if (A.screen == SCR_READER && A.ov != OV_LABEL_PICK) { reader_event(&e); return; }
	hit h  = { 0, 0, 0, 0, 0, 0 };
	if (A.ov == OV_LABEL_PICK) { h.action = dir > 0 ? A_LABEL_NEXT : A_LABEL_PREV; label_pick_action(&h); return; }
	switch (A.screen) {
	case SCR_LIBRARY: h.action = dir > 0 ? A_LIB_NEXT : A_LIB_PREV; lib_action(&h, &e); break;
	case SCR_LABELS: h.action = dir > 0 ? A_LABEL_NEXT : A_LABEL_PREV; labels_action(&h); break;
	case SCR_BROWSE: h.action = dir > 0 ? A_BR_NEXT : A_BR_PREV; browse_action(&h); break;
	case SCR_CONTENTS: h.action = dir > 0 ? A_CT_NEXT : A_CT_PREV; contents_action(&h); break;
	case SCR_END: if (dir > 0) { h.action = A_END_ARCHIVE + (int) A.cfg.finish; end_action(&h); } else { h.action = A_END_BACK; end_action(&h); } break;
	default: break;
	}
}

static void handle(const in_event* ev)
{
	if (A.asleep && ev->kind >= IN_TAP && ev->kind <= IN_KEY_BACK) { /* somehow awake without being told */
		A.asleep = false;
		app_redraw(true);
		return;
	}
	switch (ev->kind) {
	case IN_TAP: dispatch_tap(ev); break;
	case IN_HOLD:
	case IN_DRAG:
	case IN_HOLD_END:
		if (A.screen == SCR_READER) reader_event(ev);
		else if (A.screen == SCR_LIBRARY && ev->kind == IN_HOLD) lib_hold(ev->x, ev->y);
		break;
	case IN_SWIPE:
		if (A.screen == SCR_READER) { reader_event(ev); break; }
		if (abs(ev->dx) > abs(ev->dy)) page_event(ev->dx < 0 ? 1 : -1);
		break;
	case IN_KEY_FWD: page_event(1); break;
	case IN_KEY_BACK: page_event(-1); break;
	case IN_SLEEP:
		if (A.screen == SCR_READER) reader_save();
		ui_reset_hits();
		gfx_clear();
		sleep_draw();
		gfx_refresh(RF_FULL);
		store_save(&A.st); /* for certain, before it's suspended */
		unsaved_at = 0;
		if (settings_unsaved) app_save_settings_now();
		A.asleep = true;
		break;
	case IN_WAKE:
		A.asleep = false;
		A.woke = true;
		app_redraw(true); /* the page first; the sync runs behind it */
		app_sync_auto();
		break;
	case IN_SYNC: bg_read(); break;
	case IN_ORIENT: {
		if (A.cfg.orient != ORIENT_AUTO) break;
		int was = G.turn, landscape = G.rotation;
		apply_orientation();
		if (G.turn == was) break;
		fprintf(stderr, "readeck: auto-rotate: held at turn %d, screen now turn %d (%dx%d)\n", ev->x, G.turn, G.W, G.H);
		if (G.rotation != landscape) ui_set_scale();
		/* the layout depends on the page size; upside down keeps it, so the page stays put */
		if (A.screen == SCR_READER || A.screen == SCR_CONTENTS || A.screen == SCR_END) {
			if (G.rotation != landscape) { app_status("Laying out pages\xE2\x80\xA6"); reader_relayout(); }
		}
		app_redraw(true);
		break;
	}
	case IN_TICK:
		if (A.screen == SCR_SERVER) server_tick();
		break;
	case IN_FD:
		if (A.screen == SCR_SERVER) server_fd();
		break;
	case IN_SHOT:
		if (shot_dir) {
			char p[PATH_MAX];
			snprintf(p, sizeof(p), "%s/%s.pgm", shot_dir, ev->name);
			gfx_screenshot(p);
		}
		break;
	case IN_QUIT: A.running = false; break;
	default: break;
	}
}

static void base_dir_from(const char* argv0, char* out, size_t n)
{
	char buf[PATH_MAX];
	if (!realpath(argv0, buf)) snprintf(buf, sizeof(buf), "%s", argv0);
	char* s = strrchr(buf, '/');
	if (s) *s = '\0';
	s = strrchr(buf, '/');
	if (s && !strcmp(s, "/bin")) *s = '\0';
	snprintf(out, n, "%s", buf);
}

int main(int argc, char** argv)
{
	memset(&A, 0, sizeof(A));
	char base[PATH_MAX];
	if (argc > 1) snprintf(base, sizeof(base), "%s", argv[1]);
	else base_dir_from(argv[0], base, sizeof(base));
	snprintf(A.tmp, sizeof(A.tmp), "%s", getenv("RK_TMP") ? getenv("RK_TMP") : "/tmp/readeck-kindle");
	mkdir(A.tmp, 0700);
	shot_dir = getenv("RK_SHOTS");

	config_defaults(&A.cfg, base);
	char p[PATH_MAX];
	snprintf(p, sizeof(p), "%s/config.ini", base);
	config_load(&A.cfg, p);
	settings_load(&A.cfg);

	if (gfx_open(A.cfg.dpi)) { fprintf(stderr, "readeck: can't open the framebuffer\n"); return 1; }
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGPIPE, SIG_IGN);
	input_open();
	app_apply_reading_settings();

	/* a background sync (rk-cli) may be writing the library: let it finish rather than load a copy
	 * it's about to replace, or have it overwrite what we change */
	int lock = store_lock(A.cfg.data_dir, 0);
	if (lock == -1) {
		gfx_clear();
		app_status("Waiting for the background sync to finish\xE2\x80\xA6");
		lock = store_lock(A.cfg.data_dir, 600);
		if (lock == -1) fprintf(stderr, "readeck: the library is still locked after 10 min; going ahead\n");
	}
	bool unreadable = store_open(&A.st, A.cfg.data_dir) != 0;
	store_set_open(&A.st, NULL); /* left by a crash */
	if (unreadable) fprintf(stderr, "readeck: library.json unreadable, starting fresh\n");

	A.running = true;
	A.screen  = SCR_LIBRARY;
	A.sel_hl  = -1;
	lib_build_visible();
	if (!A.cfg.server[0] || !A.cfg.token[0]) {
		A.screen = SCR_SERVER;
		server_open();
	}
	app_redraw(true);
	if (A.screen == SCR_LIBRARY && A.cfg.sync_on_start && sync_overdue() && !getenv("RK_NO_SYNC")) app_sync(true);

	dev_poke_idle(true);
	while (A.running && !g_quit) {
		int timeout = A.screen == SCR_SERVER ? 1000 : -1;
		if (idle_at) {
			long left = idle_at - app_ms();
			if (left < 0) left = 0;
			if (timeout < 0 || left < timeout) timeout = (int) left;
		}
		in_event ev = input_wait(timeout);
		handle(&ev);
		if (ev.kind >= IN_TAP && ev.kind <= IN_KEY_BACK) dev_poke_idle(false);
		else if (ev.kind == IN_WAKE) dev_poke_idle(true);
		idle_run();
	}

	A.asleep = false;
	if (settings_unsaved) app_save_settings_now();
	if (g_quit && bg_pid > 0) kill(bg_pid, SIGTERM); /* killed: don't hang around */
	bg_wait();
	if (A.screen == SCR_READER) reader_save();
	store_set_open(&A.st, NULL);
	store_save(&A.st);
	if (A.cfg.sync_on_exit && store_unsent(&A.st) && !g_quit && !getenv("RK_NO_SYNC")) app_sync(false);
	app_wifi_done();
	server_close();
	/* tell the launcher where to go */
	snprintf(p, sizeof(p), "%s/exit-home", A.tmp);
	if (A.cfg.exit_to_home) write_file_atomic(p, "1\n", 2);
	else unlink(p);
	ui_reset_hits();
	gfx_clear();
	gfx_refresh(RF_FULL);
	if (G.quarter) gfx_set_rotation(0);
	input_close();
	gfx_close();
	store_close(&A.st);
	store_unlock(lock);
	free(A.vis);
	return 0;
}
