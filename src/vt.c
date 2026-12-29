/* vt.c - turns the bytes a program prints into changes on the screen.
 *
 * The parser is the usual state machine for DEC and xterm escape codes. No
 * input can make it fail: unknown sequences are read to their end and
 * ignored. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mote.h"

enum { GROUND, ESC, ESC_MORE, CSI, CSI_SKIP, STR, STR_ESC };

static u8 state;
static u8 inter, priv;             /* bytes such as ' ' or '$', and '?' or '>' */
static int par[32], npar;
static u32 sub;                    /* bit i: parameter i followed a ':' */
static u32 ucp, umin;              /* UTF-8 character being put together */
static u8 uneed;
static u32 last;                   /* for REP: set right after a character */
static u8 full;                    /* more parameters than there is room for */
static u8 kind;                    /* introducer of the current string */
static u8 st_bel;                  /* the string ended with BEL */
static char *str;
static size_t nstr, capstr;
static u8 toolong;
static char *title, *titles[8];    /* the current one and those put aside */
static int ntitles;

#define P(i, def) ((i) < npar && par[i] ? par[i] : (def))
#define CUR T.cur

int plain_prompt;
static char at_prompt;                 /* the shell is waiting for a command */

static struct cell ink(void)
{
	struct cell c = CUR.pen;
	if (at_prompt && T.mode & M_PASTE && T.scr == &T.main) c.fg = c.bg = C_DEFAULT;
	return c;
}
#define SEND(s) pty_write(s, sizeof(s) - 1)

static void reply(const char *fmt, int a, int b, int c)
{
	char buf[64];
	int n = snprintf(buf, sizeof buf, fmt, a, b, c);
	pty_write(buf, MIN(n, (int)sizeof buf - 1));
}

/* --------------------------------------------------------------- printing */

static void new_colors(void) /* the space around the text needs them too */
{
	damage_all();
	B->border();
}

static void index_down(void)
{
	if (CUR.y == T.bot) grid_scroll_up(T.top, T.bot, 1, 1);
	else if (CUR.y < T.rows - 1) CUR.y++;
}

static void index_up(void)
{
	if (CUR.y == T.top) grid_scroll_down(T.top, T.bot, 1);
	else if (CUR.y > 0) CUR.y--;
}

static void wrap_line(void)
{
	row(CUR.y)[T.cols - 1].attr |= WRAP;
	index_down();
	CUR.x = 0;
}

static void insert_cells(int n)
{
	struct cell *c = row(CUR.y);
	int x = CUR.x;
	n = MIN(n, T.cols - x);
	if (c[x].attr & SPACER) grid_split_wide(CUR.y, x);
	c[T.cols - 1].attr &= ~WRAP;
	memmove(c + x + n, c + x, (T.cols - x - n) * sizeof *c);
	for (int i = x; i < x + n; i++) c[i].attr = 0; /* already moved away */
	if (c[T.cols - 1].attr & WIDE) {
		c[T.cols - 1].cp = ' ';
		c[T.cols - 1].attr &= ~WIDE;
	}
	grid_clear(CUR.y, x, x + n);
	touch(CUR.y, x, T.cols);
}

static void delete_cells(int n)
{
	struct cell *c = row(CUR.y);
	int x = CUR.x;
	n = MIN(n, T.cols - x);
	grid_clear(CUR.y, x, x + n);
	c[T.cols - 1].attr &= ~WRAP;
	memmove(c + x, c + x + n, (T.cols - x - n) * sizeof *c);
	for (int i = T.cols - n; i < T.cols; i++) c[i].attr = 0;
	grid_clear(CUR.y, T.cols - n, T.cols);
	touch(CUR.y, x, T.cols);
}

