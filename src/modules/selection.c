/* selection.c - select with the mouse, copy, paste, and copying by programs
 * (OSC 52). */
#include <stdlib.h>
#include <string.h>
#include "../mote.h"

static char *word_chars;
static int copy_on_select, osc52;

struct pos { u32 line; int col; };     /* col is a gap between two cells */
static struct pos anchor, head, from, to;
static int shown, dragging, clicks, scroll_dir;
static int clicked;                    /* anchor is where the last click was */
static u32 last_time;
static int last_x, last_y;

static int before(struct pos a, struct pos b)
{
	return a.line != b.line ? (int)(a.line - b.line) < 0 : a.col < b.col;
}

static u32 top_line(void)
{
	return T.base - T.view;
}

static void repaint(void)
{
	for (int y = 0; y < T.rows; y++) damage(y, 0, T.cols);
}

static void hide(void)
{
	if (shown) repaint();
	shown = clicked = 0;
	T.watch = 0;
}

static void void_all(void)
{
	shown = dragging = clicked = 0;
	T.watch = 0;
}

/* ------------------------------------------------------------------- words */

static int is_word(const struct cell *c)
{
	u32 cp = c->attr & SPACER ? c[-1].cp : c->cp;
	cp = *cluster_get(cp);
	if (cp <= ' ' || cp == 0xa0) return 0;
	if ((cp >= '0' && cp <= '9') || ((cp | 32) >= 'a' && (cp | 32) <= 'z')) return 1;
	if (cp < 0x80) return word_chars && strchr(word_chars, cp);
	return !(cp >= 0x2000 && cp < 0x2070) && !(cp >= 0x2190 && cp < 0x2c00)
	       && !(cp >= 0x3000 && cp < 0x3004);
}

static struct pos word_start(struct pos p)
{
	const struct cell *c = line_at(p.line, NULL);
	int kind;
	if (!c) return p;
	p.col = MIN(p.col, T.cols - 1);
	kind = is_word(c + p.col);
	for (;;) {
		while (p.col > 0 && kind && is_word(c + p.col - 1)) p.col--;
		if (p.col || !kind) return p;
		int wraps;
		if (!(c = line_at(p.line - 1, &wraps)) || !wraps || !is_word(c + T.cols - 1))
			return p;
		p.line--;
		p.col = T.cols;
	}
}

static struct pos word_end(struct pos p)
{
	int wraps;
	const struct cell *c = line_at(p.line, &wraps);
	if (!c) return p;
	p.col = MIN(p.col, T.cols - 1);
	if (!is_word(c + p.col)) return p.col++, p;
	for (;;) {
		while (p.col < T.cols && is_word(c + p.col)) p.col++;
		if (p.col < T.cols || !wraps) return p;
		if (!(c = line_at(p.line + 1, &wraps)) || !is_word(c)) return p;
		p.line++;
		p.col = 0;
	}
}

/* --------------------------------------------------------------- selecting */

static void update(void)
{
	struct pos a = before(head, anchor) ? head : anchor;
	struct pos b = before(head, anchor) ? anchor : head;
	int wraps;
	if (clicks == 2) {
		a = word_start(a);
		b = word_end(b);
	} else if (clicks >= 3) {
		while (line_at(a.line - 1, &wraps) && wraps) a.line--;
		while (line_at(b.line, &wraps) && wraps) b.line++;
		a.col = 0;
		b.col = T.cols;
	}
	from = a;
	to = b;
	shown = before(a, b);
	T.watch = shown;
	T.watch_lo = a.line;
	T.watch_hi = b.line;
	repaint();
}

/* The selected columns of a line, as [*a, *b). */
static int span(u32 line, int *a, int *b)
{
	if (!shown || line - from.line > to.line - from.line) return 0;
	*a = line == from.line ? from.col : 0;
	*b = line == to.line ? to.col : T.cols;
	return *a < *b;
}

static void paint(int y, struct cell *c, int cols)
{
	int a, b;
	if (!span(top_line() + y, &a, &b)) return;
	if (a < cols && c[a].attr & SPACER) a--;
	if (b < cols && c[b].attr & SPACER) b++;
	for (; a < b && a < cols; a++) {
		c[a].fg = C_SEL_FG;
		c[a].bg = C_SEL_BG;
		c[a].attr &= ~(REVERSE | DIM | HIDDEN);
		if (T.mode & M_REVERSE) c[a].attr |= REVERSE;
	}
}

