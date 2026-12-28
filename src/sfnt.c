/* sfnt.c - reads TrueType font files straight from the page cache. Every
 * access is bounds checked, so a damaged font cannot crash the terminal. */
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "mote.h"

static short s16(const struct sfnt *f, u32 o)
{
	return (short)rd16(f, o);
}

static void pick_cmap(struct sfnt *f, u32 cmap)
{
	int n = rd16(f, cmap + 2), best = 0;
	for (int i = 0; i < n; i++) {
		u32 e = cmap + 4 + i * 8, sub = cmap + rd32(f, e + 4);
		int plat = rd16(f, e), enc = rd16(f, e + 2), fmt = rd16(f, sub), score = 0;
		if (plat != 0 && plat != 3) continue;
		if (fmt == 12) score = 4;
		else if (fmt == 4) score = plat == 3 && enc == 0 ? 1 : 3;
		else if (fmt == 6) score = 2;
		if (score > best) {
			best = score;
			f->cmap = sub;
			f->cmapfmt = fmt;
		}
	}
}

int sfnt_unreadable;

int sfnt_open(struct sfnt *f, const char *path)
{
	int can_cff = 0;
	struct stat st;
	u32 base = 0, head = 0, hhea = 0, maxp = 0, cmap = 0, os2 = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	void *p = MAP_FAILED;
	memset(f, 0, sizeof *f);
	if (fd < 0) return 0;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 12 && st.st_size < 0x7fffffff)
		p = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (p == MAP_FAILED) return 0;
	madvise(p, st.st_size, MADV_RANDOM);
	f->d = p;
	f->len = st.st_size;

	if (rd32(f, 0) == 0x74746366) base = rd32(f, 12); /* ttcf: use the first */
	u32 kind = rd32(f, base);
	int n = rd16(f, base + 4);
	if (kind == 0x00010000 || kind == 0x74727565 || kind == 0x4f54544f)
		for (int i = 0; i < n; i++) {
			u32 e = base + 12 + i * 16, off = rd32(f, e + 8);
			switch (rd32(f, e)) {
			case 0x68656164: head = off; break;
			case 0x68686561: hhea = off; break;
			case 0x6d617870: maxp = off; break;
			case 0x636d6170: cmap = off; break;
			case 0x4f532f32: os2 = off; break;
			case 0x686d7478: f->hmtx = off; break;
			case 0x6c6f6361: f->loca = off; break;
			case 0x676c7966: f->glyf = off; break;
			case 0x43464620: f->cff = off; f->cfflen = rd32(f, e + 12); break;
			}
		}
	EACH_MODULE(m) if (m->outline) can_cff = 1;
	if (f->cff && !can_cff) {
		sfnt_unreadable = 1;
		f->cff = 0;
	}
	if (head && hhea && maxp && cmap && f->hmtx && ((f->loca && f->glyf) || f->cff)) {
		f->upem = rd16(f, head + 18);
		f->longloca = rd16(f, head + 50) != 0;
		f->ascent = s16(f, hhea + 4);
		f->descent = s16(f, hhea + 6);
		f->gap = s16(f, hhea + 8);
		f->nhm = rd16(f, hhea + 34);
		f->nglyph = rd16(f, maxp + 4);
		if (os2 && rd16(f, os2) >= 2) f->xheight = rd16(f, os2 + 86);
		pick_cmap(f, cmap);
	}
	if (f->upem < 16 || !f->nhm || !f->cmap) {
		munmap(p, st.st_size);
		memset(f, 0, sizeof *f);
		return 0;
	}
	return 1;
}

u32 sfnt_glyph(const struct sfnt *f, u32 cp)
{
	u32 t = f->cmap, g = 0;
	if (f->cmapfmt == 12) {
		u32 a = 0, b = rd32(f, t + 12);
		b = MIN(b, f->len / 12);
		while (a < b) {
			u32 m = (a + b) / 2, e = t + 16 + m * 12;
			if (cp < rd32(f, e)) b = m;
			else if (cp > rd32(f, e + 4)) a = m + 1;
			else {
				g = rd32(f, e + 8) + cp - rd32(f, e);
				break;
			}
		}
	} else if (f->cmapfmt == 4 && cp < 0xffff) {
		u32 n = rd16(f, t + 6) / 2, a = 0, b = n;
		while (a < b) { /* first segment that ends at or after cp */
			u32 m = (a + b) / 2;
			if (rd16(f, t + 14 + m * 2) < cp) a = m + 1;
			else b = m;
		}
		u32 start = rd16(f, t + 16 + n * 2 + a * 2);
		if (a < n && cp >= start) {
			u32 delta = rd16(f, t + 16 + n * 4 + a * 2);
			u32 at = t + 16 + n * 6 + a * 2, off = rd16(f, at);
			if (off) g = rd16(f, at + off + (cp - start) * 2);
			if (!off) g = (cp + delta) & 0xffff;
			else if (g) g = (g + delta) & 0xffff;
		}
	} else if (f->cmapfmt == 6) {
		u32 first = rd16(f, t + 6);
		if (cp >= first && cp - first < rd16(f, t + 8))
			g = rd16(f, t + 10 + (cp - first) * 2);
	}
	return g < f->nglyph ? g : 0;
}

int sfnt_advance(const struct sfnt *f, u32 g)
{
	return rd16(f, f->hmtx + MIN(g, f->nhm - 1u) * 4);
}

