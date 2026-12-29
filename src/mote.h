/* mote.h - every interface in the program lives here.
 *
 * Layout of the code:
 *   src/            the core (always built)
 *   src/modules/    optional features, switched on and off in modules.mk
 *   src/backends/   display systems, also chosen in modules.mk
 *
 * A module is one .c file that ends with a MODULE(name) block. Nothing else in
 * the tree needs to know that it exists: the linker collects the blocks into
 * a table, and the core walks that table.
 */
#ifndef MOTE_H
#define MOTE_H

#include <stddef.h>
#include <stdint.h>

#define MOTE_VERSION "1.0"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

#define LEN(a) ((int)(sizeof(a) / sizeof(*(a))))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

/* ------------------------------------------------------------------ cells */

/* cell.attr bits */
enum {
	BOLD = 1, DIM = 2, ITALIC = 4, UNDER = 8, REVERSE = 16, HIDDEN = 32,
	STRIKE = 64,
	WIDE = 128,    /* first half of a two-column character */
	SPACER = 256,  /* second half of a two-column character */
	WRAP = 512,    /* set on the last cell of a row that continues below */
};
#define STYLE_BITS (BOLD | DIM | ITALIC | UNDER | REVERSE | HIDDEN | STRIKE)

/* One character on screen: 8 bytes. A cp of 0 means "never written". A cp of
 * CLUSTER or more is an index into the table of base + combining marks. */
struct cell {
	u32 cp : 21, attr : 11;
	u16 fg, bg;
};
#define CLUSTER 0x110000u

/* Values of cell.fg and cell.bg. True colours are interned in a table that is
 * only allocated once a program uses them. */
enum {
	C_DEFAULT = 0,
	C_PALETTE = 1,                 /* 1..256: palette entry 0..255 */
	C_SEL_FG = 257, C_SEL_BG, C_CUR_FG, C_CUR_BG,
	C_RGB = 264,                   /* index into the true colour table */
};

/* ------------------------------------------------------------------- grid */

struct cursor {
	short x, y;
	struct cell pen;
	u8 pending;          /* the next character wraps first */
	u8 origin;
	u8 gl, g[4];         /* character sets; 1 = line drawing */
};

struct screen {
	struct cell *cells;
	u16 *map;            /* screen row -> row in cells; scrolling rotates it */
	struct cursor cur;   /* position kept while the other screen is shown */
	struct cursor saved; /* DECSC */
};

/* term.mode bits */
enum {
	M_WRAP = 1, M_INSERT = 2, M_APPCURSOR = 4, M_APPKEYPAD = 8, M_REVERSE = 16,
	M_SHOWCURSOR = 32, M_MOUSE_CLICK = 64, M_MOUSE_DRAG = 128,
	M_MOUSE_MOVE = 256, M_MOUSE_SGR = 512, M_FOCUS = 1024, M_PASTE = 2048,
	M_ALTSCROLL = 4096, M_SYNC = 8192, M_CRLF = 16384, M_ALT = 32768,
	M_MOUSE_X10 = 65536,
};
#define M_MOUSE (M_MOUSE_CLICK | M_MOUSE_DRAG | M_MOUSE_MOVE | M_MOUSE_X10)

struct term {
	int cols, rows;
	struct screen main, alt, *scr;
	struct cursor cur;
	int top, bot;        /* scroll region, inclusive */
	u32 mode;
	u16 *lo, *hi;        /* columns of each row to repaint: [lo, hi) */
	u8 *tabs;
	u8 dirty;            /* something needs repainting */
	u8 focused;
	u8 shape;            /* cursor: 0 block, 1 underline, 2 bar */
	u8 blink_off;        /* cursor is in the hidden half of a blink */
	int view;            /* lines scrolled back into the history */
	u32 base;            /* lines that ever left the top of the screen */
	/* Modules can ask to be told when lines [watch_lo, watch_hi] change. */
	u8 watch, watch_hit;
	u32 watch_lo, watch_hi;
};
extern struct term T;

static inline struct cell *row(int y)
{
	return T.scr->cells + (size_t)T.scr->map[y] * T.cols;
}

/* Mark cells for repainting without saying their content changed. */
static inline void damage(int y, int a, int b)
{
	if (a < T.lo[y]) T.lo[y] = a;
	if (b > T.hi[y]) T.hi[y] = b;
	T.dirty = 1;
}