static void put(u32 cp)
{
	int w = cwidth(cp), x;
	struct cell *c;

	if (cp >= 0x7f && cp < 0xa0) return;
	if (!w) { /* combining mark: belongs to the character before it */
		x = CUR.pending ? CUR.x : CUR.x - 1;
		if (x < 0) return;
		c = row(CUR.y);
		if (c[x].attr & SPACER && x) x--;
		u32 joined = cluster_add(c[x].cp ? c[x].cp : ' ', cp);
		c[x].cp = joined;
		touch(CUR.y, x, MIN(x + 2, T.cols));
		return;
	}
	if (w > T.cols) cp = 0xfffd, w = 1;
	if (CUR.pending) {
		if (T.mode & M_WRAP) wrap_line();
		CUR.pending = 0;
	}
	if (CUR.x + w > T.cols) {
		if (T.mode & M_WRAP) {
			grid_clear(CUR.y, CUR.x, T.cols);
			wrap_line();
		} else {
			CUR.x = T.cols - w;
		}
	}
	x = CUR.x;
	if (T.mode & M_INSERT) insert_cells(w);
	c = row(CUR.y) + x;
	if (c[0].attr & (WIDE | SPACER)) grid_split_wide(CUR.y, x);
	if (w == 2 && c[1].attr & (WIDE | SPACER)) grid_split_wide(CUR.y, x + 1);
	c[0] = ink();
	c[0].cp = cp;
	if (w == 2) {
		c[1] = ink();
		c[1].cp = 0;
		c[0].attr |= WIDE;
		c[1].attr |= SPACER;
	}
	touch(CUR.y, x, x + w);
	CUR.x += w;
	if (CUR.x >= T.cols) {
		CUR.x = T.cols - 1;
		CUR.pending = 1;
	}
	last = cp;
}

/* The common case, kept fast: plain text without wide cells around it. */
static void put_ascii(const u8 *s, int n)
{
	last = s[n - 1];
	while (n) {
		if (CUR.pending) {
			wrap_line();
			CUR.pending = 0;
		}
		int x = CUR.x, k = MIN(n, T.cols - x);
		struct cell *c = row(CUR.y) + x, pen = ink();
		if (c[0].attr & SPACER) grid_split_wide(CUR.y, x);
		if (c[k - 1].attr & WIDE) grid_split_wide(CUR.y, x + k - 1);
		for (int i = 0; i < k; i++) {
			pen.cp = s[i];
			c[i] = pen;
		}
		touch(CUR.y, x, x + k);
		s += k;
		n -= k;
		CUR.x += k;
		if (CUR.x == T.cols) {
			CUR.x--;
			CUR.pending = 1;
		}
	}
}

static u32 line_drawing(u32 c)
{
	static const u16 t[] = {
		0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0xb0, 0xb1,
		0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c, 0x23ba,
		0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534, 0x252c,
		0x2502, 0x2264, 0x2265, 0x3c0, 0x2260, 0xa3, 0xb7,
	};
	return c >= 0x60 && c <= 0x7e ? t[c - 0x60] : c == 0x5f ? ' ' : c;
}

/* ----------------------------------------------------------------- cursor */

static void move_to(int x, int y)
{
	int lo = CUR.origin ? T.top : 0, hi = CUR.origin ? T.bot : T.rows - 1;
	CUR.x = CLAMP(x, 0, T.cols - 1);
	CUR.y = CLAMP(y, lo, hi);
	CUR.pending = 0;
}

static void move_rows(int n) /* stops at the scroll region */
{
	int y = CUR.y + n;
	if (n < 0) y = MAX(y, CUR.y >= T.top ? T.top : 0);
	else y = MIN(y, CUR.y <= T.bot ? T.bot : T.rows - 1);
	CUR.y = y;
	CUR.pending = 0;
}

static void save_cursor(void)
{
	T.scr->saved = CUR;
}

static void restore_cursor(void)
{
	CUR = T.scr->saved;
	CUR.x = MIN(CUR.x, T.cols - 1);
	CUR.y = MIN(CUR.y, T.rows - 1);
}

static void tab(int n)
{
	while (n > 0 && CUR.x < T.cols - 1) {
		CUR.x++;
		if (T.tabs[CUR.x / 8] >> CUR.x % 8 & 1) n--;
	}
	while (n < 0 && CUR.x > 0) {
		CUR.x--;
		CUR.pending = 0; /* a tab in a full line leaves it as it is */
		if (T.tabs[CUR.x / 8] >> CUR.x % 8 & 1) n++;
	}
}

/* ------------------------------------------------------------------ modes */

