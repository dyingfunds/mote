/* grid.c - the screen: cells, scrolling, resizing with reflow, and the tables
 * behind true colours and combining characters. */
#include <stdlib.h>
#include <string.h>
#include "mote.h"

struct term T;
const struct history *H;

/* ------------------------------------------------- true colours, clusters */

/* Cells hold 16-bit colour numbers and 21-bit characters. Anything larger
 * lives in these two tables. When one fills up, entries that no cell uses any
 * more are dropped before the table is allowed to grow. */
static u32 *rgb;
static int nrgb, caprgb;
static u16 rgbcache[64];
static u32 (*clus)[4];
static int nclus, capclus;
static int held;
static int rgb_kept, clus_kept;        /* what was left after the last cleanup */
static int patience;                   /* colours to approximate before the next */

static u16 *rgbmap;
static u32 *clusmap;
static int remapping;

static void visit(struct cell *c, size_t n)
{
	for (; n--; c++) {
		if (c->fg >= C_RGB) {
			if (remapping) c->fg = C_RGB + rgbmap[c->fg - C_RGB];
			else rgbmap[c->fg - C_RGB] = 1;
		}
		if (c->bg >= C_RGB) {
			if (remapping) c->bg = C_RGB + rgbmap[c->bg - C_RGB];
			else rgbmap[c->bg - C_RGB] = 1;
		}
		if (c->cp >= CLUSTER) {
			if (remapping) c->cp = CLUSTER + clusmap[c->cp - CLUSTER];
			else clusmap[c->cp - CLUSTER] = 1;
		}
	}
}

static void visit_all(void)
{
	struct screen *s[2] = { &T.main, &T.alt };
	visit(&T.cur.pen, 1);
	for (int i = 0; i < 2; i++) {
		if (s[i]->cells) visit(s[i]->cells, (size_t)T.cols * T.rows);
		visit(&s[i]->cur.pen, 1);
		visit(&s[i]->saved.pen, 1);
	}
}

static void compact(void)
{
	int n = 0, m = 0;
	rgbmap = xcalloc(nrgb + 1, sizeof *rgbmap);
	clusmap = xcalloc(nclus + 1, sizeof *clusmap);
	remapping = 0;
	visit_all();
	for (int i = 0; i < nrgb; i++)
		if (rgbmap[i]) {
			rgb[n] = rgb[i];
			rgbmap[i] = n++;
		}
	for (int i = 0; i < nclus; i++)
		if (clusmap[i]) {
			memmove(clus[m], clus[i], sizeof *clus);
			clusmap[i] = m++;
		}
	remapping = 1;
	visit_all();
	free(rgbmap);
	free(clusmap);
	if (nclus && B) B->forget_glyphs();
	nrgb = rgb_kept = n;
	nclus = clus_kept = m;
	memset(rgbcache, 0, sizeof rgbcache);
	if (caprgb > 64 && n < caprgb / 4) /* give back what is not needed */
		rgb = xrealloc(rgb, (caprgb = MAX(n * 2, 64)) * sizeof *rgb);
	if (capclus > 32 && m < capclus / 4)
		clus = xrealloc(clus, (capclus = MAX(m * 2, 32)) * sizeof *clus);
}

void tables_hold(int on)
{
	if (on && !held && (nrgb - rgb_kept > caprgb / 2 || nclus - clus_kept > capclus / 2)
	    && (nrgb | nclus))
		compact();
	held += on ? 1 : -1;
}

/* For cells that are only unpacked to be packed again: what they added to the
 * tables since tables_mark goes away with tables_undo. */
struct mark tables_mark(void)
{
	return (struct mark){ nrgb, nclus };
}

void tables_undo(struct mark m)
{
	if (nrgb == m.rgb && nclus == m.clus) return;
	nrgb = m.rgb;
	nclus = m.clus;
	memset(rgbcache, 0, sizeof rgbcache);
}

static void trim_tables(void)
{
	if (!held && (caprgb > 256 || capclus > 64)) compact();
}

