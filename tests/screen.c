/* screen.c - drives the terminal without a window, for the tests.
 *
 * Usage: screen COLSxROWS [step...]     The steps run in order:
 *   text:STRING      feed text; understands \e \n \r \t \a \\ and \xHH
 *   file:PATH        feed a file (in odd sized pieces)
 *   size:COLSxROWS   resize
 *   zoom:N           change the font size
 *   view:N           scroll back N lines (negative: forward)
 *   set:SEC.KEY=VAL  change a setting
 *   show             print the screen, one row per line, as seen by the user
 *   cells            print the screen with colours and attributes
 *   cursor           print the position of the cursor
 *   history          print how many lines the history holds
 *   replies          print what was sent back to the program
 *   key:NAME         press a key such as ctrl+shift+Left
 *   mouse:T,B,X,Y,M  mouse event: type p r m, button, cell, modifier bits
 *   copied           print the text last copied
 *   errors           print what is wrong with the config file
 *   borders          print how often the space around the text was painted
 *   pick:A,B,C,D,M   which of the four symbols of a key is meant; M is made of
 *                    s (Shift), c (Caps Lock), n (Num Lock) and g (AltGr)
 *   split:TEXT       print the words of a command
 *   ink:CP,ATTR,PT   draw a character at a font size; print how bright it gets
 *                    and whether it reaches the left, top, right, bottom edge */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../src/mote.h"

static char *copied[2];
static int paints, borders;

static void say(const char *s) { puts(s); }
static int yes(void) { return 1; }
static int nop(void) { return 0; }
static void nothing(void) { }
static void t_border(void) { borders++; }
static void t_map(int w, int h) { (void)w, (void)h; }
static void t_row(int y) { if (y < 0 || y >= T.rows) abort(); paints++; }
static void t_fill(int x, int y, int w, int h, u32 c)
{
	if (x < 0 || y < 0 || w < 0 || h < 0 || x + w > T.cols * cell_w || y + h > cell_h || c >> 24) {
		printf("bad fill %d %d %d %d\n", x, y, w, h);
		abort();
	}
}
static void t_glyphs(int x, u32 c, const u32 *ids, int n)
{
	int w;
	(void)c;
	for (int i = 0; i < n; i++) {
		font_glyph(ids[i], &w);
		x += w;
	}
	if (x > T.cols * cell_w) {
		printf("bad glyphs up to %d\n", x);
		abort();
	}
}
static void t_end(int x, int w) { if (x < 0 || x + w > T.cols * cell_w) abort(); }
static void t_title(const char *s) { printf("title: %s\n", s); }
static void t_copy(int c, char *s, size_t n)
{
	free(copied[c]);
	copied[c] = xmalloc(n + 1);
	memcpy(copied[c], s, n);
	copied[c][n] = 0;
	free(s);
}
static void t_paste(int c)
{
	const char *s = copied[c] ? copied[c] : "";
	on_paste(NULL, 0, 0);
	on_paste(s, strlen(s), 1);
	on_paste(NULL, 0, 2);
}

BACKEND(test) {
	.name = "test", .usable = yes, .open = nop, .map = t_map, .flush = nop, .events = nothing,
	.ready = yes, .row = t_row, .fill = t_fill, .glyphs = t_glyphs, .row_end = t_end,
	.border = t_border, .frame = nothing, .forget_glyphs = nothing, .title = t_title,
	.bell = nothing, .copy = t_copy, .paste = t_paste,
};

static size_t unescape(char *s)
{
	char *o = s, *start = s;
	for (; *s; s++) {
		if (*s != '\\') { *o++ = *s; continue; }
		switch (*++s) {
		case 'e': *o++ = 27; break;
		case 'n': *o++ = '\n'; break;
		case 'r': *o++ = '\r'; break;
		case 't': *o++ = '\t'; break;
		case 'a': *o++ = '\a'; break;
		case 'x': {
			char h[3] = { s[1], s[2], 0 };
			*o++ = strtol(h, NULL, 16);
			s += 2;
			break;
		}
		default: *o++ = *s;
		}
	}
	return o - start;
}