static u32 dec_mode(int m)
{
	switch (m) {
	case 1: return M_APPCURSOR;
	case 5: return M_REVERSE;
	case 7: return M_WRAP;
	case 9: return M_MOUSE_X10;
	case 25: return M_SHOWCURSOR;
	case 66: return M_APPKEYPAD;
	case 1000: return M_MOUSE_CLICK;
	case 1002: return M_MOUSE_DRAG;
	case 1003: return M_MOUSE_MOVE;
	case 1004: return M_FOCUS;
	case 1006: return M_MOUSE_SGR;
	case 1007: return M_ALTSCROLL;
	case 2004: return M_PASTE;
	case 2026: return M_SYNC;
	case 47: case 1047: case 1049: return M_ALT;
	}
	return 0;
}

/* Shells ask for bracketed paste while they wait for a command, and end it
 * before they run one. zsh does so after its prompt, so clean that up too. */
static void set_prompt(int on)
{
	at_prompt = on && plain_prompt && T.scr == &T.main && shell_in_front();
	if (!at_prompt) return;
	for (int y = CUR.y; y >= 0; y--) {
		struct cell *c = row(y);
		if (y < CUR.y && !(c[T.cols - 1].attr & WRAP)) break;
		for (int x = 0; x < T.cols; x++) c[x].fg = c[x].bg = C_DEFAULT;
		damage(y, 0, T.cols);
	}
}

static void set_dec(int m, int on)
{
	u32 bit = dec_mode(m);
	if (m == 6) {
		CUR.origin = on;
		move_to(0, on ? T.top : 0);
		return;
	}
	if (m == 1048) {
		if (on) save_cursor();
		else restore_cursor();
		return;
	}
	if (!bit) return;
	if (bit & M_MOUSE) T.mode &= ~M_MOUSE; /* only one kind at a time */
	T.mode = on ? T.mode | bit : T.mode & ~bit;
	if (bit == M_PASTE) set_prompt(on);
	if (bit == M_REVERSE) new_colors();
	if (bit == M_ALT) {
		int was = T.scr == &T.alt;
		if (m == 1049 && on && !was) save_cursor();
		grid_alt(on);
		if (m == 1049 && on && was)
			for (int y = 0; y < T.rows; y++) grid_clear(y, 0, T.cols);
		if (m == 1049 && !on && was) CUR = T.main.cur;
		CUR.x = MIN(CUR.x, T.cols - 1);
		CUR.y = MIN(CUR.y, T.rows - 1);
	}
}

static void sgr_color(int *i, u16 *out)
{
	int k = *i + 1, end = k, mode = k < npar ? par[k] : 0;
	u16 c = *out;
	if (k < npar && sub >> k & 1) {
		while (end < npar && sub >> end & 1) end++;
		if (mode == 2 && end - k >= 5) k++; /* 38:2:<space>:r:g:b */
	} else {
		end = MIN(k + (mode == 5 ? 2 : mode == 2 ? 4 : 1), npar);
	}
	if (mode == 5 && k + 1 < end && par[k + 1] < 256)
		c = C_PALETTE + par[k + 1];
	else if (mode == 2 && k + 3 < end)
		c = color_rgb(MIN(par[k + 1], 255) << 16 | MIN(par[k + 2], 255) << 8
			      | MIN(par[k + 3], 255));
	*out = c;
	*i = end - 1;
}