u16 color_rgb(u32 v)
{
	const int max = 0xffff - C_RGB;
	int h = (v * 2654435761u) >> 26, i = rgbcache[h];
	if (i && i <= nrgb && rgb[i - 1] == v) return C_RGB + i - 1;
	if (nrgb == caprgb) {
		/* With tens of thousands in use, looking for free ones each time
		 * would take for ever. */
		if (nrgb && !held && (caprgb < max || --patience <= 0)) {
			compact();
			patience = nrgb > max - max / 8 ? T.cols * T.rows : 0;
		}
		if (nrgb > caprgb / 2 || !caprgb) {
			int cap = caprgb ? MIN(caprgb * 2, max) : 64;
			if (cap > caprgb) rgb = xrealloc(rgb, cap * sizeof *rgb);
			caprgb = cap;
		}
	}
	if (nrgb == caprgb) { /* more colours than cells can name: approximate */
		int r = (v >> 16 & 255) / 43, g = (v >> 8 & 255) / 43, b = (v & 255) / 43;
		return C_PALETTE + 16 + r * 36 + g * 6 + b;
	}
	rgb[nrgb++] = v;
	rgbcache[h] = nrgb;
	return C_RGB + nrgb - 1;
}

u32 color_get(u16 c, int is_bg)
{
	if (c == C_DEFAULT) return is_bg ? col_bg : col_fg;
	if (c < C_PALETTE + 256) return palette[c - C_PALETTE];
	switch (c) {
	case C_SEL_FG: return col_sel_fg;
	case C_SEL_BG: return col_sel_bg;
	case C_CUR_FG: return col_cursor_text;
	case C_CUR_BG: return col_cursor;
	}
	return c >= C_RGB && c - C_RGB < nrgb ? rgb[c - C_RGB] : col_fg;
}

u32 cluster_add(u32 cp, u32 mark)
{
	u32 e[4] = { cp };
	int i = 1;
	if (cp >= CLUSTER) memcpy(e, cluster_get(cp), sizeof e);
	while (i < 4 && e[i]) i++;
	if (i == 4) return cp;
	e[i] = mark;
	for (i = nclus - 1; i >= 0 && i >= nclus - 64; i--)
		if (!memcmp(clus[i], e, sizeof e)) return CLUSTER + i;
	if (nclus == capclus) {
		if (nclus && !held) compact();
		if (nclus > capclus / 2 || !capclus) {
			capclus = capclus ? capclus * 2 : 32;
			clus = xrealloc(clus, capclus * sizeof *clus);
		}
	}
	if (nclus == capclus || nclus >= 0x1fffff - (int)CLUSTER) return cp;
	memcpy(clus[nclus++], e, sizeof e);
	return CLUSTER + nclus - 1;
}

const u32 *cluster_get(u32 cp)
{
	static u32 one[4];
	if (cp >= CLUSTER && cp - CLUSTER < (u32)nclus) return clus[cp - CLUSTER];
	one[0] = cp < CLUSTER ? cp : 0xfffd;
	return one;
}

/* ------------------------------------------------------------------ cells */

void damage_all(void)
{
	for (int y = 0; y < T.rows; y++) damage(y, 0, T.cols);
}

/* Length of a row without the cells at its end that were never written. */
int row_used(const struct cell *c, int n)
{
	while (n && !c[n - 1].cp && !c[n - 1].bg
	       && !(c[n - 1].attr & (STYLE_BITS | SPACER)))
		n--;
	return n;
}

/* Before a cell is overwritten: if it is half of a wide character, blank the
 * other half. */
void grid_split_wide(int y, int x)
{
	struct cell *c = row(y);
	if (x < 0 || x >= T.cols) return;
	if (c[x].attr & SPACER && x > 0) {
		c[x - 1].cp = ' ';
		c[x - 1].attr &= ~WIDE;
		touch(y, x - 1, x);
	} else if (c[x].attr & WIDE && x + 1 < T.cols) {
		c[x + 1].cp = ' ';
		c[x + 1].attr &= ~SPACER;
		touch(y, x + 1, x + 2);
	}
}

void grid_clear(int y, int x0, int x1)
{
	struct cell *c = row(y);
	struct cell blank = { .bg = T.cur.pen.bg };
	x0 = MAX(x0, 0);
	x1 = MIN(x1, T.cols);
	if (x0 >= x1) return;
	if (x0 && c[x0].attr & SPACER) grid_split_wide(y, x0);
	if (x1 < T.cols && c[x1].attr & SPACER) {
		c[x1].cp = ' ';
		c[x1].attr &= ~SPACER;
		touch(y, x1, x1 + 1);
	}
	for (int x = x0; x < x1; x++) c[x] = blank;
	touch(y, x0, x1);
}

