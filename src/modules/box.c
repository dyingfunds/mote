/* box.c - draws lines, blocks, braille and prompt arrows by hand, so that
 * they join up exactly whatever the font. */
#include <math.h>
#include "../mote.h"
#include "../gen/box.h"

static u8 *px;
static int W, H_, thin;

static void rect(int x0, int y0, int x1, int y1, int swap)
{
	if (swap) {
		int t = x0;
		x0 = y0;
		y0 = t;
		t = x1;
		x1 = y1;
		y1 = t;
	}
	x0 = MAX(x0, 0);
	y0 = MAX(y0, 0);
	x1 = MIN(x1, W);
	y1 = MIN(y1, H_);
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) px[y * W + x] = 255;
}

static int thick(int kind)
{
	return kind == 2 ? thin * 2 : thin;
}

/* Smallest thickness that keeps double lines apart. */
static int gap(void)
{
	return MAX(thin, MIN(W, H_) / 8) + thin / 2 + (thin == 1);
}

/* One arm from the middle to the right (or left, with back). `low` and `high`
 * are the arms across it, on the side of smaller and larger coordinates.
 * With swap the same code draws up and down. */
static void arm(int kind, int opposite, int low, int high, int back, int swap)
{
	int A = swap ? H_ : W, C = swap ? W : H_, d = gap();
	int a = (A - thin) / 2, c = (C - thin) / 2;    /* where a thin line starts */
	if (!kind) return;
	if (kind < 3) {
		int t = thick(kind), across = MAX(low < 3 ? low : 0, high < 3 ? high : 0), e;
		int y = (C - t) / 2;
		if (low == 3 || high == 3) {
			if (opposite) e = a;
			else if (low == 3 && high == 3) e = back ? a - d : a + d;
			else e = back ? a + d : a - d;
			if (back) rect(0, y, e + thin, y + t, swap);
			else rect(e, y, A, y + t, swap);
			return;
		}
		t = across ? thick(across) : 0;
		e = (A - t) / 2;
		if (back) rect(0, y, e + t, y + thick(kind), swap);
		else rect(e, y, A, y + thick(kind), swap);
		return;
	}
	for (int side = 0; side < 2; side++) {
		int near = side ? high : low, far = side ? low : high;
		int y = side ? c + d : c - d, e = a;
		if (near == 3) e = back ? a - d : a + d;
		else if (!near && far == 3 && !opposite) e = back ? a + d : a - d;
		if (back) rect(0, y, e + thin, y + thin, swap);
		else rect(e, y, A, y + thin, swap);
	}
}

/* Calls inside() on a 4x4 grid per pixel and stores the share that hits. */
static void shape(int (*inside)(float x, float y))
{
	for (int y = 0; y < H_; y++)
		for (int x = 0; x < W; x++) {
			int n = 0;
			for (int i = 0; i < 16; i++)
				n += inside(x + (i % 4 + 0.5f) / 4, y + (i / 4 + 0.5f) / 4);
			px[y * W + x] = MIN(n * 16, 255);
		}
}

static int right, below;               /* which way a rounded corner turns */

static int corner(float x, float y)
{
	float cx = (W - thin) / 2 + thin / 2.f, cy = (H_ - thin) / 2 + thin / 2.f;
	float r = MIN(MIN(cx, W - cx), MIN(cy, H_ - cy)), t = thin / 2.f;
	x = right ? x - cx : cx - x;   /* now it always runs right and down */
	y = below ? y - cy : cy - y;
	if (x >= r) return fabsf(y) < t;
	if (y >= r) return fabsf(x) < t;
	if (x < -t || y < -t) return 0;
	return fabsf(hypotf(x - r, y - r) - r) < t;
}

static int slash(float x, float y)
{
	return fabsf(x * H_ + y * W - (float)W * H_) < thin * 0.6f * hypotf(W, H_);
}

static int backslash(float x, float y)
{
	return slash(W - x, y);
}

static int cross(float x, float y)
{
	return slash(x, y) || backslash(x, y);
}

static int arrow(float x, float y)
{
	return x / W < 1 - fabsf(2 * y / H_ - 1);
}

static int arrow_left(float x, float y)
{
	return arrow(W - x, y);
}

static int arrow_line(float x, float y)
{
	return fabsf(x - W * (1 - fabsf(2 * y / H_ - 1))) < thin;
}

static int arrow_line_left(float x, float y)
{
	return arrow_line(W - x, y);
}

static int half_round(float x, float y)
{
	return hypotf(x / W, 2 * y / H_ - 1) < 1;
}

static int half_round_left(float x, float y)
{
	return half_round(W - x, y);
}

static int round_line(float x, float y) /* the edge of a half round */
{
	float in = 1 - (float)thin / W, r = 2 * y / H_ - 1, tall = 1 - 2.f * thin / H_;
	return half_round(x, y) && hypotf(x / W / MAX(in, 0.1f), r / MAX(tall, 0.1f)) >= 1;
}