static void sgr(void)
{
	struct cell *p = &CUR.pen;
	u16 ignored = 0;
	if (!npar) npar = 1, par[0] = 0;
	for (int i = 0; i < npar; i++) {
		int v = par[i];
		switch (v) {
		case 0: p->attr = 0; p->fg = p->bg = C_DEFAULT; break;
		case 1: p->attr |= BOLD; break;
		case 2: p->attr |= DIM; break;
		case 3: p->attr |= ITALIC; break;
		case 4:
			if (i + 1 < npar && sub >> (i + 1) & 1 && !par[i + 1])
				p->attr &= ~UNDER;
			else
				p->attr |= UNDER;
			break;
		case 7: p->attr |= REVERSE; break;
		case 8: p->attr |= HIDDEN; break;
		case 9: p->attr |= STRIKE; break;
		case 21: p->attr |= UNDER; break;
		case 22: p->attr &= ~(BOLD | DIM); break;
		case 23: p->attr &= ~ITALIC; break;
		case 24: p->attr &= ~UNDER; break;
		case 27: p->attr &= ~REVERSE; break;
		case 28: p->attr &= ~HIDDEN; break;
		case 29: p->attr &= ~STRIKE; break;
		case 38: sgr_color(&i, &p->fg); break;
		case 39: p->fg = C_DEFAULT; break;
		case 48: sgr_color(&i, &p->bg); break;
		case 49: p->bg = C_DEFAULT; break;
		case 58: sgr_color(&i, &ignored); break;
		default:
			if (v >= 30 && v <= 37) p->fg = C_PALETTE + v - 30;
			else if (v >= 40 && v <= 47) p->bg = C_PALETTE + v - 40;
			else if (v >= 90 && v <= 97) p->fg = C_PALETTE + v - 82;
			else if (v >= 100 && v <= 107) p->bg = C_PALETTE + v - 92;
		}
		while (i + 1 < npar && sub >> (i + 1) & 1) i++;
	}
}

/* ------------------------------------------------------------ dispatching */

static void soft_reset(void)
{
	T.mode = (T.mode & (M_ALT | M_REVERSE)) | M_WRAP | M_SHOWCURSOR | M_ALTSCROLL;
	T.top = 0;
	T.bot = T.rows - 1;
	struct cursor c = { .x = CUR.x, .y = CUR.y };
	CUR = c;
	memset(&T.scr->saved, 0, sizeof T.scr->saved);
}

char *clean_text(const char *s, size_t n)
{
	const char *end = s + MIN(n, 256);
	char *o, *t = xmalloc((size_t)(end - s) * 3 + 1), *all;
	for (o = t; s < end;) {
		u32 c = utf8_get(&s, end);
		if (c >= 0x20 && (c < 0x7f || c >= 0xa0)) o += utf8_put(o, c);
	}
	*o = 0;
	all = xstrdup(t);
	free(t);
	return all;
}

static void set_title(const char *s, size_t n)
{
	free(title);
	title = clean_text(s, n);
	B->title(title);
}

void vt_reset(void)
{
	grid_reset();
	T.mode = 0;
	soft_reset();
	T.mode &= ~M_REVERSE;
	T.shape = 255; /* back to the configured shape */
	colors_reset(-1);
	state = GROUND;
	uneed = 0;
	T.view = 0;
	new_colors();
}

static void erase_display(int how)
{
	int y0 = 0, y1 = T.rows;
	if (how == 0) {
		grid_clear(CUR.y, CUR.x, T.cols);
		y0 = CUR.y + 1;
	} else if (how == 1) {
		grid_clear(CUR.y, 0, CUR.x + 1);
		y1 = CUR.y;
	} else if (how == 3) {
		if (H && T.scr == &T.main) {
			H->clear();
			T.view = 0;
			damage_all();
		}
		return;
	} else if (how != 2) {
		return;
	}
	for (int y = y0; y < y1; y++) grid_clear(y, 0, T.cols);
}

static void erase_line(int how)
{
	if (how <= 2)
		grid_clear(CUR.y, how ? 0 : CUR.x, how == 1 ? CUR.x + 1 : T.cols);
}

static void esc_done(u8 c)
{
	state = GROUND;
	last = 0;
	if (inter) {
		switch (inter) {
		case '(': case ')': case '*': case '+':
			CUR.g[inter - '('] = c == '0';
			break;
		case '#':
			if (c != '8') break;
			for (int y = 0; y < T.rows; y++) {
				grid_clear(y, 0, T.cols);
				for (int x = 0; x < T.cols; x++)
					row(y)[x] = (struct cell){ .cp = 'E' };
			}
			T.top = 0;
			T.bot = T.rows - 1;
			move_to(0, 0);
		}
		return;
	}
	switch (c) {
	case '7': save_cursor(); break;
	case '8': restore_cursor(); break;
	case 'D': index_down(); CUR.pending = 0; break;
	case 'E': index_down(); CUR.x = 0; CUR.pending = 0; break;
	case 'M': index_up(); CUR.pending = 0; break;
	case 'H': T.tabs[CUR.x / 8] |= 1 << CUR.x % 8; break;
	case 'Z': SEND("\033[?62;22c"); break;
	case 'c': vt_reset(); break;
	case '=': T.mode |= M_APPKEYPAD; break;
	case '>': T.mode &= ~M_APPKEYPAD; break;
	case 'n': CUR.gl = 2; break;
	case 'o': CUR.gl = 3; break;
	}
}

