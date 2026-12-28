/* scrollback.c - remembers lines that left the top of the screen.
 *
 * A line on screen costs 8 bytes per column. Here it is stored as UTF-8 text
 * with style changes in between, so an ordinary line takes about one byte per
 * letter and an empty one takes four. Memory is taken in small chunks as the
 * history fills and given back as lines expire. */
#include <stdlib.h>
#include <string.h>
#include "../mote.h"

static int max_lines, wheel_lines;

struct chunk {
	struct chunk *older, *newer;
	u32 start, end, cap;       /* live bytes of data */
	int lines;
	u8 data[];
};
#define CHUNK (4096 - sizeof(struct chunk) - 32)

static struct chunk *oldest, *newest;
static int count;
static struct chunk *near;             /* where the last line was found */
static int near_back;                  /* how many lines are newer than that */

/* A line is a 32-bit header (length << 1 | wraps) and then these: */
enum {
	STYLE = 1,  /* attr, kinds of fg | bg << 4, then their values */
	BLANKS = 2, /* followed by how many cells were never written */
	MARK = 3,   /* the next character combines with the one before */
	TWO = 4,    /* the next character is two columns wide */
};

static size_t put_color(u8 *o, u16 c)
{
	if (c == C_DEFAULT) return 0;
	if (c < C_RGB) {
		if (o) o[0] = c - C_PALETTE;
		return 1;
	}
	if (o) {
		u32 v = color_get(c, 0);
		o[0] = v >> 16;
		o[1] = v >> 8;
		o[2] = v;
	}
	return 3;
}

static int color_kind(u16 c)
{
	return c == C_DEFAULT ? 0 : c < C_RGB ? 1 : 2;
}

/* Writes a line to o and returns its size; with o = NULL it only measures. */
static size_t encode(const struct cell *c, int n, u8 *o)
{
	struct cell pen = { 0 };
	size_t k = 0;
	char tmp[4];
	for (int i = 0; i < n; i++) {
		int a = c[i].attr & STYLE_BITS;
		if (c[i].attr & SPACER) continue;
		if (a != pen.attr || c[i].fg != pen.fg || c[i].bg != pen.bg) {
			if (o) {
				o[k] = STYLE;
				o[k + 1] = a;
				o[k + 2] = color_kind(c[i].fg) | color_kind(c[i].bg) << 4;
			}
			k += 3;
			k += put_color(o ? o + k : NULL, c[i].fg);
			k += put_color(o ? o + k : NULL, c[i].bg);
			pen = c[i];
			pen.attr = a;
		}
		if (!c[i].cp) {
			int run = 1;
			while (i + run < n && run < 255 && !c[i + run].cp
			       && !(c[i + run].attr & SPACER)
			       && (c[i + run].attr & STYLE_BITS) == a
			       && c[i + run].fg == pen.fg && c[i + run].bg == pen.bg)
				run++;
			if (o) o[k] = BLANKS, o[k + 1] = run;
			k += 2;
			i += run - 1;
			continue;
		}
		const u32 *e = cluster_get(c[i].cp);
		if (c[i].attr & WIDE) {
			if (o) o[k] = TWO;
			k++;
		}
		for (int j = 0; j < 4 && (e[j] || !j); j++) {
			if (j) {
				if (o) o[k] = MARK;
				k++;
			}
			k += utf8_put(o ? (char *)o + k : tmp, e[j]);
		}
	}
	return k;
}

static u32 header(const u8 *p)
{
	u32 h;
	memcpy(&h, p, 4);
	return h;
}

static u16 get_color(const u8 **p, int kind)
{
	const u8 *s = *p;
	if (!kind) return C_DEFAULT;
	if (kind == 1) return *p += 1, C_PALETTE + s[0];
	*p += 3;
	return color_rgb((u32)s[0] << 16 | s[1] << 8 | s[2]);
}

/* Unpacks a line into cols cells and returns how many it used. */
static int decode(const u8 *p, struct cell *out, int cols)
{
	const u8 *end = p + 4 + (header(p) >> 1);
	struct cell pen = { 0 };
	int x = 0, wide = 0, mark = 0;
	memset(out, 0, cols * sizeof *out);
	for (p += 4; p < end;) {
		if (*p == STYLE) {
			int kinds = p[2];
			pen.attr = p[1];
			p += 3;
			pen.fg = get_color(&p, kinds & 15);
			pen.bg = get_color(&p, kinds >> 4);
		} else if (*p == BLANKS) {
			for (int n = p[1]; n-- && x < cols;) out[x++] = pen;
			p += 2;
		} else if (*p == TWO) wide = 1, p++;
		else if (*p == MARK) mark = 1, p++;
		else {
			const char *s = (const char *)p;
			u32 cp = utf8_get(&s, (const char *)end);
			p = (const u8 *)s;
			if (mark) {
				int at = x - 1;
				if (at > 0 && out[at].attr & SPACER) at--;
				if (at >= 0) out[at].cp = cluster_add(out[at].cp, cp);
			} else if (x + wide < cols) {
				out[x] = pen;
				out[x].cp = cp;
				if (wide) {
					out[x].attr |= WIDE;
					out[x + 1] = pen;
					out[x + 1].attr |= SPACER;
				}
				x += 1 + wide;
			}
			wide = mark = 0;
		}
	}
	return x;
}

static void free_oldest(void)
{
	struct chunk *c = oldest;
	near = NULL;
	oldest = c->newer;
	if (oldest) oldest->older = NULL;
	else newest = NULL;
	free(c);
}

