/* font.c - finds font files, measures the cell and draws glyphs into it. */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include "mote.h"

char *font_names[4];               /* regular, bold, italic, both */
char *font_fallback;               /* comma separated */
float font_size = 12, font_dpi = 96, font_line_height = 1, font_spacing;
int font_crisp;

int cell_w, cell_h, cell_base, font_line, font_strike;

enum { BOLD_FACE = 1, ITALIC_FACE = 2 };

struct face { struct sfnt f; char tried; };
static struct face style[4], *more;
static int nmore;
static float px, squash;           /* pixels per em; vertical adjustment */
static float xh;                   /* height of small letters */
static u8 *map;
static char touched;

/* ----------------------------------------------------------- finding files */

static const char *ending(const char *file) /* the .ttf, or the end */
{
	const char *dot = strrchr(file, '.');
	return dot && (!strcasecmp(dot, ".ttf") || !strcasecmp(dot, ".otf") || !strcasecmp(dot, ".ttc"))
	       ? dot : file + strlen(file);
}

/* "JetBrains Mono" matches JetBrainsMono-Regular.ttf and JetBrainsMono[wght].ttf. */
static int same_name(const char *want, const char *file)
{
	static const char *const plain[] = { "regular", "r", "vf", "variable", "book", "roman" };
	const char *stop = ending(want), *dot = ending(file);
	if (!*dot) return 0;
	for (;; want++, file++) {
		while (*want == ' ' || *want == '-' || *want == '_') want++;
		while (file < dot && (*file == ' ' || *file == '-' || *file == '_')) file++;
		if (want >= stop) break;
		if (file == dot || (*want | 32) != (*file | 32)) return 0;
	}
	if (file == dot || *file == '[') return 1;
	for (int i = 0; i < LEN(plain); i++)
		if (dot - file == (int)strlen(plain[i]) && !strncasecmp(file, plain[i], dot - file))
			return 1;
	return 0;
}

