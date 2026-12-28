/* render.c - paints the rows that changed. */
#include <stdlib.h>
#include <string.h>
#include "mote.h"

int bold_is_bright;

static struct cell *line;
static int linecap;
static int cur_x, cur_y, cur_look;     /* the cursor as it was last painted */

enum { SEEN = 1, FOCUSED = 2 };        /* plus the shape << 2 */

static void look(const struct cell *c, int block, u32 *fg, u32 *bg)
{
	u16 f = c->fg;
	int a = c->attr;
	if (block) {
		*fg = a & HIDDEN ? col_cursor : col_cursor_text;
		*bg = col_cursor;
		return;
	}
	if (a & BOLD && bold_is_bright && f >= C_PALETTE && f < C_PALETTE + 8) f += 8;
	*fg = color_get(f, 0);
	*bg = color_get(c->bg, 1);
	if (!!(a & REVERSE) != !!(T.mode & M_REVERSE)) {
		u32 t = *fg;
		*fg = *bg;
		*bg = t;
	}
	if (a & DIM) { /* two thirds of the way from the background */
		u32 v = 0;
		for (int i = 0; i < 24; i += 8)
			v |= ((*fg >> i & 255) * 2 + (*bg >> i & 255)) / 3 << i;
		*fg = v;
	}
	if (a & HIDDEN) *fg = *bg;
}

static void paint(int y, int a, int b, int cx, int shape)
{
	u32 ids[128], fg, bg, runfg = 0, runbg = 0;
	int n = 0, start = a, x, w;

	B->row(y);
	for (x = a; x < b; x++) {
		look(&line[x], x == cx && shape == 0, &fg, &bg);
		if (line[x].attr & SPACER && x > a)
			look(&line[x - 1], x - 1 == cx && shape == 0, &fg, &bg);
		if (x == a) runbg = bg;
		if (bg != runbg) {
			B->fill(start * cell_w, 0, (x - start) * cell_w, cell_h, runbg);
			start = x;
			runbg = bg;
		}
	}
	B->fill(start * cell_w, 0, (b - start) * cell_w, cell_h, runbg);

	for (x = a; x < b; x += w) {
		const struct cell *c = &line[x];
		int blank = c->cp <= ' ';
		w = c->attr & WIDE ? 2 : 1;
		look(c, x == cx && shape == 0, &fg, &bg);
		if (n && ((fg != runfg && !blank) || n == LEN(ids))) {
			B->glyphs(start * cell_w, runfg, ids, n);
			n = 0;
		}
		if (blank && !n) continue;
		if (!n) start = x, runfg = fg;
		ids[n++] = blank ? ' ' : GLYPH(c->cp, c->attr);
	}
	if (n) B->glyphs(start * cell_w, runfg, ids, n);

	for (x = a; x < b; x++) {
		if (!(line[x].attr & (UNDER | STRIKE))) continue;
		int at = line[x].attr & SPACER ? x - 1 : x;
		look(&line[x], at == cx && shape == 0, &fg, &bg);
		if (line[x].attr & UNDER)
			B->fill(x * cell_w, MIN(cell_base + 1, cell_h - font_line), cell_w,
				font_line, fg);
		if (line[x].attr & STRIKE)
			B->fill(x * cell_w, font_strike, cell_w, font_line, fg);
	}

	if (cx >= a && cx < b && shape) {
		int px = cx * cell_w, t = MIN(MAX(font_line, 2), MIN(cell_w, cell_h));
		w = line[cx].attr & WIDE ? cell_w * 2 : cell_w;
		if (shape == 1) B->fill(px, cell_h - t, w, t, col_cursor);
		else if (shape == 2) B->fill(px, 0, t, cell_h, col_cursor);
		else { /* a hollow block while the window has no focus */
			t = font_line;
			B->fill(px, 0, w, t, col_cursor);
			B->fill(px, cell_h - t, w, t, col_cursor);
			B->fill(px, 0, t, cell_h, col_cursor);
			B->fill(px + w - t, 0, t, cell_h, col_cursor);
		}
	}
	B->row_end(a * cell_w, (b - a) * cell_w);
}

void render(void)
{
	extern int cursor_shape;
	int x = T.cur.x, y = T.cur.y + T.view;
	int shape = T.shape == 255 ? cursor_shape : T.shape;
	int seen = T.mode & M_SHOWCURSOR && !T.blink_off && y < T.rows;
	int now = seen ? SEEN | (T.focused ? FOCUSED : 0) | shape << 2 : 0;

	if (T.view) damage_all();
	if (now != cur_look || x != cur_x || y != cur_y) {
		if (cur_look && cur_y < T.rows) damage(cur_y, MIN(cur_x, T.cols - 1), T.cols);
		if (now) damage(y, x, x + 1);
		cur_look = now;
		cur_x = x;
		cur_y = y;
	}
	if (!T.focused && shape == 0) shape = 3;

	if (linecap < T.cols) line = xrealloc(line, (linecap = T.cols) * sizeof *line);
	for (y = 0; y < T.rows; y++) {
		int a = T.lo[y], b = MIN(T.hi[y], T.cols);
		if (a >= b) continue;
		memcpy(line, view_row(y), T.cols * sizeof *line);
		EACH_MODULE(m) if (m->paint) m->paint(y, line, T.cols);
		if (line[a].attr & SPACER && a) a--;
		if (line[b - 1].attr & WIDE && b < T.cols) b++;
		x = cur_x;
		if (line[x].attr & SPACER && x) x--;
		paint(y, a, b, now && y == cur_y ? x : -1, shape);
		T.lo[y] = 0xffff;
		T.hi[y] = 0;
	}
	T.dirty = 0;
	B->frame();
	font_idle();
}