static void rotate(u16 *m, int n, int by) /* move the first `by` to the end */
{
	u16 tmp[64];
	while (by > 0) {
		int k = MIN(by, LEN(tmp));
		memcpy(tmp, m, k * sizeof *m);
		memmove(m, m + k, (n - k) * sizeof *m);
		memcpy(m + n - k, tmp, k * sizeof *m);
		by -= k;
	}
}

/* Row y is no longer the rest of the long line above it. */
static void cut_line(int y)
{
	if (y > 0 && y < T.rows) row(y - 1)[T.cols - 1].attr &= ~WRAP;
}

void grid_scroll_up(int top, int bot, int n, int save)
{
	int keep = save && top == 0 && T.scr == &T.main, whole = keep && bot == T.rows - 1;
	n = CLAMP(n, 0, bot - top + 1);
	if (!n) return;
	if (keep) {
		for (int i = 0; H && i < n; i++) H->push(row(i), T.cols);
		T.base += n;
		if (T.view) T.view = MIN(T.view + n, H ? H->count() : 0);
	}
	cut_line(top);
	rotate(T.scr->map + top, bot - top + 1, n);
	for (int y = top; y <= bot; y++)
		if (whole) damage(y, 0, T.cols);
		else touch(y, 0, T.cols);
	if (keep && !whole && T.watch) T.watch_hit = 1;
	for (int y = bot - n + 1; y <= bot; y++) grid_clear(y, 0, T.cols);
}

void grid_scroll_down(int top, int bot, int n)
{
	n = CLAMP(n, 0, bot - top + 1);
	if (!n) return;
	cut_line(top);
	rotate(T.scr->map + top, bot - top + 1, bot - top + 1 - n);
	cut_line(bot + 1);
	for (int y = top; y <= bot; y++) touch(y, 0, T.cols);
	for (int y = top; y < top + n; y++) grid_clear(y, 0, T.cols);
}

/* ------------------------------------------------------------- two screens */

static void screen_alloc(struct screen *s, int cols, int rows)
{
	s->cells = xcalloc((size_t)cols * rows, sizeof *s->cells);
	s->map = xmalloc(rows * sizeof *s->map);
	for (int y = 0; y < rows; y++) s->map[y] = y;
}

static void screen_free(struct screen *s)
{
	free(s->cells);
	free(s->map);
	s->cells = NULL;
	s->map = NULL;
}

/* The second screen only exists while a full-screen program uses it. */
void grid_alt(int on)
{
	if (on == (T.scr == &T.alt)) return;
	if (on) {
		T.main.cur = T.cur;
		memset(&T.alt.saved, 0, sizeof T.alt.saved);
		screen_alloc(&T.alt, T.cols, T.rows);
		T.scr = &T.alt;
	} else {
		screen_free(&T.alt);
		T.scr = &T.main;
		trim_tables(); /* that program's colours are gone */
	}
	T.view = 0;
	if (T.watch) T.watch_hit = 1;
	damage_all();
}

void grid_reset(void)
{
	if (T.scr == &T.alt) grid_alt(0);
	memset(&T.cur, 0, sizeof T.cur);
	memset(&T.main.saved, 0, sizeof T.main.saved);
	memset(&T.main.cur, 0, sizeof T.main.cur);
	T.top = 0;
	T.bot = T.rows - 1;
	for (int x = 0; x < T.cols; x++)
		if (x % 8) T.tabs[x / 8] &= ~(1 << x % 8);
		else T.tabs[x / 8] |= 1;
	for (int y = 0; y < T.rows; y++) grid_clear(y, 0, T.cols);
}

/* ----------------------------------------------------------------- resizing */

static void flow_emit(struct flow *f, int wrap)
{
	if (wrap) f->out[f->cols - 1].attr |= WRAP;
	f->emit(f, f->x, wrap);
	f->nrows++;
	f->x = 0;
}