static void push(const struct cell *c, int cols)
{
	int wrap = !!(c[cols - 1].attr & WRAP), n = wrap ? cols : row_used(c, cols);
	size_t size = encode(c, n, NULL);
	u32 h = size << 1 | wrap;
	if (max_lines <= 0) return;
	near = NULL;
	if (!newest || newest->cap - newest->end < size + 4) {
		size_t cap = MAX(CHUNK, size + 4);
		struct chunk *k = xmalloc(sizeof *k + cap);
		*k = (struct chunk){ .older = newest, .cap = cap };
		if (newest) newest->newer = k;
		else oldest = k;
		newest = k;
	}
	memcpy(newest->data + newest->end, &h, 4);
	encode(c, n, newest->data + newest->end + 4);
	newest->end += size + 4;
	newest->lines++;
	count++;
	while (count > max_lines) { /* the oldest line expires */
		count--;
		oldest->start += 4 + (header(oldest->data + oldest->start) >> 1);
		if (!--oldest->lines) free_oldest();
	}
}

static int get_count(void)
{
	return count;
}

static struct chunk *locate(int back, u32 *at)
{
	if (back < 0 || back >= count) return NULL;
	if (!near) near = newest, near_back = 0;
	while (back < near_back) near = near->newer, near_back -= near->lines;
	while (back >= near_back + near->lines) near_back += near->lines, near = near->older;
	struct chunk *c = near;
	back -= near_back;
	*at = c->start;
	for (int i = c->lines - 1 - back; i > 0; i--)
		*at += 4 + (header(c->data + *at) >> 1);
	return c;
}

static int get(int back, struct cell *out, int cols)
{
	u32 at;
	struct chunk *c = locate(back, &at);
	if (!c) {
		if (out) memset(out, 0, cols * sizeof *out);
		return 0;
	}
	if (out) decode(c->data + at, out, cols);
	if (!(header(c->data + at) & 1)) return 0;
	if (out) out[cols - 1].attr |= WRAP;
	return 1;
}

static void drop(int n)
{
	int left = count - MIN(n, count);
	n = MIN(n, count);
	while (n > 0) {
		struct chunk *c = newest;
		u32 at;
		if (n < c->lines) {
			near = NULL;
			locate(n - 1, &at);
			c->end = at;
			c->lines -= n;
			break;
		}
		n -= c->lines;
		newest = c->older;
		if (newest) newest->newer = NULL;
		else oldest = NULL;
		free(c);
	}
	near = NULL;
	count = left;
}

static void clear(void)
{
	while (oldest) free_oldest();
	count = 0;
}

static void push_flow(struct flow *f, int used, int wrap)
{
	(void)used, (void)wrap;
	push(f->out, f->cols);
	memset(f->out, 0, f->cols * sizeof *f->out);
}

static void resize(int from, int to)
{
	struct chunk *c = oldest, *next;
	struct cell *in = xmalloc(from * sizeof *in);
	struct flow f = { .cols = to, .emit = push_flow, .track_x = -1 };
	f.out = xcalloc(to, sizeof *f.out);
	struct mark before = tables_mark();
	oldest = newest = near = NULL;
	count = 0;
	for (; c; c = next) {
		u32 at = c->start;
		for (int i = 0; i < c->lines; i++) {
			int wrap = header(c->data + at) & 1, n = decode(c->data + at, in, from);
			flow_put(&f, in, n, wrap);
			if (!f.x) tables_undo(before); /* all of it is packed again */
			at += 4 + (header(c->data + at) >> 1);
		}
		next = c->newer;
		free(c);
	}
	flow_end(&f);
	free(in);
	free(f.out);
}

/* ------------------------------------------------------------------- input */

static int mouse(struct mouse *m)
{
	if (m->type != PRESS || (m->button != 4 && m->button != 5)) return 0;
	scroll_view(m->button == 4 ? wheel_lines : -wheel_lines);
	return 1;
}

static void page_up(const char *a) { (void)a; scroll_view(MAX(T.rows - 1, 1)); }
static void page_down(const char *a) { (void)a; scroll_view(-MAX(T.rows - 1, 1)); }
static void line_up(const char *a) { (void)a; scroll_view(1); }
static void line_down(const char *a) { (void)a; scroll_view(-1); }
static void top(const char *a) { (void)a; scroll_view(1 << 30); }
static void bottom(const char *a) { (void)a; scroll_view(-(1 << 30)); }

static void forget(const char *a)
{
	(void)a;
	T.view = 0;
	clear();
	damage_all();
}

static const struct history history = {
	.push = push, .count = get_count, .get = get, .drop = drop,
	.clear = clear, .resize = resize,
};
static const struct option options[] = {
	{ "scroll", "lines", T_INT, &max_lines, 0, 1000000 },
	{ "scroll", "wheel", T_INT, &wheel_lines, 1, 100 },
	{ 0 }
};
static const struct action actions[] = {
	{ "scroll_page_up", page_up }, { "scroll_page_down", page_down },
	{ "scroll_up", line_up }, { "scroll_down", line_down },
	{ "scroll_top", top }, { "scroll_bottom", bottom },
	{ "clear_history", forget }, { 0 }
};

MODULE(scrollback) {
	.name = "scrollback",
	.options = options,
	.actions = actions,
	.history = &history,
	.mouse = mouse,
};