static int round_line_left(float x, float y)
{
	return round_line(W - x, y);
}

static void lines(u32 c)
{
	int a, up, r, down, l;
	if ((c >= 0x2504 && c <= 0x250b) || (c >= 0x254c && c <= 0x254f)) {
		int n = c >= 0x254c ? 2 : c >= 0x2508 ? 4 : 3, vertical = c >> 1 & 1;
		int len = vertical ? H_ : W, t = thick(1 + (c & 1)), o = ((vertical ? W : H_) - t) / 2;
		int space = MAX(len / (n * 3), 1);
		for (int i = 0; i < n; i++)
			rect(len * i / n + space / 2, o, len * (i + 1) / n - (space + 1) / 2, o + t, vertical);
		return;
	}
	if (c >= 0x256d && c <= 0x2570) {
		right = c == 0x256d || c == 0x2570;
		below = c <= 0x256e;
		shape(corner);
		return;
	}
	if (c >= 0x2571 && c <= 0x2573) {
		shape(c == 0x2571 ? slash : c == 0x2572 ? backslash : cross);
		return;
	}
	a = box_arms[c - 0x2500];
	up = a & 3;
	r = a >> 2 & 3;
	down = a >> 4 & 3;
	l = a >> 6;
	arm(r, l, up, down, 0, 0);
	arm(l, r, up, down, 1, 0);
	arm(down, up, l, r, 0, 1);
	arm(up, down, l, r, 1, 1);
}

static void blocks(u32 c)
{
	static const u8 quarter[] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };
	if (c == 0x2580) rect(0, 0, W, (H_ + 1) / 2, 0);
	else if (c == 0x2584) rect(0, (H_ + 1) / 2, W, H_, 0);
	else if (c <= 0x2588) rect(0, H_ - (H_ * (c - 0x2580) + 4) / 8, W, H_, 0);
	else if (c <= 0x258f) rect(0, 0, MAX((W * (0x2590 - c) + 4) / 8, 1), H_, 0);
	else if (c == 0x2590) rect((W + 1) / 2, 0, W, H_, 0);
	else if (c <= 0x2593) for (int i = 0; i < W * H_; i++) px[i] = (c - 0x2590) * 64;
	else if (c == 0x2594) rect(0, 0, W, MAX((H_ + 4) / 8, 1), 0);
	else if (c == 0x2595) rect(W - MAX((W + 4) / 8, 1), 0, W, H_, 0);
	else {
		int q = quarter[c - 0x2596], x = (W + 1) / 2, y = (H_ + 1) / 2;
		if (q & 1) rect(0, 0, x, y, 0);
		if (q & 2) rect(x, 0, W, y, 0);
		if (q & 4) rect(0, y, x, H_, 0);
		if (q & 8) rect(x, y, W, H_, 0);
	}
}

static void braille(int bits)
{
	static const u8 where[] = { 0, 2, 4, 1, 3, 5, 6, 7 }; /* bit -> row * 2 + column */
	int d = MAX(MIN(W / 4, H_ / 8), 1);
	for (int i = 0; i < 8; i++)
		if (bits >> i & 1) {
			int x = (W * (1 + 2 * (where[i] & 1)) + 2) / 4 - d / 2 - (d == 1);
			int y = (H_ * (1 + 2 * (where[i] >> 1)) + 4) / 8 - d / 2;
			rect(x, y, x + d, y + d, 0);
		}
}

static void sextants(int n) /* a grid of 2 by 3 */
{
	n += 1 + (n >= 20) + (n >= 40);
	for (int i = 0; i < 6; i++)
		if (n >> i & 1)
			rect(i % 2 * W / 2, i / 2 * H_ / 3, (i % 2 + 1) * W / 2, (i / 2 + 1) * H_ / 3, 0);
}

static int glyph(u32 c, u8 *out, int w, int h)
{
	px = out;
	W = w;
	H_ = h;
	thin = MAX(font_line, w / 8);
	if (c >= 0x2500 && c < 0x2580) lines(c);
	else if (c >= 0x2580 && c < 0x25a0) blocks(c);
	else if (c >= 0x2800 && c < 0x2900) braille(c - 0x2800);
	else if (c >= 0x1fb00 && c < 0x1fb3c) sextants(c - 0x1fb00);
	else switch (c) {
	case 0xe0b0: shape(arrow); break;
	case 0xe0b1: shape(arrow_line); break;
	case 0xe0b2: shape(arrow_left); break;
	case 0xe0b3: shape(arrow_line_left); break;
	case 0xe0b4: shape(half_round); break;
	case 0xe0b5: shape(round_line); break;
	case 0xe0b6: shape(half_round_left); break;
	case 0xe0b7: shape(round_line_left); break;
	default: return 0;
	}
	return 1;
}

MODULE(box) {
	.name = "box",
	.glyph = glyph,
};