/* Append one stored row to the line being refilled. */
void flow_put(struct flow *f, const struct cell *c, int n, int wrap)
{
	/* A wide character that did not fit leaves an empty cell behind. */
	if (wrap) while (n && !c[n - 1].cp && !(c[n - 1].attr & SPACER)) n--;
	for (int i = 0; i < n; i++) {
		int w = c[i].attr & WIDE ? 2 : 1;
		if (c[i].attr & SPACER) {
			if (i == f->track_x) {
				f->track_row = f->nrows;
				f->track_col = MAX(f->x - 1, 0);
			}
			continue;
		}
		if (w > f->cols) w = 1;
		if (f->x + w > f->cols) flow_emit(f, 1);
		if (i == f->track_x) {
			f->track_row = f->nrows;
			f->track_col = f->x;
		}
		struct cell *o = f->out + f->x;
		o[0] = c[i];
		o[0].attr &= ~WRAP;
		if (w == 2) {
			o[1] = o[0];
			o[1].cp = 0;
			o[1].attr = (o[0].attr & ~WIDE) | SPACER;
		} else {
			o[0].attr &= ~WIDE;
		}
		f->x += w;
	}
	if (f->track_x >= n) {
		f->track_row = f->nrows;
		f->track_col = MIN(f->x + f->track_x - n, f->cols);
	}
	f->track_x = -1;
	if (!wrap) flow_emit(f, 0);
}

void flow_end(struct flow *f)
{
	if (f->x) flow_emit(f, 0);
}

struct build {
	struct flow f;
	struct cell *buf;
	int cap;
};

static void build_emit(struct flow *f, int used, int wrap)
{
	struct build *b = (struct build *)f;
	int next = f->nrows + 1;
	(void)used, (void)wrap;
	if (next == b->cap) {
		b->cap *= 2;
		b->buf = xrealloc(b->buf, (size_t)b->cap * f->cols * sizeof *b->buf);
	}
	f->out = b->buf + (size_t)next * f->cols;
	memset(f->out, 0, f->cols * sizeof *f->out);
}

static void resize_main(int cols, int rows)
{
	struct screen *s = &T.main;
	struct cursor *cur = T.scr == s ? &T.cur : &s->cur;
	struct build b = { .f = { .cols = cols, .emit = build_emit, .track_x = -1 } };
	int used = T.rows, full, extra = 0, start = 0, pull = 0, n;

	while (used > cur->y + 1
	       && !row_used(s->cells + (size_t)s->map[used - 1] * T.cols, T.cols))
		used--;
	full = used == T.rows;

	tables_hold(1);
	b.cap = MAX(used, 1) + 1;
	b.buf = xcalloc((size_t)b.cap * cols, sizeof *b.buf);
	b.f.out = b.buf;

	if (H) { /* a line may have started above the top of the screen */
		struct cell *tmp = xmalloc(T.cols * sizeof *tmp);
		while (extra < H->count() && extra < 1000
		       && H->get(extra, tmp, T.cols))
			extra++;
		for (int i = extra - 1; i >= 0; i--) {
			H->get(i, tmp, T.cols);
			flow_put(&b.f, tmp, T.cols, 1);
		}
		H->drop(extra);
		free(tmp);
		if (cols != T.cols) H->resize(T.cols, cols);
	}
	for (int y = 0; y < used; y++) {
		const struct cell *c = s->cells + (size_t)s->map[y] * T.cols;
		int wrap = !!(c[T.cols - 1].attr & WRAP);
		int n = wrap ? T.cols : row_used(c, T.cols);
		/* Lines filled up with spaces should not become two lines. */
		while (!wrap && n > cols && c[n - 1].cp <= ' ' && !c[n - 1].bg
		       && !(c[n - 1].attr & (STYLE_BITS | SPACER)))
			n--;
		if (y == cur->y) b.f.track_x = cur->x + cur->pending;
		flow_put(&b.f, c, n, wrap);
	}
	flow_end(&b.f);
	n = b.f.nrows;

	if (n > rows) start = MIN(n - rows, b.f.track_row);
	for (int i = 0; H && i < start; i++)
		H->push(b.buf + (size_t)i * cols, cols);
	if (H && full && n - start < rows) pull = MIN(rows - (n - start), H->count());

	screen_free(s);
	screen_alloc(s, cols, rows);
	for (int i = 0; i < pull; i++)
		H->get(pull - 1 - i, s->cells + (size_t)i * cols, cols);
	if (pull) H->drop(pull);
	n = MIN(n - start, rows - pull);
	memcpy(s->cells + (size_t)pull * cols, b.buf + (size_t)start * cols,
	       (size_t)n * cols * sizeof *s->cells);
	free(b.buf);
	tables_hold(0);

	cur->y = CLAMP(b.f.track_row - start + pull, 0, rows - 1);
	cur->x = MIN(b.f.track_col, cols - 1);
	cur->pending = b.f.track_col >= cols;
}