static int walk(char *path, size_t cap, const char *name, int depth)
{
	size_t n = strlen(path);
	DIR *d = depth < 6 ? opendir(path) : NULL;
	struct dirent *e;
	struct stat st;
	int found = 0;
	while (d && !found && (e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		if ((size_t)snprintf(path + n, cap - n, "/%s", e->d_name) >= cap - n) continue;
		if (same_name(name, e->d_name)) {
			found = 1;
			break;
		}
		int dir = e->d_type == DT_DIR;
		if (e->d_type == DT_LNK || e->d_type == DT_UNKNOWN)
			dir = !stat(path, &st) && S_ISDIR(st.st_mode);
		if (dir) found = walk(path, cap, name, depth + 1);
	}
	if (d) closedir(d);
	if (!found) path[n] = 0;
	return found;
}

static int open_named(struct sfnt *f, const char *name)
{
	static const char *const dirs[] = {
		"~/.local/share/fonts", "~/.fonts", "/usr/share/fonts", "/usr/local/share/fonts",
	};
	const char *home = getenv("HOME");
	char path[1024];
	if (strchr(name, '/')) {
		if (*name != '~') return sfnt_open(f, name);
		snprintf(path, sizeof path, "%s%s", home ? home : "", name + 1);
		return sfnt_open(f, path);
	}
	for (int i = 0; i < LEN(dirs); i++) {
		const char *d = dirs[i];
		snprintf(path, sizeof path, "%s%s", *d == '~' && home ? home : "", d + (*d == '~'));
		if (walk(path, sizeof path, name, 0) && sfnt_open(f, path)) return 1;
	}
	return 0;
}

/* Bold and italic files usually only differ in the end of their name. */
static int open_variant(struct sfnt *f, const char *name, int which)
{
	static const char *const ends[4][5] = {
		{ 0 }, { "-Bold", "Bold", "b", "-B", "" },
		{ "-Italic", "-Oblique", "Oblique", "i", "-RI" },
		{ "-BoldItalic", "-BoldOblique", "BoldOblique", "z", "-BI" },
	};
	const char *dot = ending(name);
	int n = dot - name;
	char path[1024];
	if (n > 5 && !strncasecmp(name + n - 4, "bold", 4)) { /* bold to begin with */
		if (which == 1) return open_named(f, name);
		which = 3;
		n -= 4;
	} else if (n > 7 && !strncasecmp(name + n - 7, "regular", 7)) n -= 7;
	else if (n > 2 && !strncasecmp(name + n - 2, "-r", 2)) n -= 1;
	while (n > 1 && (name[n - 1] == '-' || name[n - 1] == ' ' || name[n - 1] == '_')) n--;
	for (int i = 0; i < 5 && *ends[which][i]; i++) {
		snprintf(path, sizeof path, "%.*s%s%s", n, name, ends[which][i], dot);
		if (open_named(f, path)) return 1;
	}
	return 0;
}

static struct sfnt *styled(int which)
{
	struct face *f = &style[which];
	if (!f->tried) {
		f->tried = 1;
		if (font_names[which]) open_named(&f->f, font_names[which]);
		else if (which && font_names[0]) open_variant(&f->f, font_names[0], which);
	}
	return f->f.d ? &f->f : NULL;
}

/* The nth entry of the fallback list, or NULL past its end. */
static struct sfnt *fallback(int n, int *end)
{
	const char *s = font_fallback, *e;
	char name[512];
	for (int i = 0; s && i < n; i++) if ((s = strchr(s, ','))) s++;
	*end = !s;
	if (!s) return NULL;
	if (n >= nmore) {
		more = xrealloc(more, (n + 1) * sizeof *more);
		memset(more + nmore, 0, (n + 1 - nmore) * sizeof *more);
		nmore = n + 1;
	}
	if (!more[n].tried) {
		more[n].tried = 1;
		while (*s == ' ') s++;
		e = strchr(s, ',');
		if (!e) e = s + strlen(s);
		while (e > s && e[-1] == ' ') e--;
		snprintf(name, sizeof name, "%.*s", (int)(e - s), s);
		if (*name) open_named(&more[n].f, name);
	}
	return more[n].f.d ? &more[n].f : NULL;
}

/* "file" may be a list. Keeps the first one that is there. */
static int open_first(void)
{
	char *s = font_names[0], *comma, name[512];
	while (s && (comma = strchr(s, ','))) {
		while (*s == ' ') s++;
		int n = comma - s;
		while (n > 0 && s[n - 1] == ' ') n--;
		snprintf(name, sizeof name, "%.*s", n, s);
		if (*name && open_named(&style[0].f, name)) {
			style[0].tried = 1;
			free(font_names[0]);
			font_names[0] = xstrdup(name);
			return 1;
		}
		s = comma + 1;
	}
	if (s && s != font_names[0]) {
		s = xstrdup(s + strspn(s, " "));
		free(font_names[0]);
		font_names[0] = s;
	}
	return !!styled(0);
}

static void open_regular(void)
{
	static const char *const usual[] = {
		"DejaVuSansMono", "LiberationMono", "NotoSansMono", "NotoMono", "UbuntuMono",
		"UbuntuMono-R", "Hack", "FiraMono", "FiraCode", "JetBrainsMono", "SourceCodePro",
		"CascadiaMono", "RobotoMono", "FreeMono", "AdwaitaMono", "Cousine", "Inconsolata",
	};
	if (style[0].f.d || open_first()) return;
	const char *want = font_names[0];
	int any = !want || !strcasecmp(want, "monospace") || !strcmp(want, usual[0]), cff;
	cff = sfnt_unreadable;
	for (int i = 0; i < LEN(usual); i++)
		if (open_named(&style[0].f, usual[i])) {
			if (cff && !any)
				problem("the font \"%s\" needs the cff module, which is switched off in "
					"modules.mk; using %s", want, usual[i]);
			else if (!any)
				problem("cannot find the font \"%s\"; using %s", want, usual[i]);
			free(font_names[0]);
			font_names[0] = xstrdup(usual[i]);
			return;
		}
	die("no usable font found. Set \"file\" under [font] in %s to a .ttf or .otf file",
	    config_path());
}

/* Says which of the fonts that were asked for are missing. */
void font_check(void)
{
	static const char *const names[] = { "", "bold", "italic", "bold_italic" };
	open_regular();
	for (int i = 1; i < 4; i++)
		if (font_names[i] && !style[i].tried && !styled(i))
			problem("cannot find the font \"%s\" for \"%s\"; making it from the normal one",
				font_names[i], names[i]);
}

/* ----------------------------------------------------------------- metrics */

void font_load(void)
{
	font_check();
	const struct sfnt *f = &style[0].f;
	float scale, up, down;
	int extra, spare;
	px = CLAMP(font_size * font_dpi / 72, 4, 160);
	scale = px / f->upem;
	squash = 1;
	if (font_crisp && f->xheight) {
		/* Make small letters a whole number of pixels tall, so that
		 * their tops are sharp. */
		float x = f->xheight * scale;
		if (x >= 3) squash = roundf(x) / x;
	}
	xh = f->xheight ? f->xheight * scale * squash : px * 0.52f;
	cell_w = roundf(sfnt_advance(f, sfnt_glyph(f, '0')) * scale + font_spacing * font_dpi / 96);
	cell_w = CLAMP(cell_w, 1, 250);

	/* Whole pixels above and below the baseline, so that nothing is lost. */
	up = ceilf((f->ascent + f->gap / 2.f) * scale * squash - 0.2f);
	down = ceilf((f->gap / 2.f - f->descent) * scale * squash - 0.2f);
	cell_h = roundf((up + down) * font_line_height);
	cell_h = CLAMP(cell_h, 1, 500);
	extra = cell_h - (int)(up + down);
	cell_base = up;
	if (extra > 0) cell_base += extra / 2;
	else if (extra < 0) { /* first take what is above the capitals */
		spare = MAX((int)(up - px * 0.75f), 0);
		spare = MIN(spare, -extra);
		cell_base -= spare + (-extra - spare) / 2;
	}
	cell_base = CLAMP(cell_base, 1, cell_h);
	font_line = CLAMP((int)roundf(px / 14), 1, MAX(MIN(cell_w, cell_h) / 2, 1));
	font_strike = CLAMP((int)roundf(cell_base - (xh + font_line) / 2), 0, cell_h - font_line);
	free(map);
	map = xmalloc((size_t)cell_w * 2 * cell_h);
}

/* Fonts are read through the page cache. Once the glyphs are drawn the pages
 * need not count against us; they come back by themselves when needed. */
void font_idle(void)
{
	if (!touched) return;
	touched = 0;
	for (int i = 0; i < 4 + nmore; i++) {
		struct sfnt *f = i < 4 ? &style[i].f : &more[i - 4].f;
		if (f->d) madvise((void *)f->d, f->len, MADV_DONTNEED);
	}
}

/* ----------------------------------------------------------------- drawing */

static float drawn[4];             /* where the letter is that marks go on */

/* Stretches and moves an outline and its box, in pixels. */
static void adjust(struct outline *o, float *b, float kx, float dx, float ky, float dy)
{
	o->m[0] *= kx;
	o->m[2] *= kx;
	o->m[4] = o->m[4] * kx + dx;
	o->m[3] *= ky;
	o->m[5] = o->m[5] * ky + dy;
	for (int i = 0; i < 4; i++) b[i] = i & 1 ? b[i] * ky + dy : b[i] * kx + dx;
}

/* What sticks out of the cell would be cut off, mostly the corners of slanted
 * letters. So move it inside, and if it is still too large squeeze it a bit. */
static void fit_in(struct outline *o, float *b, int w, int same_shape)
{
	float k = 1, wide = b[2] - b[0], up = cell_base, down = cell_h - cell_base;
	if (wide > w + 0.3f) k = w / wide;
	if (same_shape) adjust(o, b, k, 0, k, cell_base * (1 - k));
	else if (k < 1) adjust(o, b, k, 0, 1, 0);
	if (b[0] < -0.3f) adjust(o, b, 1, -b[0], 1, 0);
	else if (b[2] > w + 0.3f) adjust(o, b, 1, w - b[2], 1, 0);
	k = 1;
	if (b[1] < -0.3f) k = up / (up - b[1]);
	if (b[3] > cell_h + 0.3f && down > 0) k = MIN(k, down / (b[3] - up));
	if (k == 1) return;
	k = MAX(k, 0.6f);
	adjust(o, b, same_shape ? k : 1, same_shape ? (b[0] + b[2]) / 2 * (1 - k) : 0, k, up * (1 - k));
}

/* Accents: centred over (or under) the letter, and clear of it. */
static void place_mark(struct outline *o, float *b, u32 cp, int w, float adv, float lean)
{
	float dx, dy = 0, small = cell_base - xh, mid = (b[1] + b[3]) / 2;
	int known = (cp >= 0x300 && cp < 0x370) || (cp >= 0x1ab0 && cp < 0x1b00)
		    || (cp >= 0x1dc0 && cp < 0x1e00) || (cp >= 0x20d0 && cp < 0x2100)
		    || (cp >= 0xfe20 && cp < 0xfe30);
	if (!known) { /* other scripts know better where it belongs */
		dx = adv > 0 ? (w - adv) / 2 : b[2] < 0.15f * w ? w : b[0] < 0 ? w / 2.f : 0;
		adjust(o, b, 1, dx, 1, 0);
		return;
	}
	if (mid < cell_base - xh * 0.8f) {
		if (drawn[1] < small - 0.5f) dy = drawn[1] - small;
		dy = MAX(dy, -b[1]);
	} else if (mid > cell_base) {
		if (drawn[3] > cell_base + 1) dy = drawn[3] - cell_base;
		dy = MIN(dy, cell_h - b[3]);
	}
	dx = (drawn[0] + drawn[2] - b[0] - b[2]) / 2;
	dx += lean * ((drawn[1] + drawn[3]) / 2 - mid - dy);
	dx = MIN(dx, w - b[2]);
	dx = MAX(dx, -b[0]);
	adjust(o, b, 1, dx, 1, dy);
	drawn[1] = MIN(drawn[1], b[1]);
	drawn[3] = MAX(drawn[3], b[3]);
}

static void draw(const struct sfnt *f, u32 g, u32 cp, int w, int mark, int which, int made, int other)
{
	float s = px / f->upem, adv = sfnt_advance(f, g) * s, sy = other ? s : s * squash, b[4];
	int grow = made & 1 ? MAX((int)(px / 24 + 0.5f), 1) : 0, room = MAX(w - grow, 1);
	struct outline o = { 0 };
	if (other && adv > room) { /* a fallback font can be too wide for the cell */
		s *= room / adv;
		sy = s;
		adv = room;
	}
	o.m[0] = s;
	o.m[3] = -sy;
	o.m[5] = cell_base;
	if (!mark) o.m[4] = (room - adv) / 2;
	if (made & 2) { /* lean around the middle of small letters */
		o.m[2] = s * 0.2f;
		o.m[4] -= 0.1f * xh;
	}
	raster_measure(b);
	sfnt_outline(f, g, &o);
	ol_close(&o);
	raster_measure(NULL);
	if (b[0] > b[2]) return; /* a blank */
	if (mark) {
		place_mark(&o, b, cp, room, adv, which & 2 ? 0.2f : 0);
	} else {
		if (cp == '_' && font_crisp) { /* as sharp as other lines */
			float high = MAX(roundf(b[3] - b[1]), 1);
			float top = MIN(roundf(b[1]), cell_h - high), k = high / (b[3] - b[1]);
			if (b[3] - b[1] > 0.1f) adjust(&o, b, 1, 0, k, top - b[1] * k);
		}
		fit_in(&o, b, room, other);
		memcpy(drawn, b, sizeof drawn);
	}
	raster_begin(w, cell_h);
	sfnt_outline(f, g, &o);
	ol_close(&o);
	raster_end(map);
	for (; grow; grow--)
		for (int y = 0; y < cell_h; y++)
			for (int x = w - 1; x > 0; x--) {
				u8 *p = map + y * w + x;
				p[0] = MAX(p[0], p[-1]);
			}
}

static void draw_char(u32 cp, int which, int w, int mark)
{
	static const u8 without[] = { 0, ITALIC_FACE, BOLD_FACE, BOLD_FACE | ITALIC_FACE };
	struct sfnt *f;
	int end = 0;
	u32 g;
	/* The right style, or the nearest one made bolder or slanted. */
	for (int i = 0; i < 4; i++) {
		int have = which & ~without[i];
		if ((f = styled(have)) && (g = sfnt_glyph(f, cp))) {
			draw(f, g, cp, w, mark, which, which & ~have, 0);
			return;
		}
	}
	for (int i = 0; !end; i++)
		if ((f = fallback(i, &end)) && (g = sfnt_glyph(f, cp))) {
			draw(f, g, cp, w, mark, which, which, 1);
			return;
		}
	if (mark) return;
	/* No font has it: an empty box. */
	int x0 = w / 8 + 1, x1 = w - x0, y0 = MAX(cell_base - (int)(px * 0.7f), 0), y1 = cell_base;
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			if (x == x0 || x == x1 - 1 || y == y0 || y == y1 - 1) map[y * w + x] = 160;
}

static int invisible(u32 c)
{
	return (c >= 0x200b && c <= 0x200f) || (c >= 0x2060 && c <= 0x206f)
	       || (c >= 0xfe00 && c <= 0xfe0f) || (c >= 0xe0000 && c <= 0xe0fff) || c == 0xfeff;
}

const u8 *font_glyph(u32 id, int *w)
{
	u32 cp = id & 0x1fffff, c;
	const u32 *e = cluster_get(cp);
	u32 ch[4] = { e[0], 0, 0, 0 };
	int n = 1, which = id >> 21 & 3;
	*w = id & GLYPH_WIDE ? cell_w * 2 : cell_w;
	for (int i = 1; i < 4 && e[i]; i++) {
		if (invisible(e[i])) continue;
		if (n == 1 && (c = compose(ch[0], e[i])) && styled(0) && sfnt_glyph(styled(0), c)) ch[0] = c;
		else ch[n++] = e[i];
	}
	if (n == 1 && (ch[0] <= ' ' || ch[0] == 0xa0 || ch[0] == 0x3000 || invisible(ch[0])))
		return NULL;
	memset(map, 0, (size_t)*w * cell_h);
	if (n == 1)
		EACH_MODULE(m) if (m->glyph && m->glyph(ch[0], map, *w, cell_h)) return map;
	touched = 1;
	drawn[0] = 0, drawn[1] = cell_base - xh, drawn[2] = *w, drawn[3] = cell_base;
	if (ch[0] > ' ') draw_char(ch[0], which, *w, 0);
	for (int i = 1; i < n; i++) draw_char(ch[i], which, *w, 1);
	return map;
}
