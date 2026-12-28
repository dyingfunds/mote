/* cff.c - glyphs of OpenType fonts with PostScript outlines (most .otf files
 * and the Noto CJK fonts). */
#include <string.h>
#include "../mote.h"

struct index { u32 count, offs, data; int size; };

static u32 num(const struct sfnt *f, u32 o, int size)
{
	u32 v = 0;
	while (size--) v = v << 8 | rd8(f, o++);
	return v;
}

/* Reads an INDEX and returns the offset right after it. */
static u32 read_index(const struct sfnt *f, u32 o, struct index *x)
{
	x->count = rd16(f, o);
	x->size = rd8(f, o + 2);
	x->offs = o + 3;
	x->data = x->offs + (x->count + 1) * x->size - 1;
	if (!x->count) return o + 2;
	if (x->size < 1 || x->size > 4) {
		x->count = 0;
		return f->len;
	}
	return x->data + num(f, x->offs + x->count * x->size, x->size);
}

static int item(const struct sfnt *f, const struct index *x, u32 i, u32 *a, u32 *b)
{
	if (i >= x->count) return 0;
	*a = x->data + num(f, x->offs + i * x->size, x->size);
	*b = x->data + num(f, x->offs + (i + 1) * x->size, x->size);
	return *a <= *b && *b <= f->len;
}

/* Looks up an operator in a DICT. Returns how many numbers it had. */
static int dict(const struct sfnt *f, u32 a, u32 b, int want, int *v, int max)
{
	int n = 0, st[48];
	b = MIN(b, f->len);
	while (a < b) {
		int c = rd8(f, a++);
		if (c <= 21) {
			if (c == 12) c = 1200 + rd8(f, a++);
			if (c == want) {
				for (int i = 0; i < MIN(n, max); i++) v[i] = st[i];
				return n;
			}
			n = 0;
			continue;
		}
		int x = 0;
		if (c == 28) x = (short)rd16(f, a), a += 2;
		else if (c == 29) x = (int)rd32(f, a), a += 4;
		else if (c == 30) while (a < b && (rd8(f, a++) & 15) != 15) ; /* real */
		else if (c >= 32 && c <= 246) x = c - 139;
		else if (c >= 247 && c <= 250) x = (c - 247) * 256 + rd8(f, a++) + 108;
		else if (c >= 251 && c <= 254) x = -(c - 251) * 256 - (int)rd8(f, a++) - 108;
		if (n < LEN(st)) st[n++] = x;
	}
	return 0;
}

struct run {
	const struct sfnt *f;
	struct outline *o;
	struct index global, local;
	float st[48], x, y;
	int n, hints, width_done, open, steps;
};

static void rel_line(struct run *r, float dx, float dy)
{
	r->x += dx;
	r->y += dy;
	if (r->open) ol_line(r->o, r->x, r->y);
}

static void rel_curve(struct run *r, float a, float b, float c, float d, float e, float g)
{
	float x1 = r->x + a, y1 = r->y + b, x2 = x1 + c, y2 = y1 + d;
	r->x = x2 + e;
	r->y = y2 + g;
	if (r->open) ol_cubic(r->o, x1, y1, x2, y2, r->x, r->y);
}

static void move(struct run *r, float dx, float dy)
{
	r->x += dx;
	r->y += dy;
	ol_move(r->o, r->x, r->y);
	r->open = 1;
}