static void csi_private(u8 c)
{
	if (inter == '$' && c == 'p') {
		int m = P(0, 0), v = 0;
		if (priv == '?') {
			u32 bit = dec_mode(m);
			if (m == 6) v = CUR.origin ? 1 : 2;
			else if (bit) v = T.mode & bit ? 1 : 2;
			reply("\033[?%d;%d$y", m, v, 0);
		}
		return;
	}
	if (inter) return;
	if (priv == '?') {
		switch (c) {
		case 'h': case 'l':
			for (int i = 0; i < npar; i++) set_dec(par[i], c == 'h');
			break;
		case 'J': if (P(0, 0) < 3) erase_display(P(0, 0)); break;
		case 'K': erase_line(P(0, 0)); break;
		case 'n':
			if (P(0, 0) == 6)
				reply("\033[?%d;%dR", CUR.y + 1 - (CUR.origin ? T.top : 0),
				      CUR.x + 1, 0);
		}
		return;
	}
	if (priv == '>' && c == 'c' && !P(0, 0)) SEND("\033[>1;10;0c");
	if (priv == '>' && c == 'q' && !P(0, 0)) {
		static const char v[] = "\033P>|mote(" MOTE_VERSION ")\033\\";
		pty_write(v, sizeof v - 1);
	}
	if (priv == '=' && c == 'c' && !P(0, 0)) SEND("\033P!|00000000\033\\");
}

