/* links.c - hold Ctrl to underline the link under the mouse, click to open. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../mote.h"

static char *opener, *prefixes;
static u32 lo_line, hi_line;           /* the underlined link */
static int lo_col, hi_col, shown;
static struct mouse last;
static int away = 1;                   /* the mouse is not over the window */
static int swallow;                    /* the release after a click on a link */

#define MAX_ROWS 32                    /* longest wrapped line looked at */

static int url_char(u32 c)
{
	return c > ' ' && c != 0x7f && c != 0xa0 && !(c < 0x80 && strchr("<>\"{}|\\^`", c))
	       && !(c >= 0x2000 && c < 0x2070) && !(c >= 0x2500 && c < 0x2600)
	       && !(c >= 0x3000 && c < 0x3020) && c < CLUSTER;
}

/* Does a link prefix from the config start here? Returns its length. */
static int prefix(const u32 *t, int n)
{
	for (const char *p = prefixes; p && *p;) {
		int k = strcspn(p, " ,"), i = 0;
		while (i < k && i < n && (t[i] | (t[i] >= 'A' && t[i] <= 'Z' ? 32 : 0)) == (u8)p[i]) i++;
		if (k && i == k && n > k && url_char(t[k])) return k;
		p += k;
		p += strspn(p, " ,");
	}
	return 0;
}

static int link_end(const u32 *t, int a, int n)
{
	int b = a, round = 0, square = 0;
	for (; b < n && url_char(t[b]); b++) {
		if (t[b] == '(') round++;
		else if (t[b] == '[') square++;
		else if (t[b] == ')' && --round < 0) break;
		else if (t[b] == ']' && --square < 0) break;
	}
	while (b > a && t[b - 1] < 0x80 && strchr(".,;:!?'*", t[b - 1])) b--;
	return b;
}

/* Finds the link under the mouse. Returns its text, or NULL. */
static char *find(const struct mouse *m)
{
	u32 line = T.base - T.view + m->y, top = line;
	int wraps, n = 0, at, rows = 0;
	const struct cell *c;
	u32 *t;
	char *s = NULL;

	while (line - top < MAX_ROWS / 2 && line_at(top - 1, &wraps) && wraps) top--;
	t = xmalloc(MAX_ROWS * T.cols * sizeof *t);
	do {
		if (!(c = line_at(top + rows, &wraps))) break;
		for (int x = 0; x < T.cols; x++) /* second halves become spaces' opposite */
			t[n++] = c[x].attr & SPACER ? 0xffff : c[x].cp;
	} while (wraps && ++rows < MAX_ROWS);

	at = (line - top) * T.cols + m->x;
	for (int a = 0; a <= at && a < n; a++) {
		int k = prefix(t + a, n - a), b;
		if (!k || (a && ((t[a - 1] | 32) >= 'a' && (t[a - 1] | 32) <= 'z'))) continue;
		b = link_end(t, a, n);
		if (b <= a + k) continue;
		if (at < b) {
			size_t len = 0;
			int bare = t[a + k - 1] != ':' && t[a + k - 1] != '/';
			s = xmalloc((b - a) * 4 + 16);
			if (bare) {
				strcpy(s, "http://");
				len = 7;
			}
			for (int i = a; i < b; i++)
				if (t[i] != 0xffff) len += utf8_put(s + len, t[i]);
			s[len] = 0;
			lo_line = top + a / T.cols;
			lo_col = a % T.cols;
			hi_line = top + (b - 1) / T.cols;
			hi_col = (b - 1) % T.cols + 1;
			break;
		}
		a = b - 1;
	}
	free(t);
	return s;
}

static void show(int on)
{
	if (on || shown) damage_all();
	shown = on;
}

static void hover(void)
{
	char *s = last.mods & CTRL && !away ? find(&last) : NULL;
	show(!!s);
	free(s);
}

static int mouse(struct mouse *m)
{
	if (m->type == LEAVE) {
		away = 1;
		show(0);
		return 0;
	}
	away = 0;
	if (m->type == RELEASE && m->button == 1 && swallow) return swallow = 0, 1;
	int moved = m->x != last.x || m->y != last.y || m->mods != last.mods;
	last = *m;
	if (m->type == MOVE && !m->held && moved && (shown || m->mods & CTRL)) hover();
	if (m->type == PRESS && m->button == 1 && (m->mods & ~SHIFT) == CTRL && opener) {
		char *s = find(m), **argv, msg[128];
		int err;
		if (!s) return 0;
		argv = split_words(opener, s);
		if ((err = spawn(argv, 0))) {
			snprintf(msg, sizeof msg, "mote: cannot run %s: %s", argv[0], strerror(err));
			char *t = clean_text(msg, strlen(msg));
			B->title(t);
			free(t);
		}
		for (int i = 0; argv[i]; i++) free(argv[i]);
		free(argv);
		free(s);
		return swallow = 1;
	}
	return 0;
}

static void mods(u8 now)
{
	last.mods = now;
	if (shown || now & CTRL) hover();
}

static void paint(int y, struct cell *c, int cols)
{
	u32 l = T.base - T.view + y;
	if (!shown || l - lo_line > hi_line - lo_line) return;
	int a = l == lo_line ? lo_col : 0, b = l == hi_line ? hi_col : cols;
	for (; a < b && a < cols; a++) c[a].attr |= UNDER;
}

static void reset(void)
{
	shown = 0;
}

static const struct option options[] = {
	{ "links", "open_with", T_STR, &opener },
	{ "links", "starts_with", T_STR, &prefixes },
	{ 0 }
};

MODULE(links) {
	.name = "links",
	.options = options,
	.mouse = mouse,
	.mods = mods,
	.paint = paint,
	.reset = reset,
};