static void feed(const char *p, size_t n)
{
	/* Exact-size copies let the memory checker see reads past the end. */
	for (size_t i = 0, k = 1; i < n; i += k, k = k * 7 % 1021 + 1) {
		size_t m = MIN(k, n - i);
		u8 *copy = xmalloc(m);
		memcpy(copy, p + i, m);
		vt_feed(copy, m);
		free(copy);
	}
}

static void show(int detail)
{
	char s[8];
	for (int y = 0; y < T.rows; y++) {
		const struct cell *c = view_row(y);
		int n = row_used(c, T.cols), a = 0;
		u16 fg = 0, bg = 0;
		for (int x = 0; x < n; x++) {
			if (c[x].attr & SPACER) continue;
			int now = c[x].attr & STYLE_BITS;
			if (detail && (now != a || c[x].fg != fg || c[x].bg != bg)) {
				printf("{%x,", a = now);
				fg = c[x].fg;
				bg = c[x].bg;
				if (fg >= C_RGB) printf("#%06x,", color_get(fg, 0));
				else printf("%d,", fg - 1);
				if (bg >= C_RGB) printf("#%06x}", color_get(bg, 0));
				else printf("%d}", bg - 1);
			}
			const u32 *e = cluster_get(c[x].cp ? c[x].cp : ' ');
			for (int i = 0; i < 4 && e[i]; i++) fwrite(s, 1, utf8_put(s, e[i]), stdout);
		}
		puts(detail && c[T.cols - 1].attr & WRAP ? "\\" : "");
	}
}

static void press(char *s)
{
	struct key k = { 0 };
	for (char *p; (p = strchr(s + 1, '+')); s = p + 1) {
		if (!strncmp(s, "ctrl", 4)) k.mods |= CTRL;
		else if (!strncmp(s, "shift", 5)) k.mods |= SHIFT;
		else if (!strncmp(s, "alt", 3)) k.mods |= ALT;
	}
	k.sym = k.base = keysym_by_name(s, strlen(s));
	if (!k.sym) {
		printf("no key %s\n", s);
		exit(2);
	}
	on_key(&k);
}

static void quoted(const char *s, size_t n)
{
	for (; n--; s++)
		if (*s == 27) fputs("\\e", stdout);
		else if ((u8)*s < 0x20 || *s == 0x7f) printf("\\x%02x", (u8)*s);
		else putchar(*s);
	putchar('\n');
}