static void csi_done(u8 c)
{
	int n = P(0, 1), y;
	u32 again = last;
	state = GROUND;
	last = 0;
	if (priv) {
		csi_private(c);
		return;
	}
	if (inter) {
		if (inter == ' ' && c == 'q') {
			int s = P(0, 0);
			T.shape = s == 0 ? 255 : s <= 2 ? 0 : s <= 4 ? 1 : s <= 6 ? 2 : T.shape;
		} else if (inter == '!' && c == 'p') {
			soft_reset();
		} else if (inter == '$' && c == 'p') {
			int m = P(0, 0);
			reply("\033[%d;%d$y", m, m == 4 ? (T.mode & M_INSERT ? 1 : 2)
			      : m == 20 ? (T.mode & M_CRLF ? 1 : 2) : 0, 0);
		}
		return;
	}
	switch (c) {
	case '@': insert_cells(n); CUR.pending = 0; break;
	case 'A': move_rows(-n); break;
	case 'B': move_rows(n); break;
	case 'e': move_to(CUR.x, CUR.y + n); break;
	case 'C': case 'a': move_to(CUR.x + n, CUR.y); break;
	case 'D': move_to(CUR.x - n, CUR.y); break;
	case 'E': move_rows(n); CUR.x = 0; break;
	case 'F': move_rows(-n); CUR.x = 0; break;
	case 'G': case '`': move_to(n - 1, CUR.y); break;
	case 'H': case 'f':
		move_to(P(1, 1) - 1, n - 1 + (CUR.origin ? T.top : 0));
		break;
	case 'd': move_to(CUR.x, n - 1 + (CUR.origin ? T.top : 0)); break;
	case 'I': tab(n); break;
	case 'Z': tab(-n); break;
	case 'J': erase_display(P(0, 0)); CUR.pending = 0; break;
	case 'K':
		erase_line(P(0, 0));
		CUR.pending = 0;
		break;
	case 'L': case 'M':
		if (CUR.y < T.top || CUR.y > T.bot) break;
		if (c == 'L') grid_scroll_down(CUR.y, T.bot, n);
		else grid_scroll_up(CUR.y, T.bot, n, 0);
		CUR.x = 0;
		CUR.pending = 0;
		break;
	case 'P': delete_cells(n); CUR.pending = 0; break;
	case 'S': grid_scroll_up(T.top, T.bot, n, 1); break;
	case 'T': if (npar < 2) grid_scroll_down(T.top, T.bot, n); break;
	case 'X':
		grid_clear(CUR.y, CUR.x, CUR.x + MIN(n, T.cols));
		CUR.pending = 0;
		break;
	case 'b':
		if (again) for (n = MIN(n, T.cols * T.rows); n--;) put(again);
		last = 0;
		break;
	case 'c': if (!P(0, 0)) SEND("\033[?62;22c"); break;
	case 'g':
		if (P(0, 0) == 0) T.tabs[CUR.x / 8] &= ~(1 << CUR.x % 8);
		else if (P(0, 0) == 3) memset(T.tabs, 0, T.cols / 8 + 1);
		break;
	case 'h': case 'l':
		for (int i = 0; i < npar; i++) {
			u32 bit = par[i] == 4 ? M_INSERT : par[i] == 20 ? M_CRLF : 0;
			T.mode = c == 'h' ? T.mode | bit : T.mode & ~bit;
		}
		break;
	case 'm': sgr(); break;
	case 'n':
		if (P(0, 0) == 5) SEND("\033[0n");
		else if (P(0, 0) == 6)
			reply("\033[%d;%dR", CUR.y + 1 - (CUR.origin ? T.top : 0),
			      CUR.x + 1, 0);
		break;
	case 'r':
		y = MIN(P(1, T.rows), T.rows) - 1;
		if (n - 1 < y) {
			T.top = n - 1;
			T.bot = y;
			move_to(0, CUR.origin ? T.top : 0);
		}
		break;
	case 's': save_cursor(); break;
	case 'u': restore_cursor(); break;
	case 't':
		switch (P(0, 0)) {
		case 14: reply("\033[4;%d;%dt", T.rows * cell_h, T.cols * cell_w, 0); break;
		case 16: reply("\033[6;%d;%dt", cell_h, cell_w, 0); break;
		case 18: reply("\033[8;%d;%dt", T.rows, T.cols, 0); break;
		case 22:
			if (P(1, 0) == 1) break;
			if (ntitles == LEN(titles)) {
				free(titles[0]);
				memmove(titles, titles + 1, --ntitles * sizeof *titles);
			}
			titles[ntitles++] = title ? xstrdup(title) : NULL;
			break;
		case 23:
			if (P(1, 0) == 1 || !ntitles) break;
			free(title);
			title = titles[--ntitles];
			B->title(title ? title : first_title);
		}
	}
}

/* OSC 4, 10, 11 and 12: change or report a colour. */
static void osc_color(int num, int index, const char *spec)
{
	u32 *c = num == 4 ? &palette[index] : num == 10 ? &col_fg
		 : num == 11 ? &col_bg : &col_cursor;
	u32 v = *c;
	if (*spec == '?') {
		char b[64];
		int r = v >> 16 & 255, g = v >> 8 & 255, bl = v & 255, n;
		n = num == 4 ? snprintf(b, sizeof b, "\033]4;%d;", index)
			     : snprintf(b, sizeof b, "\033]%d;", num);
		n += snprintf(b + n, sizeof b - n, "rgb:%02x%02x/%02x%02x/%02x%02x%s",
			      r, r, g, g, bl, bl, st_bel ? "\a" : "\033\\");
		pty_write(b, n);
	} else if (color_parse(spec, &v)) {
		*c = v;
		new_colors();
	}
}