/* Mark cells whose content changed. */
static inline void touch(int y, int a, int b)
{
	damage(y, a, b);
	if (T.watch && T.base + y - T.watch_lo <= T.watch_hi - T.watch_lo)
		T.watch_hit = 1;
}

int grid_resize(int cols, int rows);
void grid_reset(void);
void grid_clear(int y, int x0, int x1);
void grid_scroll_up(int top, int bot, int n, int save); /* save: to the history */
void grid_scroll_down(int top, int bot, int n);
void grid_alt(int on);
void grid_split_wide(int y, int x);
void damage_all(void);
int row_used(const struct cell *c, int n);       /* length without blank tail */
const struct cell *view_row(int y);              /* row as shown on screen */
const struct cell *line_at(u32 abs, int *wraps); /* any line by number */
u32 first_line(void);                            /* oldest line still kept */

/* Refills lines at a new width; shared by the screen and the history. */
struct flow {
	int cols, x, nrows;
	struct cell *out;
	void (*emit)(struct flow *, int used, int wrap);
	int track_x, track_row, track_col; /* follows one position */
};
void flow_put(struct flow *f, const struct cell *c, int n, int wrap);
void flow_end(struct flow *f);

u16 color_rgb(u32 rgb);
void tables_hold(int on);        /* cells outside the screen are in use */
struct mark { int rgb, clus; };
struct mark tables_mark(void);   /* see grid.c */
void tables_undo(struct mark m);
u32 color_get(u16 c, int is_bg);
u32 cluster_add(u32 cp, u32 mark);
u32 compose(u32 cp, u32 mark);   /* e + acute = é, or 0 */
const u32 *cluster_get(u32 cp);  /* 4 code points, unused ones are 0 */
int cwidth(u32 cp);
int utf8_put(char *s, u32 cp);
u32 utf8_get(const char **s, const char *end);

/* ----------------------------------------------------------------- colours */

extern u32 palette[256];
extern u32 col_fg, col_bg, col_cursor, col_cursor_text, col_sel_fg, col_sel_bg;
void colors_reset(int index);    /* -1: everything */
int color_parse(const char *s, u32 *rgb);

/* ------------------------------------------------------------ escape codes */

void vt_feed(const u8 *s, size_t n);
void vt_reset(void);
char *clean_text(const char *s, size_t n); /* a copy: valid UTF-8, no controls */

/* ------------------------------------------------------------------ shell */

int pty_open(char **argv, const char *dir);
int shell_in_front(void);
void pty_size(void);
void pty_write(const void *s, size_t n);
int pty_flush(void);             /* nonzero while output is still queued */
int pty_exited(int *status);
int spawn(char *const argv[], int in_shell_dir); /* 0, or why it failed (errno) */
char **split_words(const char *s, const char *last);
void shell_dir(char *buf, size_t n);
extern int pty_fd;

/* ------------------------------------------------------------------- fonts */

/* A glyph id is a cell's cp plus style bits, so it needs no lookup table. */
#define GLYPH(cp, attr) \
	((cp) | (((attr) & BOLD) ? 1u << 21 : 0) | (((attr) & ITALIC) ? 1u << 22 : 0) \
	 | (((attr) & WIDE) ? 1u << 23 : 0))
#define GLYPH_WIDE (1u << 23)

extern int cell_w, cell_h, cell_base; /* pixels; base = baseline from the top */
extern int font_line;                 /* thickness of lines */
extern int font_strike;               /* where a line through text starts */
void font_load(void);
void font_check(void);                /* for --check: are the fonts there? */
extern float font_size, font_dpi;     /* configured points; 96 = no scaling */
const u8 *font_glyph(u32 id, int *w); /* cell sized coverage map, or NULL */
void font_idle(void);                 /* let go of font pages */

/* Draws outlines. Coordinates are pixels, y grows downwards. Everything
 * between raster_begin and raster_end is added to one w*h coverage map. */
void raster_begin(int w, int h);
void raster_end(u8 *px);
void raster_measure(float *b);        /* left, top, right, bottom; NULL ends it */
struct outline {
	float m[6];                       /* font units -> pixels */
	float x, y, sx, sy;               /* current point and contour start */
	u8 open;
};
void ol_move(struct outline *o, float x, float y);
void ol_line(struct outline *o, float x, float y);
void ol_quad(struct outline *o, float ax, float ay, float x, float y);
void ol_cubic(struct outline *o, float ax, float ay, float bx, float by,
	      float x, float y);