int main(int argc, char **argv)
{
	int p[2], w = 80, h = 24, drawn = 0;
	static char buf[1 << 16];
	if (argc < 2 || sscanf(argv[1], "%dx%d", &w, &h) != 2) return 2;
	EACH_MODULE(m) if (m->history) H = m->history;
	EACH_BACKEND(b) B = b;
	config_load(argc > 2 && !strncmp(argv[2], "config:", 7) ? argv[2] + 7 : "/dev/null");
	EACH_MODULE(m) if (m->init) m->init();
	colors_reset(-1);
	font_load();
	grid_resize(w, h);
	vt_reset();
	if (pipe2(p, O_CLOEXEC | O_NONBLOCK)) return 2;
	fcntl(p[1], F_SETPIPE_SZ, 1 << 20);
	pty_fd = p[1];
	for (int i = 2; i < argc; i++) {
		char *s = strdup(argv[i]), *v = strchr(s, ':');
		if (v) *v++ = 0;
		if (!strcmp(s, "text")) feed(v, unescape(v));
		else if (!strcmp(s, "file")) {
			FILE *f = fopen(v, "rb");
			size_t n;
			if (!f) return 2;
			while ((n = fread(buf, 1, sizeof buf, f))) feed(buf, n);
			fclose(f);
		} else if (!strcmp(s, "size") && sscanf(v, "%dx%d", &w, &h) == 2) grid_resize(w, h);
		else if (!strcmp(s, "zoom")) font_size = CLAMP(atoi(v), 4, 100), font_load();
		else if (!strcmp(s, "view")) scroll_view(atoi(v));
		else if (!strcmp(s, "set")) {
			char *dot = strchr(v, '.'), *eq = strchr(dot, '=');
			*dot = *eq = 0;
			if (config_set(v, dot + 1, eq + 1) != 1) printf("bad setting %s\n", argv[i]);
		} else if (!strcmp(s, "config")) {
		} else if (!strcmp(s, "errors")) {
			config_errors(say);
		} else if (!strcmp(s, "borders")) {
			printf("%d\n", borders);
			borders = 0;
		} else if (!strcmp(s, "split")) {
			char **words = split_words(v, NULL);
			for (int k = 0; words[k]; k++) printf("<%s>", words[k]);
			putchar('\n');
		} else if (!strcmp(s, "pick")) {
			struct levels l = { { 0 } };
			char m[8] = "", b[8];
			sscanf(v, "%x,%x,%x,%x,%7s", &l.s[0], &l.s[1], &l.s[2], &l.s[3], m);
			u32 sym = key_pick(&l, !!strchr(m, 's'), !!strchr(m, 'c'), !!strchr(m, 'n'), !!strchr(m, 'g'));
			u32 c = keysym_to_ucs(sym);
			if (c && (sym < 0xff00 || sym > 0xffff)) printf("%.*s\n", utf8_put(b, c), b);
			else printf("%x\n", sym);
		} else if (!strcmp(s, "ink")) {
			unsigned cp, attr;
			int gw, top = 0;
			char e[5] = "----";
			sscanf(v, "%u,%u,%f", &cp, &attr, &font_size);
			font_load();
			const u8 *g = font_glyph(GLYPH(cp, attr), &gw);
			for (int y = 0; g && y < cell_h; y++)
				for (int x = 0; x < gw; x++) {
					int k = g[y * gw + x];
					top = MAX(top, k);
					if (k < 80) continue;
					if (!x) e[0] = 'l';
					if (!y) e[1] = 't';
					if (x == gw - 1) e[2] = 'r';
					if (y == cell_h - 1) e[3] = 'b';
				}
			printf("%s %s\n", top > 150 ? "bright" : top > 40 ? "dim" : "dark", e);
		} else if (!strcmp(s, "show")) show(0);
		else if (!strcmp(s, "cells")) show(1);
		else if (!strcmp(s, "cursor")) printf("%d,%d%s\n", T.cur.x, T.cur.y, T.cur.pending ? "+" : "");
		else if (!strcmp(s, "history")) printf("%d\n", H ? H->count() : 0);
		else if (!strcmp(s, "replies")) {
			ssize_t n = read(p[0], buf, sizeof buf);
			quoted(buf, MAX(n, 0));
		} else if (!strcmp(s, "key")) press(v);
		else if (!strcmp(s, "mouse")) {
			char t;
			int b, x, y, m;
			static u32 now = 1000;
			if (sscanf(v, "%c,%d,%d,%d,%d", &t, &b, &x, &y, &m) != 5) return 2;
			struct mouse e = { .type = t == 'p' ? PRESS : t == 'r' ? RELEASE : MOVE, .button = b,
				.held = t == 'm' ? b : 0, .px = x * cell_w + 1, .py = y * cell_h + 1,
				.mods = m, .time = now += 10 };
			on_mouse(&e);
		} else if (!strcmp(s, "copied")) puts(copied[0] ? copied[0] : "(nothing)");
		else if (!strcmp(s, "clipboard")) puts(copied[1] ? copied[1] : "(nothing)");
		else {
			printf("unknown step %s\n", argv[i]);
			return 2;
		}
		if (T.watch_hit) {
			T.watch_hit = 0;
			EACH_MODULE(m) if (m->changed) m->changed();
		}
		if (T.dirty) render(), drawn++;
		free(s);
		fflush(stdout);
	}
	return 0;
}