static void osc_done(void)
{
	char *s = str, *next;
	int num = 0;
	if (*s < '0' || *s > '9') return;
	while (*s >= '0' && *s <= '9' && num < 100000) num = num * 10 + *s++ - '0';
	if (*s == ';') s++;
	else if (*s) return;
	switch (num) {
	case 0: case 2:
		set_title(s, nstr - (s - str));
		return;
	case 4:
		while (*s) {
			char *spec = strchr(s, ';');
			int i = atoi(s);
			if (!spec++) return;
			if ((next = strchr(spec, ';'))) *next++ = 0;
			if (i >= 0 && i < 256) osc_color(4, i, spec);
			if (!next) return;
			s = next;
		}
		return;
	case 10: case 11: case 12:
		for (; num <= 12 && *s; num++, s = next) {
			if ((next = strchr(s, ';'))) *next++ = 0;
			osc_color(num, 0, s);
			if (!next) return;
		}
		return;
	case 104:
		if (!*s) for (int i = 0; i < 256; i++) colors_reset(i);
		while (*s) {
			int i = atoi(s);
			if (i >= 0 && i < 256) colors_reset(i);
			if (!(s = strchr(s, ';'))) break;
			s++;
		}
		new_colors();
		return;
	case 110: case 111: case 112:
		colors_reset(256 + num - 110);
		new_colors();
		return;
	}
	EACH_MODULE(m) if (m->osc && m->osc(num, s, nstr - (s - str))) return;
}

static void dcs_done(void)
{
	if (str[0] == '+' && str[1] == 'q') {
		SEND("\033P0+r\033\\");
	} else if (str[0] == '$' && str[1] == 'q') {
		if (!strcmp(str + 2, "r"))
			reply("\033P1$r%d;%dr\033\\", T.top + 1, T.bot + 1, 0);
		else if (!strcmp(str + 2, " q"))
			reply("\033P1$r%d q\033\\", T.shape == 1 ? 4 : T.shape == 2 ? 6 : 2, 0, 0);
		else if (!strcmp(str + 2, "m")) {
			char b[96];
			int a = CUR.pen.attr, n = snprintf(b, sizeof b, "\033P1$r0");
			static const char code[] = "1234789", bit[] = { 1, 2, 4, 8, 16, 32, 64 };
			for (int i = 0; i < 7; i++)
				if (a & bit[i]) b[n++] = ';', b[n++] = code[i];
			for (int k = 0; k < 2; k++) {
				u16 c = k ? CUR.pen.bg : CUR.pen.fg;
				u32 v = color_get(c, k);
				if (c >= C_RGB)
					n += snprintf(b + n, sizeof b - n, ";%d:2::%d:%d:%d",
						      38 + k * 10, v >> 16 & 255, v >> 8 & 255, v & 255);
				else if (c)
					n += snprintf(b + n, sizeof b - n, ";%d:5:%d", 38 + k * 10,
						      c - C_PALETTE);
			}
			n += snprintf(b + n, sizeof b - n, "m\033\\");
			pty_write(b, n);
		} else {
			SEND("\033P0$r\033\\");
		}
	}
}

static void str_done(int run)
{
	state = GROUND;
	if (run && !toolong && str) {
		str[nstr] = 0;
		if (kind == ']') osc_done();
		else if (kind == 'P') dcs_done();
	}
	free(str);
	str = NULL;
	nstr = capstr = 0;
}

static void str_add(u8 c)
{
	if (toolong) return;
	if (nstr + 1 >= capstr) {
		/* Only clipboard text (OSC 52) may be long. */
		size_t max = kind == ']' && nstr > 3 && !memcmp(str, "52;", 3) ? 4 << 20 : 16384;
		if (capstr >= max) {
			toolong = 1;
			free(str);
			str = NULL;
			nstr = capstr = 0;
			return;
		}
		capstr = capstr ? capstr * 2 : 128;
		str = xrealloc(str, capstr);
	}
	str[nstr++] = c;
}

static void control(u8 c)
{
	if (c != 27) last = 0;
	switch (c) {
	case 7: on_bell(); break;
	case 8: if (CUR.x > 0) CUR.x--; CUR.pending = 0; break;
	case 9: tab(1); break;
	case 10: case 11: case 12:
		index_down();
		if (T.mode & M_CRLF) CUR.x = 0;
		CUR.pending = 0;
		break;
	case 13: CUR.x = 0; CUR.pending = 0; break;
	case 14: CUR.gl = 1; break;
	case 15: CUR.gl = 0; break;
	case 24: case 26: state = GROUND; break;
	case 27:
		state = ESC;
		inter = 0;
		break;
	}
}

