/* colors.c - the 256 colour palette and the theme. */
#include <string.h>
#include "mote.h"

u32 palette[256];
u32 col_fg, col_bg, col_cursor, col_cursor_text, col_sel_fg, col_sel_bg;

/* What the config file asked for; escape codes only change the copies above. */
static u32 theme[16], theme_fg, theme_bg, theme_cursor, theme_cursor_text;
static int extra_n;                     /* color16 to color255 */
static struct extra { u8 i; u32 v; } *extra;

static u32 standard(int i) /* the xterm colour cube and greys */
{
	if (i < 16) return theme[i];
	if (i >= 232) return (8 + (i - 232) * 10) * 0x10101u;
	i -= 16;
	int r = i / 36, g = i / 6 % 6, b = i % 6;
	return (u32)(r ? r * 40 + 55 : 0) << 16 | (g ? g * 40 + 55 : 0) << 8
	       | (b ? b * 40 + 55 : 0);
}

void colors_reset(int i)
{
	if (i < 0) for (int k = 0; k < 259; k++) colors_reset(k);
	else if (i < 256) {
		palette[i] = standard(i);
		for (int k = 0; k < extra_n; k++)
			if (extra[k].i == i) palette[i] = extra[k].v;
	}
	else if (i == 256) col_fg = theme_fg;
	else if (i == 257) col_bg = theme_bg;
	else if (i == 258) col_cursor = theme_cursor, col_cursor_text = theme_cursor_text;
}

static int hex(const char **s, int max, int *digits)
{
	int v = 0;
	for (*digits = 0; *digits < max; ++*digits, ++*s) {
		int c = **s;
		if (c >= '0' && c <= '9') v = v * 16 + c - '0';
		else if ((c | 32) >= 'a' && (c | 32) <= 'f') v = v * 16 + (c | 32) - 'a' + 10;
		else break;
	}
	return v;
}

/* Accepts #rrggbb, rgb:rr/gg/bb, both with 1 to 4 digits each, and the most
 * common names. */
int color_parse(const char *s, u32 *rgb)
{
	static const struct { char name[8]; u32 v; } names[] = {
		{ "black", 0 }, { "white", 0xffffff }, { "red", 0xff0000 }, { "green", 0x00ff00 },
		{ "blue", 0x0000ff }, { "yellow", 0xffff00 }, { "magenta", 0xff00ff },
		{ "cyan", 0x00ffff }, { "gray", 0xbebebe }, { "grey", 0xbebebe },
		{ "orange", 0xffa500 }, { "purple", 0xa020f0 }, { "brown", 0xa52a2a },
		{ "pink", 0xffc0cb },
	};
	static const int full[] = { 0, 15, 255, 4095, 65535 };
	int n, v, slash = !strncmp(s, "rgb:", 4), each = 4;
	u32 out = 0;
	for (int i = 0; i < LEN(names); i++)
		if (!strcasecmp(s, names[i].name)) return *rgb = names[i].v, 1;
	if (*s == '#') {
		n = strlen(++s);
		if (n % 3 || n > 12) return 0;
		each = n / 3;
	} else if (slash) s += 4;
	else return 0;
	for (int i = 0; i < 3; i++) {
		v = hex(&s, each, &n);
		if (!n || (!slash && n != each)) return 0;
		if (slash && i < 2 && *s++ != '/') return 0;
		out = out << 8 | (v * 255 + full[n] / 2) / full[n];
	}
	if (*s) return 0;
	*rgb = out;
	return 1;
}

/* [colors] in the config file */
int colors_set(const char *key, const char *val)
{
	static const char *const names[] = {
		"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white",
	};
	static const struct { const char *name; u32 *p; } other[] = {
		{ "foreground", &theme_fg }, { "background", &theme_bg },
		{ "cursor", &theme_cursor }, { "cursor_text", &theme_cursor_text },
		{ "selection_text", &col_sel_fg }, { "selection", &col_sel_bg },
	};
	const char *k = key;
	u32 v = 0;
	int bright = !strncmp(k, "bright_", 7) ? 8 : 0, ok = color_parse(val, &v);
	for (int i = 0; i < LEN(other); i++)
		if (!strcmp(k, other[i].name)) {
			if (!ok) return refuse(BAD_COLOR, key, val);
			*other[i].p = v;
			return 1;
		}
	if (bright) k += 7;
	for (int i = 0; i < 8; i++)
		if (!strcmp(k, names[i])) {
			if (!ok) return refuse(BAD_COLOR, key, val);
			theme[i + bright] = v;
			return 1;
		}
	if (!strncmp(key, "color", 5) && key[5] >= '0' && key[5] <= '9') {
		int i = 0;
		for (k = key + 5; *k >= '0' && *k <= '9' && i < 256; k++) i = i * 10 + *k - '0';
		if (*k || i > 255) return refuse("there is no \"%s\"; they go from color0 to color255", key);
		if (!ok) return refuse(BAD_COLOR, key, val);
		if (i < 16) theme[i] = v;
		else {
			int n = 0;
			while (n < extra_n && extra[n].i != i) n++;
			if (n == extra_n) extra = xrealloc(extra, ++extra_n * sizeof *extra);
			extra[n].i = i;
			extra[n].v = v;
		}
		return 1;
	}
	return -1; /* no such key */
}