void ol_close(struct outline *o);

/* A bounds-checked view of a font file. */
struct sfnt {
	const u8 *d;
	u32 len, loca, glyf, hmtx, cmap, cff, cfflen;
	u16 upem, nglyph, nhm, cmapfmt, xheight;
	short ascent, descent, gap;
	u8 longloca;
};
static inline u32 rd8(const struct sfnt *f, u32 o)
{
	return o < f->len ? f->d[o] : 0;
}
static inline u32 rd16(const struct sfnt *f, u32 o)
{
	return f->len >= 2 && o <= f->len - 2 ? f->d[o] << 8 | f->d[o + 1] : 0;
}
static inline u32 rd32(const struct sfnt *f, u32 o)
{
	return rd16(f, o) << 16 | (o < ~1u ? rd16(f, o + 2) : 0);
}
int sfnt_open(struct sfnt *f, const char *path);
extern int sfnt_unreadable;           /* a font needed a module that is not there */
u32 sfnt_glyph(const struct sfnt *f, u32 cp);
int sfnt_advance(const struct sfnt *f, u32 g);
int sfnt_outline(const struct sfnt *f, u32 g, struct outline *o);

/* ------------------------------------------------------------------ input */

enum { SHIFT = 1, ALT = 2, CTRL = 4, SUPER = 8 };

struct key {
	u32 sym;     /* X keysym after shift, AltGr and so on */
	u32 base;    /* keysym of the bare key, for shortcuts; see key_base */
	u8 mods;
};
struct mouse {
	enum { PRESS, RELEASE, MOVE, LEAVE } type; /* LEAVE: it left the window */
	int button;  /* 1 left, 2 middle, 3 right, 4/5 wheel, 6/7 sideways */
	int held;    /* button that is down during MOVE, or 0 */
	int px, py;  /* pixels inside the text area; may be outside of it */
	int x, y;    /* cell, always inside the grid */
	u8 mods;
	u32 time;    /* milliseconds */
};

/* Keyboard state shared by the backends. */
struct levels {
	u32 s[4];    /* plain, shift, AltGr, AltGr+shift */
};
u32 key_pick(const struct levels *l, int shift, int caps, int num, int level3);
u32 key_base(const struct levels *now, const struct levels *const other[], int n);
u32 keysym_to_ucs(u32 sym);
u32 keysym_by_name(const char *s, int n);
int is_modifier(u32 sym);

/* Called by the backends. */
void on_key(struct key *k);
void on_mouse(struct mouse *m);
void on_mods(u8 mods);
void on_focus(int in);
void on_resize(int w, int h);    /* window size in pixels */
void on_paste(const char *s, int n, int state); /* state: 0 first, 1 more, 2 end */
void on_expose(int y, int h);
void on_scale(float scale);
void on_close(void);
void on_bell(void);

void scroll_view(int lines);     /* > 0 looks further back */
void type_text(const char *s, int n);

/* ---------------------------------------------------------------- display */

struct option;
struct backend {
	const char *name;
	const struct option *options;
	int (*usable)(void);
	int (*open)(void);           /* returns the fd to poll, or -1 */
	void (*map)(int w, int h);
	int (*flush)(void);          /* returns 1 if events are already waiting */
	void (*events)(void);
	int (*ready)(void);          /* can a frame be drawn now? */
	void (*row)(int y);          /* start painting a text row */
	void (*fill)(int x, int y, int w, int h, u32 rgb); /* relative to the row */
	void (*glyphs)(int x, u32 rgb, const u32 *ids, int n);
	void (*row_end)(int x, int w);
	void (*border)(void);
	void (*frame)(void);         /* show everything painted so far */
	void (*forget_glyphs)(void);
	void (*title)(const char *s);
	void (*bell)(void);
	void (*tick)(void);          /* like the one of modules; may be left out */
	void (*copy)(int clipboard, char *s, size_t n); /* takes ownership of s */
	void (*paste)(int clipboard);
};
extern const struct backend *B;
extern int win_w, win_h, pad_x, pad_y;
extern const char *win_class, *first_title;

void render(void);

/* ---------------------------------------------------------------- modules */

/* What p points to: int, int (0 or 1), char * (NULL if left empty), u32, float,
 * nothing, char *. T_PATH is a T_STR that understands ~/ and paths next to the
 * config file. The default is whatever the variable starts with. */