static char *text(size_t *len)
{
	size_t n = 0, cap = 256;
	char *s = xmalloc(cap);
	int a, b, wraps;
	u32 first = first_line();
	u32 l = (int)(from.line - first) < 0 ? first : from.line;
	for (; (int)(to.line - l) >= 0; l++) {
		const struct cell *c = line_at(l, &wraps);
		if (!c) break;
		if (!span(l, &a, &b)) continue;
		if (!wraps) b = MIN(b, row_used(c, T.cols));
		else if (b == T.cols && !c[b - 1].cp && !(c[b - 1].attr & SPACER)) b--;
		for (; a < b; a++) {
			if (c[a].attr & SPACER) continue;
			const u32 *e = cluster_get(c[a].cp ? c[a].cp : ' ');
			if (cap - n < 20) s = xrealloc(s, cap *= 2);
			for (int i = 0; i < 4 && e[i]; i++) n += utf8_put(s + n, e[i]);
		}
		if (l != to.line && !wraps) {
			if (cap - n < 20) s = xrealloc(s, cap *= 2);
			s[n++] = '\n';
		}
	}
	if (clicks >= 3 && n && s[n - 1] != '\n') s[n++] = '\n';
	*len = n;
	return xrealloc(s, n);
}

static void copy_to(int clipboard)
{
	size_t n;
	char *s;
	if (!shown) return;
	s = text(&n);
	if (n) B->copy(clipboard, s, n);
	else free(s);
}

static struct pos at(const struct mouse *m)
{
	int y = CLAMP(m->py < 0 ? 0 : m->py / cell_h, 0, T.rows - 1);
	int x = clicks >= 2 ? m->px / cell_w : (m->px + cell_w / 2) / cell_w;
	return (struct pos){ top_line() + y, CLAMP(m->px < 0 ? 0 : x, 0, T.cols) };
}

static struct mouse held;

static int mouse(struct mouse *m)
{
	if (m->type == PRESS && m->button == 2) {
		B->paste(0);
		return 1;
	}
	if (m->type == PRESS && m->button == 1) {
		/* Programs that use the mouse need Shift to select at all. */
		int more = m->mods & SHIFT && !(T.mode & M_MOUSE);
		if (more && shown) {
			int left = before(at(m), from);
			anchor = left ? to : from;
			if (left && clicks == 2 && anchor.col) anchor.col--; /* a cell, not a gap */
		} else if (more && clicked) {
			clicks = 1;
		} else {
			int again = m->time - last_time < 400 && m->x == last_x && m->y == last_y;
			hide();
			clicks = again ? clicks % 3 + 1 : 1;
			last_time = m->time;
			last_x = m->x;
			last_y = m->y;
			anchor = at(m);
			clicked = 1;
		}
		head = at(m);
		dragging = 1;
		update();
		return 1;
	}
	if (m->type == MOVE && dragging) {
		int dir = m->py < 0 ? 1 : m->py >= T.rows * cell_h ? -1 : 0;
		held = *m;
		if (dir && !scroll_dir) wake_in(30);
		scroll_dir = dir;
		head = at(m);
		update();
		return 1;
	}
	if (m->type == RELEASE && m->button == 1 && dragging) {
		dragging = scroll_dir = 0;
		copy_to(0);
		if (copy_on_select) copy_to(1);
		return 1;
	}
	return 0;
}

static void tick(void) /* keep scrolling while the mouse is outside */
{
	if (!dragging || !scroll_dir) return;
	scroll_view(scroll_dir);
	head = at(&held);
	update();
	wake_in(30);
}

/* ------------------------------------------------- copying by programs */

static int osc(int num, char *s, size_t n)
{
	int clipboard = 0, bits = 0, k = 0;
	u32 v = 0;
	size_t i = 0;
	char *out;
	if (num != 52) return 0;
	for (; i < n && s[i] != ';'; i++) if (s[i] == 'c') clipboard = 1;
	if (i == 0) clipboard = 1;
	if (i++ >= n || !osc52 || s[i] == '?') return 1; /* never tell programs */
	out = xmalloc((n - i) * 3 / 4 + 4);
	for (; i < n && s[i] != '='; i++) {
		int c = s[i], d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26
			: c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
		if (d < 0) {
			free(out);
			return 1;
		}
		v = v << 6 | d;
		if ((bits += 6) >= 8) out[k++] = v >> (bits -= 8);
	}
	if (k) B->copy(clipboard, xrealloc(out, k), k);
	else free(out);
	return 1;
}

static void act_copy(const char *a) { (void)a; copy_to(1); }
static void act_paste(const char *a) { (void)a; B->paste(1); }
static void act_paste_selection(const char *a) { (void)a; B->paste(0); }

static const struct option options[] = {
	{ "selection", "word_characters", T_STR, &word_chars },
	{ "selection", "copy_on_select", T_BOOL, &copy_on_select },
	{ "selection", "programs_can_copy", T_BOOL, &osc52 },
	{ 0 }
};
static const struct action actions[] = {
	{ "copy", act_copy }, { "paste", act_paste },
	{ "paste_selection", act_paste_selection }, { 0 }
};

MODULE(selection) {
	.name = "selection",
	.options = options,
	.actions = actions,
	.mouse = mouse,
	.paint = paint,
	.changed = hide,
	.reset = void_all,
	.osc = osc,
	.tick = tick,
};