static void resize_alt(int cols, int rows)
{
	struct screen old = T.alt;
	screen_alloc(&T.alt, cols, rows);
	for (int y = 0; y < MIN(rows, T.rows); y++) {
		struct cell *c = T.alt.cells + (size_t)y * cols;
		int n = MIN(cols, T.cols);
		memcpy(c, old.cells + (size_t)old.map[y] * T.cols, n * sizeof *c);
		if (c[n - 1].attr & WIDE) {
			c[n - 1].cp = ' ';
			c[n - 1].attr &= ~WIDE;
		}
	}
	screen_free(&old);
	T.cur.x = MIN(T.cur.x, cols - 1);
	T.cur.y = MIN(T.cur.y, rows - 1);
	T.cur.pending = 0;
}

static void clamp_saved(struct cursor *c, int cols, int rows)
{
	c->x = MIN(c->x, cols - 1);
	c->y = MIN(c->y, rows - 1);
}

/* Does a line wrap into the next one? Lines above the screen are negative. */
static int wraps_on(int y)
{
	if (y < 0) return H && -y <= H->count() && H->get(-y - 1, NULL, T.cols);
	return !!(T.main.cells[(size_t)T.main.map[y] * T.cols + T.cols - 1].attr & WRAP);
}

static int start_of(int y) /* of the line that this is a part of */
{
	while (wraps_on(y - 1)) y--;
	return y;
}

int grid_resize(int cols, int rows)
{
	int lines_up = 0, cells_in = 0, view = T.view;
	cols = CLAMP(cols, 1, 4096);
	rows = CLAMP(rows, 1, 4096);
	if (cols == T.cols && rows == T.rows) return 0;

	u8 *tabs = xcalloc(cols / 8 + 1, 1);
	for (int x = 0; x < cols; x++)
		if (x < T.cols ? T.tabs[x / 8] >> x % 8 & 1 : x % 8 == 0)
			tabs[x / 8] |= 1 << x % 8;

	if (view) { /* stay at the same text, counted from the cursor */
		cells_in = (-view - start_of(-view)) * T.cols;
		for (int y = start_of(T.cur.y); --y >= -view;) lines_up += !wraps_on(y);
	}
	if (!T.scr) {
		T.scr = &T.main;
		screen_alloc(&T.main, cols, rows);
	} else {
		resize_main(cols, rows);
		if (T.scr == &T.alt) resize_alt(cols, rows);
	}
	clamp_saved(&T.main.saved, cols, rows);
	clamp_saved(&T.alt.saved, cols, rows);
	free(T.tabs);
	free(T.lo);
	T.tabs = tabs;
	T.lo = xcalloc(rows * 2, sizeof *T.lo);
	T.hi = T.lo + rows;
	T.cols = cols;
	T.rows = rows;
	T.top = 0;
	T.bot = rows - 1;
	T.view = 0;
	if (view) {
		int y = start_of(T.cur.y), top = -H->count();
		while (lines_up && y > top) lines_up -= !wraps_on(--y);
		T.view = CLAMP(-start_of(y) - cells_in / cols, 0, -top);
	}
	T.base = H ? H->count() : 0;
	T.watch = 0;
	EACH_MODULE(m) if (m->reset) m->reset();
	damage_all();
	return 1;
}

/* ------------------------------------------------------------ line numbers */

static const struct cell *old_line(int back)
{
	static struct cell *buf;
	static int cap;
	if (cap < T.cols) buf = xrealloc(buf, (cap = T.cols) * sizeof *buf);
	tables_hold(1);
	H->get(back, buf, T.cols);
	tables_hold(0);
	return buf;
}

const struct cell *view_row(int y)
{
	return y >= T.view ? row(y - T.view) : old_line(T.view - y - 1);
}

u32 first_line(void)
{
	return T.base - (H && T.scr == &T.main ? H->count() : 0);
}

const struct cell *line_at(u32 abs, int *wraps)
{
	int y = (int)(abs - T.base);
	const struct cell *c = NULL;
	if (y >= 0 && y < T.rows) c = row(y);
	else if (y < 0 && H && T.scr == &T.main && -y <= H->count()) c = old_line(-y - 1);
	if (wraps) *wraps = c && c[T.cols - 1].attr & WRAP;
	return c;
}
