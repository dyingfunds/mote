/* raster.c - fills outlines with exact area coverage (smooth edges).
 *
 * Every edge adds the area to its right to an accumulation buffer; summing a
 * row then gives the coverage of each pixel. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "mote.h"

static float *acc;
static int W, H_, stride;
static float *box;                 /* set while only measuring */

void raster_begin(int w, int h)
{
	W = w;
	H_ = h;
	stride = w + 2;
	acc = xcalloc((size_t)stride * h, sizeof *acc);
}

/* Until this is called with NULL, outlines are not drawn; b collects the left,
 * top, right and bottom of what they would cover. */
void raster_measure(float *b)
{
	box = b;
	if (b) b[0] = b[1] = 1e9f, b[2] = b[3] = -1e9f;
}

void raster_end(u8 *px)
{
	for (int y = 0; y < H_; y++) {
		float sum = 0;
		for (int x = 0; x < W; x++, px++) {
			sum += acc[y * stride + x];
			float v = fabsf(sum);
			int a = *px + (int)(MIN(v, 1.0f) * 255 + 0.5f);
			*px = MIN(a, 255);
		}
	}
	free(acc);
	acc = NULL;
}

static void edge(float x0, float y0, float x1, float y1)
{
	float dir = 1;
	if (!(fabsf(x0) < 1e5f && fabsf(x1) < 1e5f && fabsf(y0) < 1e5f && fabsf(y1) < 1e5f))
		return;
	if (box) {
		box[0] = MIN(box[0], MIN(x0, x1));
		box[1] = MIN(box[1], MIN(y0, y1));
		box[2] = MAX(box[2], MAX(x0, x1));
		box[3] = MAX(box[3], MAX(y0, y1));
		return;
	}
	if (y0 == y1) return;
	if (y0 > y1) {
		float t = x0;
		x0 = x1;
		x1 = t;
		t = y0;
		y0 = y1;
		y1 = t;
		dir = -1;
	}
	if (y1 <= 0 || y0 >= H_) return;
	float slope = (x1 - x0) / (y1 - y0), x = x0;
	if (y0 < 0) {
		x -= y0 * slope;
		y0 = 0;
	}
	for (int y = (int)y0; y < H_ && y < y1; y++) {
		float *r = acc + (size_t)y * stride;
		float dy = MIN(y + 1.0f, y1) - MAX((float)y, y0);
		float next = x + slope * dy, d = dy * dir;
		float a = CLAMP(MIN(x, next), 0, (float)W), b = CLAMP(MAX(x, next), 0, (float)W);
		int ia = (int)a, ib = (int)ceilf(b);
		x = next;
		if (ib <= ia + 1) {
			float mid = 0.5f * (a + b) - ia;
			r[ia] += d - d * mid;
			r[ia + 1] += d * mid;
			continue;
		}
		float s = 1 / (b - a), fa = a - ia, fb = b - ib + 1;
		float first = 0.5f * s * (1 - fa) * (1 - fa), end = 0.5f * s * fb * fb;
		r[ia] += d * first;
		if (ib == ia + 2) {
			r[ia + 1] += d * (1 - first - end);
		} else {
			float a1 = s * (1.5f - fa), a2 = a1 + (ib - ia - 3) * s;
			r[ia + 1] += d * (a1 - first);
			for (int i = ia + 2; i < ib - 1; i++) r[i] += d * s;
			r[ib - 1] += d * (1 - a2 - end);
		}
		r[ib] += d * end;
	}
}

static void map(const struct outline *o, float *x, float *y)
{
	float a = *x, b = *y;
	*x = o->m[0] * a + o->m[2] * b + o->m[4];
	*y = o->m[1] * a + o->m[3] * b + o->m[5];
}

static void to(struct outline *o, float x, float y) /* already in pixels */
{
	edge(o->x, o->y, x, y);
	o->x = x;
	o->y = y;
}

void ol_close(struct outline *o)
{
	if (o->open) to(o, o->sx, o->sy);
	o->open = 0;
}

void ol_move(struct outline *o, float x, float y)
{
	ol_close(o);
	map(o, &x, &y);
	o->x = o->sx = x;
	o->y = o->sy = y;
	o->open = 1;
}

void ol_line(struct outline *o, float x, float y)
{
	map(o, &x, &y);
	to(o, x, y);
}

static int steps(float dev) /* line segments for a curve that bends by dev */
{
	int n = 1 + (int)sqrtf(CLAMP(dev, 0, 300) * 3);
	return n;
}

void ol_quad(struct outline *o, float ax, float ay, float x, float y)
{
	float x0 = o->x, y0 = o->y;
	map(o, &ax, &ay);
	map(o, &x, &y);
	int n = steps(fabsf(x0 - 2 * ax + x) + fabsf(y0 - 2 * ay + y));
	for (int i = 1; i < n; i++) {
		float t = (float)i / n, u = 1 - t;
		to(o, u * u * x0 + 2 * u * t * ax + t * t * x,
		   u * u * y0 + 2 * u * t * ay + t * t * y);
	}
	to(o, x, y);
}

void ol_cubic(struct outline *o, float ax, float ay, float bx, float by,
	      float x, float y)
{
	float x0 = o->x, y0 = o->y;
	map(o, &ax, &ay);
	map(o, &bx, &by);
	map(o, &x, &y);
	int n = steps(fabsf(x0 - 2 * ax + bx) + fabsf(y0 - 2 * ay + by)
		      + fabsf(ax - 2 * bx + x) + fabsf(ay - 2 * by + y));
	for (int i = 1; i < n; i++) {
		float t = (float)i / n, u = 1 - t;
		float p = u * u * u, q = 3 * u * u * t, r = 3 * u * t * t, s = t * t * t;
		to(o, p * x0 + q * ax + r * bx + s * x, p * y0 + q * ay + r * by + s * y);
	}
	to(o, x, y);
}