enum { T_INT = 1, T_BOOL, T_STR, T_COLOR, T_FLOAT, T_FN, T_PATH };

/* A config file entry: [section] key = value. T_FN options call a function
 * with the key and value; it returns 1, or refuse("what is wrong"). A key of
 * "*" accepts every key in that section. */
struct option {
	const char *section, *key;
	u8 type;
	void *p;
	float lo, hi;                /* smallest and largest number allowed */
	int (*fn)(const char *key, const char *val);
};

/* Something that [keys] can bind to. */
struct action {
	const char *name;
	void (*fn)(const char *arg);
};

/* Storage for lines that scroll off the screen. */
struct history {
	void (*push)(const struct cell *c, int cols);
	int (*count)(void);
	/* back = 0 is the newest line. Returns 1 if it wraps into the next.
	 * With out = NULL that is all it does. */
	int (*get)(int back, struct cell *out, int cols);
	void (*drop)(int n);         /* forget the newest n lines */
	void (*clear)(void);
	void (*resize)(int from, int to);
};

/* Every field is optional. Hooks run in the order modules.mk lists modules. */
struct module {
	const char *name;
	const struct option *options;    /* ends with {0} */
	const struct action *actions;    /* ends with {0} */
	const struct history *history;
	void (*init)(void);              /* after the config, before the window */
	int (*key)(struct key *k);       /* return 1 to swallow the event */
	int (*mouse)(struct mouse *m);   /* same */
	void (*mods)(u8 mods);
	/* Restyle a visible row before it is painted. */
	void (*paint)(int y, struct cell *c, int cols);
	void (*changed)(void);           /* watched lines were changed */
	void (*reset)(void);             /* all line numbers are void */
	/* Draw a character by hand into a cleared w*h coverage map. */
	int (*glyph)(u32 cp, u8 *px, int w, int h);
	/* Outline formats other than TrueType. */
	int (*outline)(const struct sfnt *f, u32 g, struct outline *o);
	/* OSC escape sequence that the core does not handle. */
	int (*osc)(int num, char *text, size_t len);
	void (*tick)(void);              /* timer set by wake_in fired */
};

#define TABLE(t) __attribute__((used, retain, aligned(8), section(t)))
#define MODULE(n) static const struct module *const module_##n; \
	static const struct module module_def_##n; \
	static const struct module *const module_##n TABLE("mote_modules") = &module_def_##n; \
	static const struct module module_def_##n =
#define BACKEND(n) static const struct backend backend_def_##n; \
	static const struct backend *const backend_##n TABLE("mote_backends") = &backend_def_##n; \
	static const struct backend backend_def_##n =

extern const struct module *const __start_mote_modules[] __attribute__((weak));
extern const struct module *const __stop_mote_modules[] __attribute__((weak));
#define EACH_MODULE(m) \
	for (const struct module *const *m##_ = __start_mote_modules, *m; \
	     m##_ < __stop_mote_modules && (m = *m##_, 1); m##_++)

extern const struct backend *const __start_mote_backends[] __attribute__((weak));
extern const struct backend *const __stop_mote_backends[] __attribute__((weak));
#define EACH_BACKEND(b) \
	for (const struct backend *const *b##_ = __start_mote_backends, *b; \
	     b##_ < __stop_mote_backends && (b = *b##_, 1); b##_++)

extern const struct history *H;  /* NULL without a history module */

/* ----------------------------------------------------------------- config */

void config_load(const char *path);
void config_arg(const char *arg, const char *file);
extern int config_checking;
int config_set(const char *section, const char *key, const char *val);
int config_errors(void (*show)(const char *line));
void problem(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int refuse(const char *fmt, ...) __attribute__((format(printf, 1, 2))); /* returns 0 */
#define BAD_COLOR "\"%s\" should be a color like #1e1e2e, not \"%s\""
int word_distance(const char *a, const char *b);
int action_known(const char *name, int n);
const char *config_text(size_t *n);
const char *config_path(void);
extern const struct option core_options[];
extern const struct action core_actions[];
int binding_set(const char *key, const char *val);
int binding_run(const struct key *k);
int key_encode(const struct key *k, char *out);
int colors_set(const char *key, const char *val);

/* ---------------------------------------------------------------- helpers */

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
u32 now_ms(void);
void wake_in(int ms);                         /* calls every module's tick */
void watch_fd(int fd, void (*fn)(int fd));    /* fn = NULL stops watching */

#endif