/* Runs a Type 2 charstring. Returns 0 on error and 2 at endchar. */
static int run(struct run *r, u32 p, u32 end, int depth)
{
	const struct sfnt *f = r->f;
	float *s = r->st;
	if (depth > 10) return 0;
	while (p < end) {
		int c = rd8(f, p++), i = 0, n = r->n;
		if (++r->steps > 100000) return 0;
		if (c >= 32 || c == 28) {
			float v;
			if (c == 28) v = (short)rd16(f, p), p += 2;
			else if (c <= 246) v = c - 139;
			else if (c <= 250) v = (c - 247) * 256 + (int)rd8(f, p++) + 108;
			else if (c <= 254) v = -(c - 251) * 256 - (int)rd8(f, p++) - 108;
			else v = (int)rd32(f, p) / 65536.f, p += 4;
			if (r->n == LEN(r->st)) return 0;
			s[r->n++] = v;
			continue;
		}
		switch (c) {
		case 1: case 3: case 18: case 23: /* hints: only count them */
			r->hints += n / 2;
			r->width_done = 1;
			break;
		case 19: case 20:
			r->hints += n / 2;
			r->width_done = 1;
			p += (r->hints + 7) / 8;
			break;
		case 21: /* rmoveto; a first number too many is the width */
			i = !r->width_done && n > 2;
			if (n >= i + 2) move(r, s[i], s[i + 1]);
			r->width_done = 1;
			break;
		case 22: case 4:
			i = !r->width_done && n > 1;
			if (n > i) move(r, c == 22 ? s[i] : 0, c == 22 ? 0 : s[i]);
			r->width_done = 1;
			break;
		case 5:
			for (; i + 1 < n; i += 2) rel_line(r, s[i], s[i + 1]);
			break;
		case 6: case 7:
			for (int h = c == 6; i < n; i++, h = !h)
				rel_line(r, h ? s[i] : 0, h ? 0 : s[i]);
			break;
		case 8: case 24:
			for (; i + 5 < n; i += 6)
				rel_curve(r, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
			if (c == 24 && i + 1 < n) rel_line(r, s[i], s[i + 1]);
			break;
		case 25:
			for (; i + 7 < n; i += 2) rel_line(r, s[i], s[i + 1]);
			if (i + 5 < n)
				rel_curve(r, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
			break;
		case 26: case 27: {
			float first = 0;
			if (n & 1) first = s[i++];
			for (; i + 3 < n; i += 4, first = 0)
				if (c == 26) rel_curve(r, first, s[i], s[i + 1], s[i + 2], 0, s[i + 3]);
				else rel_curve(r, s[i], first, s[i + 1], s[i + 2], s[i + 3], 0);
			break;
		}
		case 30: case 31:
			for (int h = c == 31; i + 3 < n; i += 4, h = !h) {
				float extra = n - i == 5 ? s[i + 4] : 0;
				if (h) rel_curve(r, s[i], 0, s[i + 1], s[i + 2], extra, s[i + 3]);
				else rel_curve(r, 0, s[i], s[i + 1], s[i + 2], s[i + 3], extra);
			}
			break;
		case 10: case 29: {
			const struct index *x = c == 10 ? &r->local : &r->global;
			int bias = x->count < 1240 ? 107 : x->count < 33900 ? 1131 : 32768, res;
			u32 a, b;
			if (!n || !item(f, x, (int)s[--r->n] + bias, &a, &b)) return 0;
			if ((res = run(r, a, b, depth + 1)) != 1) return res;
			continue; /* the stack stays */
		}
		case 11: return 1;
		case 14: return 2;
		case 12:
			c = rd8(f, p++);
			if (c == 35 && n >= 12) {
				rel_curve(r, s[0], s[1], s[2], s[3], s[4], s[5]);
				rel_curve(r, s[6], s[7], s[8], s[9], s[10], s[11]);
			} else if (c == 34 && n >= 7) {
				rel_curve(r, s[0], 0, s[1], s[2], s[3], 0);
				rel_curve(r, s[4], 0, s[5], -s[2], s[6], 0);
			} else if (c == 36 && n >= 9) {
				rel_curve(r, s[0], s[1], s[2], s[3], s[4], 0);
				rel_curve(r, s[5], 0, s[6], s[7], s[8], -(s[1] + s[3] + s[7]));
			} else if (c == 37 && n >= 11) {
				float dx = s[0] + s[2] + s[4] + s[6] + s[8];
				float dy = s[1] + s[3] + s[5] + s[7] + s[9];
				int flat = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy);
				rel_curve(r, s[0], s[1], s[2], s[3], s[4], s[5]);
				rel_curve(r, s[6], s[7], s[8], s[9], flat ? s[10] : -dx, flat ? -dy : s[10]);
			}
			break;
		}
		r->n = 0;
	}
	return 1;
}

/* Fonts with many scripts split their private data; find the part for g. */
static int font_dict_of(const struct sfnt *f, u32 o, u32 g)
{
	int kind = rd8(f, o);
	if (kind == 0) return rd8(f, o + 1 + g);
	if (kind != 3) return 0;
	u32 a = 0, b = rd16(f, o + 1);
	while (b - a > 1 && b > a) { /* last range that starts at or before g */
		u32 m = (a + b) / 2;
		if (rd16(f, o + 3 + m * 3) <= g) a = m;
		else b = m;
	}
	return rd8(f, o + 5 + a * 3);
}

static int outline(const struct sfnt *f, u32 g, struct outline *o)
{
	struct index names, tops, strings, chars, fonts;
	struct run r = { .f = f, .o = o };
	u32 base = f->cff, p, a, b;
	int v[6], priv[2] = { 0 };
	if (!base) return 0;
	p = read_index(f, base + rd8(f, base + 2), &names);
	p = read_index(f, p, &tops);
	p = read_index(f, p, &strings);
	read_index(f, p, &r.global);
	if (!item(f, &tops, 0, &a, &b)) return 0;
	if (!dict(f, a, b, 17, v, 1)) return 0;
	read_index(f, base + v[0], &chars);
	if (dict(f, a, b, 1236, v, 1)) { /* one of several private parts */
		u32 fa, fb;
		read_index(f, base + v[0], &fonts);
		if (dict(f, a, b, 1237, v, 1)
		    && item(f, &fonts, font_dict_of(f, base + v[0], g), &fa, &fb))
			dict(f, fa, fb, 18, priv, 2);
	} else {
		dict(f, a, b, 18, priv, 2);
	}
	if (priv[0] > 0 && dict(f, base + priv[1], base + priv[1] + priv[0], 19, v, 1))
		read_index(f, base + priv[1] + v[0], &r.local);
	if (!item(f, &chars, g, &a, &b)) return 0;
	run(&r, a, b, 0);
	ol_close(o);
	return 1;
}

MODULE(cff) {
	.name = "cff",
	.outline = outline,
};