static int budget; /* points left; stops fonts built to waste time */

static int simple(const struct sfnt *f, u32 p, int contours, struct outline *o)
{
	int npts = contours ? rd16(f, p + 2 * (contours - 1)) + 1 : 0, i = 0;
	u32 fl = p + 2 * contours + 2, q, xs = 0, ys;
	fl += rd16(f, fl - 2);
	if ((budget -= npts + contours) < 0) return 0;
	for (q = fl; i < npts;) { /* find where the x and y lists start */
		int b = rd8(f, q++), rep = b & 8 ? rd8(f, q++) + 1 : 1;
		if (rep > npts - i) rep = npts - i;
		xs += (b & 2 ? 1 : b & 16 ? 0 : 2) * rep;
		i += rep;
	}
	if (q > f->len) return 0;
	ys = q + xs;
	xs = q;

	int x = 0, y = 0, rep = 0, b = 0;
	i = 0;
	for (int c = 0; c < contours; c++) {
		int end = rd16(f, p + 2 * c), first = 1, ctrl = 0, off0 = 0;
		float sx = 0, sy = 0, cx = 0, cy = 0, fx = 0, fy = 0;
		for (; i <= end && i < npts; i++) {
			if (rep) rep--;
			else {
				b = rd8(f, fl++);
				if (b & 8) rep = rd8(f, fl++);
			}
			if (b & 2) x += b & 16 ? (int)rd8(f, xs) : -(int)rd8(f, xs), xs++;
			else if (!(b & 16)) x += s16(f, xs), xs += 2;
			if (b & 4) y += b & 32 ? (int)rd8(f, ys) : -(int)rd8(f, ys), ys++;
			else if (!(b & 32)) y += s16(f, ys), ys += 2;
			int on = b & 1;
			if (first) {
				if (on) ol_move(o, sx = x, sy = y);
				else if (!off0) { /* starts on a curve; decide with the next */
					off0 = 1;
					fx = x;
					fy = y;
					continue;
				} else {
					ol_move(o, sx = (fx + x) / 2, sy = (fy + y) / 2);
					ctrl = 1;
					cx = x;
					cy = y;
				}
				first = 0;
			} else if (on) {
				if (ctrl) ol_quad(o, cx, cy, x, y);
				else ol_line(o, x, y);
				ctrl = 0;
			} else {
				if (ctrl) ol_quad(o, cx, cy, (cx + x) / 2, (cy + y) / 2);
				ctrl = 1;
				cx = x;
				cy = y;
			}
		}
		if (first) continue;
		if (off0) {
			if (ctrl) ol_quad(o, cx, cy, (cx + fx) / 2, (cy + fy) / 2);
			ol_quad(o, fx, fy, sx, sy);
		} else if (ctrl) ol_quad(o, cx, cy, sx, sy);
		ol_close(o);
	}
	return 1;
}

static int glyf(const struct sfnt *f, u32 g, struct outline *o, int depth)
{
	u32 p, end;
	int n, flags;
	if (g >= f->nglyph || depth > 5 || --budget < 0) return 0;
	if (f->longloca) {
		p = rd32(f, f->loca + g * 4);
		end = rd32(f, f->loca + g * 4 + 4);
	} else {
		p = rd16(f, f->loca + g * 2) * 2;
		end = rd16(f, f->loca + g * 2 + 2) * 2;
	}
	if (end <= p) return 1; /* no outline, like a space */
	if (p >= f->len - MIN(f->glyf, f->len)) return 0;
	p += f->glyf;
	n = s16(f, p);
	p += 10;
	if (n >= 0) return simple(f, p, n, o);
	do {
		float a = 1, b = 0, c = 0, d = 1, e = 0, h = 0, m[6];
		flags = rd16(f, p);
		u32 child = rd16(f, p + 2);
		p += 4;
		if (flags & 1) {
			if (flags & 2) e = s16(f, p), h = s16(f, p + 2);
			p += 4;
		} else {
			if (flags & 2) e = (signed char)rd8(f, p), h = (signed char)rd8(f, p + 1);
			p += 2;
		}
		if (flags & 8) a = d = s16(f, p) / 16384.f, p += 2;
		else if (flags & 64) {
			a = s16(f, p) / 16384.f;
			d = s16(f, p + 2) / 16384.f;
			p += 4;
		} else if (flags & 128) {
			a = s16(f, p) / 16384.f;
			b = s16(f, p + 2) / 16384.f;
			c = s16(f, p + 4) / 16384.f;
			d = s16(f, p + 6) / 16384.f;
			p += 8;
		}
		memcpy(m, o->m, sizeof m);
		o->m[0] = m[0] * a + m[2] * b;
		o->m[1] = m[1] * a + m[3] * b;
		o->m[2] = m[0] * c + m[2] * d;
		o->m[3] = m[1] * c + m[3] * d;
		o->m[4] = m[0] * e + m[2] * h + m[4];
		o->m[5] = m[1] * e + m[3] * h + m[5];
		glyf(f, child, o, depth + 1);
		memcpy(o->m, m, sizeof m);
	} while (flags & 32 && p < f->len);
	return 1;
}

int sfnt_outline(const struct sfnt *f, u32 g, struct outline *o)
{
	if (f->glyf && f->loca) {
		budget = 20000;
		return glyf(f, g, o, 0);
	}
	EACH_MODULE(m) if (m->outline && m->outline(f, g, o)) return 1;
	return 0;
}