static void start_string(u8 c)
{
	state = STR;
	kind = c;
	nstr = 0;
	toolong = 0;
	str_add(0);  /* make sure there is a buffer */
	nstr = 0;
}

/* One byte outside of the fast path. Returns 0 if it must be read again. */
static int step(u8 c)
{
	if (state == STR || state == STR_ESC) {
		if (state == STR_ESC) {
			if (c == '\\') {
				st_bel = 0;
				str_done(1);
				return 1;
			}
			str_done(0);
			state = ESC;
			inter = 0;
			return 0;
		}
		if (c == 27) state = STR_ESC;
		else if (c == 7 && kind == ']') {
			st_bel = 1;
			str_done(1);
		} else if (c == 24 || c == 26) str_done(0);
		else if (c >= 0x20 && c != 0x7f && (kind == ']' || kind == 'P')) str_add(c);
		return 1;
	}
	if (uneed && (c & 0xc0) != 0x80) { /* a character was cut short */
		uneed = 0;
		put(0xfffd);
		return 0;
	}
	if (c < 0x20) {
		control(c);
		return 1;
	}
	switch (state) {
	case GROUND:
		if (uneed) {
			ucp = ucp << 6 | (c & 63);
			if (--uneed) break;
			if (ucp < umin || ucp > 0x10ffff || (ucp >= 0xd800 && ucp < 0xe000))
				ucp = 0xfffd;
			put(ucp);
		} else if (c < 0x80) {
			if (c != 0x7f) put(CUR.g[CUR.gl] ? line_drawing(c) : c);
		} else if (c >= 0xc2 && c < 0xe0) uneed = 1, ucp = c & 31, umin = 0x80;
		else if (c >= 0xe0 && c < 0xf0) uneed = 2, ucp = c & 15, umin = 0x800;
		else if (c >= 0xf0 && c < 0xf5) uneed = 3, ucp = c & 7, umin = 0x10000;
		else put(0xfffd);
		break;
	case ESC:
		if (c == '[') {
			state = CSI;
			npar = full = 0;
			sub = 0;
			priv = inter = 0;
		} else if (c == ']' || c == 'P' || c == 'X' || c == '^' || c == '_') {
			start_string(c);
		} else if (c < 0x30) {
			inter = c;
			state = ESC_MORE;
		} else if (c < 0x7f) esc_done(c);
		else state = GROUND;
		break;
	case ESC_MORE:
		if (c >= 0x30) {
			if (c < 0x7f) esc_done(c);
			state = GROUND;
		} else inter = 1;  /* longer than anything known: matches nothing */
		break;
	case CSI:
		if (c >= '0' && c <= '9') {
			if (inter) state = CSI_SKIP;
			if (full) break;
			if (!npar) npar = 1, par[0] = 0;
			par[npar - 1] = MIN(par[npar - 1] * 10 + c - '0', 65535);
		} else if (c == ';' || c == ':') {
			if (!npar) npar = 1, par[0] = 0;
			if (npar < 32) {
				if (c == ':') sub |= 1u << npar;
				par[npar++] = 0;
			} else full = 1;
		} else if (c >= '<' && c <= '?') {
			if (npar || priv) state = CSI_SKIP;
			priv = c;
		} else if (c < 0x30) {
			if (inter) state = CSI_SKIP;
			inter = c;
		} else if (c < 0x7f) csi_done(c);
		else if (c > 0x7f) state = GROUND;
		break;
	case CSI_SKIP:
		if (c >= 0x40 && c != 0x7f) state = GROUND;
		break;
	}
	return 1;
}

void vt_feed(const u8 *s, size_t n)
{
	const u8 *end = s + n;
	T.dirty = 1; /* the cursor may have moved */
	while (s < end) {
		if (state == GROUND && !uneed && *s >= 0x20 && *s < 0x7f
		    && !CUR.g[CUR.gl] && (T.mode & (M_WRAP | M_INSERT)) == M_WRAP) {
			const u8 *p = s;
			while (s < end && *s >= 0x20 && *s < 0x7f) s++;
			put_ascii(p, s - p);
		} else if (step(*s)) s++;
	}
}
