/* x11.c - X11 windows without Xlib.
 *
 * mote speaks the X protocol itself. The glyphs live in the X server (RENDER
 * extension), and a row is painted into a pixmap one text row high before it
 * is copied to the window, so there is no flicker and no picture of the window
 * in our own memory. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "../mote.h"

static int fd = -1;
static u8 out[4096], in[4096];
static int nout, rpos, wpos;
static u16 seq;                        /* number of the last request */

static u32 idbase, idnext, root, window, visual, maxreq;
static int depth, min_code, max_code;
static u32 rmask, gmask, bmask;
static u8 render_op, xkb_op, xkb_event, big_ok;

static u32 fmt_window, fmt_a8;
static u32 pic_window, pic_row, pix_row, pic_ink, gc, glyphset;
static int row_w, row_h, row_y;
static u32 ink = ~0u, back = ~0u;

static u8 (*evq)[32];                  /* events met while waiting for a reply */
static int nevq, capevq;

static char fence;                     /* the server is still drawing a frame */
static u16 fence_seq;

static u32 last_time;
static int new_w, new_h, mapped, urgent;

/* ---------------------------------------------------------------- transport */

static void lost(void)
{
	exit(1); /* the X server went away */
}

static void send_all(const void *p, size_t n)
{
	while (n) {
		ssize_t k = write(fd, p, n);
		if (k < 0) {
			if (errno == EINTR) continue;
			lost();
		}
		p = (const char *)p + k;
		n -= k;
	}
}

static void xflush(void)
{
	send_all(out, nout);
	nout = 0;
}

static void put(const void *p, size_t n)
{
	if (nout + n > sizeof out) xflush();
	if (n > sizeof out) send_all(p, n);
	else {
		memcpy(out + nout, p, n);
		nout += n;
	}
}

static void put32(u32 v) { put(&v, 4); }
static void put16(int a, int b) { u16 v[2] = { a, b }; put(v, 4); }
static void pad(size_t n) { put("\0\0\0", -n & 3); }

/* Starts a request; words counts 4-byte units including this one. */
static void req(int op, int data, int words)
{
	u8 h[4] = { op, data, words & 255, words >> 8 };
	put(h, 4);
	seq++;
}

static u32 new_id(void)
{
	return idbase | idnext++;
}

static int fill(int block)
{
	ssize_t k;
	if (rpos) {
		memmove(in, in + rpos, wpos - rpos);
		wpos -= rpos;
		rpos = 0;
	}
	do k = recv(fd, in + wpos, sizeof in - wpos, block ? 0 : MSG_DONTWAIT);
	while (k < 0 && errno == EINTR);
	if (k == 0 || (k < 0 && errno != EAGAIN)) lost();
	if (k < 0) return 0;
	wpos += k;
	return 1;
}

static void get(void *p, size_t n) /* p may be NULL to skip */
{
	while (n) {
		if (rpos == wpos) fill(1);
		size_t k = MIN(n, (size_t)(wpos - rpos));
		if (p) {
			memcpy(p, in + rpos, k);
			p = (char *)p + k;
		}
		rpos += k;
		n -= k;
	}
}

static u32 u32_at(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u16 u16_at(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }

/* Waits for the answer to the last request. Its first 32 bytes go to r; the
 * rest, 4 * u32_at(r + 4) bytes, is for the caller to read. */
static int reply(u8 *r)
{
	u16 want = seq;
	xflush();
	for (;;) {
		get(r, 32);
		if (r[0] == 1) {
			if (u16_at(r + 2) == want) return 1;
			if (fence && u16_at(r + 2) == fence_seq) fence = 0;
			get(NULL, u32_at(r + 4) * 4);
		} else if (r[0] == 0) {
			if (u16_at(r + 2) == want) return 0;
		} else {
			if (nevq == capevq) evq = xrealloc(evq, (capevq += 32) * sizeof *evq);
			memcpy(evq[nevq++], r, 32);
		}
	}
}

static int extension(const char *name, u8 *event)
{
	u8 r[32];
	int n = strlen(name);
	req(98, 0, 2 + (n + 3) / 4);
	put16(n, 0);
	put(name, n);
	pad(n);
	if (!reply(r) || !r[8]) return 0;
	if (event) *event = r[10];
	return r[9];
}

/* -------------------------------------------------------------- connecting */

static int connect_to(const char *display, int *number, int *screen)
{
	const char *colon = strrchr(display, ':');
	char *end;
	int s = -1;
	if (!colon) return -1;
	*number = strtol(colon + 1, &end, 10);
	*screen = *end == '.' ? atoi(end + 1) : 0;
	if (colon == display || !strncmp(display, "unix:", 5)) {
		struct sockaddr_un a = { .sun_family = AF_UNIX };
		int n = snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "/tmp/.X11-unix/X%d", *number);
		s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (s < 0) return -1;
		if (!connect(s, (void *)&a, offsetof(struct sockaddr_un, sun_path) + 1 + n)) return s;
		snprintf(a.sun_path, sizeof a.sun_path, "/tmp/.X11-unix/X%d", *number);
		if (!connect(s, (void *)&a, sizeof a)) return s;
	} else { /* another computer, or ssh -X */
		char host[256], port[16];
		struct addrinfo hint = { .ai_socktype = SOCK_STREAM }, *list, *i;
		snprintf(host, sizeof host, "%.*s", (int)(colon - display), display);
		snprintf(port, sizeof port, "%d", 6000 + *number);
		if (getaddrinfo(host, port, &hint, &list)) return -1;
		for (i = list; i; i = i->ai_next) {
			s = socket(i->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
			if (s >= 0 && !connect(s, i->ai_addr, i->ai_addrlen)) break;
			if (s >= 0) close(s);
			s = -1;
		}
		freeaddrinfo(list);
		return s;
	}
	close(s);
	return -1;
}

static int field(FILE *f, char *s, int cap) /* one counted string */
{
	int hi = getc(f), lo = getc(f), n = hi << 8 | lo;
	if (lo == EOF) return -1;
	for (int i = 0; i < n; i++) {
		int c = getc(f);
		if (c == EOF) return -1;
		if (i < cap) s[i] = c;
	}
	return n;
}

/* Finds the password for a display in ~/.Xauthority. */
static int read_cookie(int number, char *cookie)
{
	char path[512], addr[256], num[16], name[32], data[64], host[256] = "";
	const char *x = getenv("XAUTHORITY"), *h = getenv("HOME");
	int best = 0, len = 0;
	FILE *f;
	if (x && *x) snprintf(path, sizeof path, "%s", x);
	else snprintf(path, sizeof path, "%s/.Xauthority", h ? h : "");
	if (!(f = fopen(path, "re"))) return 0;
	gethostname(host, sizeof host - 1);
	for (;;) {
		int hi = getc(f), lo = getc(f), fam = hi << 8 | lo, score = 1;
		if (lo == EOF) break;
		int na = field(f, addr, sizeof addr), nn = field(f, num, sizeof num - 1);
		int nm = field(f, name, sizeof name), nd = field(f, data, sizeof data);
		if (na < 0 || nn < 0 || nm < 0 || nd < 0) break;
		if (nn > (int)sizeof num - 1 || nm != 18 || memcmp(name, "MIT-MAGIC-COOKIE-1", 18)
		    || nd > (int)sizeof data)
			continue;
		num[nn] = 0;
		if (nn && atoi(num) != number) continue;
		if (fam == 65535) score = 2;
		if (fam == 256 && na == (int)strlen(host) && !memcmp(addr, host, na)) score = 3;
		if (score <= best) continue;
		best = score;
		len = nd;
		memcpy(cookie, data, nd);
	}
	fclose(f);
	return len;
}

static int usable(void)
{
	const char *d = getenv("DISPLAY");
	return d && *d;
}

static u32 atoms[17];
enum {
	A_PROTOCOLS, A_DELETE, A_PING, A_NAME, A_UTF8, A_CLIPBOARD, A_TARGETS, A_INCR,
	A_PASTE, A_PID, A_TEXT,
};

static void intern(void)
{
	static const char *const names[] = {
		"WM_PROTOCOLS", "WM_DELETE_WINDOW", "_NET_WM_PING", "_NET_WM_NAME", "UTF8_STRING",
		"CLIPBOARD", "TARGETS", "INCR", "MOTE_PASTE", "_NET_WM_PID", "TEXT",
	};
	u8 r[32];
	for (int i = 0; i < LEN(names); i++) {
		int n = strlen(names[i]);
		req(16, 0, 2 + (n + 3) / 4);
		put16(n, 0);
		put(names[i], n);
		pad(n);
		if (reply(r)) atoms[i] = u32_at(r + 8);
	}
}

/* The desktop's font scaling, from the Xft.dpi resource. */
static void read_dpi(void)
{
	u8 r[32];
	req(20, 0, 6);
	put32(root);
	put32(23); /* RESOURCE_MANAGER */
	put32(31); /* STRING */
	put32(0);
	put32(16384);
	if (!reply(r)) return;
	u32 n = u32_at(r + 4) * 4;
	if (!n) return;
	char *s = xmalloc(n + 1), *p;
	get(s, n);
	s[n] = 0;
	if ((p = strstr(s, "Xft.dpi:"))) {
		float dpi = strtof(p + 8, NULL);
		if (dpi >= 40 && dpi <= 1000) on_scale(dpi);
	}
	free(s);
}

static void find_formats(void)
{
	u8 r[32], b[28];
	req(render_op, 0, 3); /* say which version we speak */
	put32(0);
	put32(11);
	if (!reply(r)) die("the X server's RENDER extension does not answer");
	req(render_op, 1, 1);
	if (!reply(r)) die("the X server's RENDER extension does not answer");
	u32 formats = u32_at(r + 8), screens = u32_at(r + 12), left = u32_at(r + 4) * 4;
	while (formats--) {
		get(b, 28);
		left -= 28;
		if (b[4] == 1 && b[5] == 8 && !fmt_a8 && u16_at(b + 22) == 255) fmt_a8 = u32_at(b);
	}
	while (screens--) {
		get(b, 8);
		left -= 8;
		for (u32 d = u32_at(b); d--;) {
			get(b, 8);
			left -= 8;
			for (int v = u16_at(b + 2); v--;) {
				get(b, 8);
				left -= 8;
				if (u32_at(b) == visual) fmt_window = u32_at(b + 4);
			}
		}
	}
	get(NULL, left);
	if (!fmt_a8 || !fmt_window) die("the X server has no suitable picture format");
}

static void load_keymap(void);

static int open_display(void)
{
	const char *display = getenv("DISPLAY");
	int number = 0, screen = 0, ncookie;
	char cookie[64];
	u8 h[40];
	if (!display) die("DISPLAY is not set");
	fd = connect_to(display, &number, &screen);
	if (fd < 0) die("cannot connect to the X display %s", display);
	ncookie = read_cookie(number, cookie);

	const u16 one = 1;
	u8 hello[12] = { *(const u8 *)&one ? 'l' : 'B' };
	u16 v[5] = { 11, 0, ncookie ? 18 : 0, ncookie, 0 };
	memcpy(hello + 2, v, 10);
	put(hello, 12);
	if (ncookie) {
		put("MIT-MAGIC-COOKIE-1\0\0", 20);
		put(cookie, ncookie);
		pad(ncookie);
	}
	xflush();

	get(h, 8);
	u32 left = u16_at(h + 6) * 4;
	if (h[0] != 1) {
		char why[256] = "";
		get(why, MIN(left, sizeof why - 1));
		die("the X display %s refused the connection: %.*s", display, h[1], why);
	}
	get(h, 32);
	idbase = u32_at(h + 4);
	maxreq = u16_at(h + 18) * 4;
	int vendor = u16_at(h + 16), screens = h[20], formats = h[21];
	min_code = h[26];
	max_code = h[27];
	get(NULL, (vendor + 3) / 4 * 4 + formats * 8);
	left -= 32 + (vendor + 3) / 4 * 4 + formats * 8;
	for (int i = 0; i < screens; i++) {
		get(h, 40);
		left -= 40;
		int mine = i == screen || (i == 0 && screen >= screens);
		if (mine) {
			root = u32_at(h);
			visual = u32_at(h + 32);
			depth = h[38];
		}
		for (int d = h[39]; d--;) {
			get(h, 8);
			left -= 8;
			for (int n = u16_at(h + 2); n--;) {
				get(h, 24);
				left -= 24;
				if (mine && u32_at(h) == visual) {
					rmask = u32_at(h + 8);
					gmask = u32_at(h + 12);
					bmask = u32_at(h + 16);
				}
			}
		}
	}
	get(NULL, left);

	if (!(render_op = extension("RENDER", NULL)))
		die("the X server does not have the RENDER extension");
	find_formats();
	intern();
	read_dpi();

	xkb_op = extension("XKEYBOARD", &xkb_event);
	if (xkb_op) { /* makes the current layout part of every key event */
		req(xkb_op, 0, 2);
		put16(1, 0);
		reply(h);
		req(xkb_op, 1, 4); /* tell us about new keyboards and layouts */
		put16(0x100, 3);
		put16(0, 1);
		put16(0xff, 0xff);
	}
	load_keymap();
	return fd;
}

/* ------------------------------------------------------------------ window */

static u32 pixel(u32 rgb)
{
	u32 v = 0, m[3] = { rmask, gmask, bmask };
	for (int i = 0; i < 3; i++) {
		if (!m[i]) continue;
		u32 c = rgb >> (16 - i * 8) & 255, low = m[i] & -m[i];
		v |= (u32)((unsigned long long)c * (m[i] / low) / 255) * low;
	}
	return v;
}

static void property(u32 name, u32 type, int format, const void *data, int n)
{
	int bytes = n * format / 8;
	req(18, 0, 6 + (bytes + 3) / 4);
	put32(window);
	put32(name);
	put32(type);
	put32(format);
	put32(n);
	put(data, bytes);
	pad(bytes);
}

static void size_hints(void)
{
	u32 h[18] = { 16 | 64 | 256 };
	h[5] = 2 * pad_x + cell_w * 2;
	h[6] = 2 * pad_y + cell_h;
	h[9] = cell_w;
	h[10] = cell_h;
	h[15] = 2 * pad_x;
	h[16] = 2 * pad_y;
	property(40, 41, 32, h, 18);
}

static void wm_hints(void)
{
	u32 h[9] = { 1 | (urgent ? 256 : 0), 1 };
	property(35, 35, 32, h, 9);
}

static void bell(void)
{
	urgent = 1;
	wm_hints();
}

static void title(const char *s)
{
	int n = MIN(strlen(s), 1500);
	property(39, atoms[A_UTF8], 8, s, n);
	property(atoms[A_NAME], atoms[A_UTF8], 8, s, n);
}

static void set_cursor(void)
{
	u32 font = new_id(), cursor = new_id();
	req(45, 0, 5);
	put32(font);
	put16(6, 0);
	put("cursor\0\0", 8);
	req(94, 0, 8);
	put32(cursor);
	put32(font);
	put32(font);
	put16(152, 153); /* the text cursor */
	put16(0xffff, 0xffff);
	put16(0xffff, 0);
	put16(0, 0);
	req(2, 0, 4);
	put32(window);
	put32(0x4000);
	put32(cursor);
	req(46, 0, 2);
	put32(font);
}

static void create_picture(u32 id, u32 drawable)
{
	req(render_op, 4, 5);
	put32(id);
	put32(drawable);
	put32(fmt_window);
	put32(0);
}

static void new_glyphset(void)
{
	if (!glyphset) glyphset = new_id(); /* the old one was just freed */
	req(render_op, 17, 3);
	put32(glyphset);
	put32(fmt_a8);
}

static void events(void);

static void map_window(int w, int h)
{
	window = new_id();
	back = pixel(col_bg);
	req(1, depth, 11);
	put32(window);
	put32(root);
	put16(0, 0);
	put16(w, h);
	put16(0, 1);
	put32(visual);
	put32(0x2 | 0x10 | 0x800);
	put32(back);
	put32(1); /* keep the top left corner when resizing */
	/* keys, buttons, pointer leaving, motion, exposure, structure, focus,
	 * properties */
	put32(1 | 2 | 4 | 8 | 32 | 64 | 0x8000 | 0x20000 | 0x200000 | 0x400000);

	char class[256], host[256] = "";
	int n = snprintf(class, sizeof class, "%.120s%c%.120s", win_class, 0, win_class) + 1;
	u32 pid = getpid();
	property(67, 31, 8, class, n);
	gethostname(host, sizeof host - 1);
	property(36, 31, 8, host, strlen(host));
	property(atoms[A_PID], 6, 32, &pid, 1);
	property(atoms[A_PROTOCOLS], 4, 32, &atoms[A_DELETE], 2);
	size_hints();
	wm_hints();
	set_cursor();

	gc = new_id();
	req(55, 0, 5);
	put32(gc);
	put32(window);
	put32(0x10000); /* no events for copies */
	put32(0);
	pic_window = new_id();
	create_picture(pic_window, window);
	pic_ink = new_id();
	new_glyphset();
	req(8, 0, 2);
	put32(window);
	xflush();

	char id[16];
	snprintf(id, sizeof id, "%u", window);
	setenv("WINDOWID", id, 1);

	/* Tiling window managers resize the window as it appears. Waiting for
	 * that means the shell starts with the right size. */
	new_w = w;
	new_h = h;
	for (u32 t = now_ms(); !mapped && now_ms() - t < 1000;) {
		struct pollfd p = { .fd = fd, .events = POLLIN };
		if (rpos == wpos && !nevq) poll(&p, 1, 100);
		events();
	}
	on_resize(new_w, new_h);
}

/* ---------------------------------------------------------------- painting */

static u32 *have;                      /* set of glyph ids the server has */
static int nhave, caphave;
#define MAX_GLYPHS 1536

static int add_id(u32 id) /* returns 1 if it is new */
{
	if (nhave * 2 >= caphave) {
		u32 *old = have;
		int cap = caphave;
		caphave = caphave ? caphave * 2 : 256;
		have = xcalloc(caphave, sizeof *have);
		nhave = 0;
		for (int i = 0; i < cap; i++) if (old[i]) add_id(old[i]);
		free(old);
	}
	u32 i = id * 2654435761u >> 16;
	for (;; i++) {
		i &= caphave - 1;
		if (have[i] == id) return 0;
		if (!have[i]) break;
	}
	have[i] = id;
	nhave++;
	return 1;
}

static void forget_glyphs(void)
{
	if (!glyphset) return;
	req(render_op, 19, 2);
	put32(glyphset);
	new_glyphset();
	free(have);
	have = NULL;
	nhave = caphave = 0;
	size_hints();
}

static void upload(u32 id)
{
	int w, h = cell_h;
	const u8 *px = font_glyph(id, &w);
	int gw = px ? w : 1, gh = px ? h : 1, stride = (gw + 3) & ~3;
	req(render_op, 20, 7 + stride * gh / 4);
	put32(glyphset);
	put32(1);
	put32(id);
	put16(gw, gh);
	put16(0, 0);
	put16(w, 0);
	for (int y = 0; y < gh; y++) {
		put(px ? px + y * w : (const u8 *)"", gw);
		pad(gw);
	}
}

static void color(u32 rgb)
{
	put16((rgb >> 16 & 255) * 257, (rgb >> 8 & 255) * 257);
	put16((rgb & 255) * 257, 0xffff);
}

static void rect_on(u32 picture, int x, int y, int w, int h, u32 rgb)
{
	if (w <= 0 || h <= 0) return;
	req(render_op, 26, 7);
	put32(1); /* replace */
	put32(picture);
	color(rgb);
	put16(x, y);
	put16(w, h);
}

static void start_row(int y)
{
	int w = T.cols * cell_w;
	row_y = y;
	if (w <= row_w && cell_h == row_h) return;
	if (pix_row) {
		req(render_op, 7, 2);
		put32(pic_row);
		req(54, 0, 2);
		put32(pix_row);
	} else {
		pix_row = new_id();
		pic_row = new_id();
	}
	row_w = w;
	row_h = cell_h;
	req(53, depth, 4);
	put32(pix_row);
	put32(window);
	put16(row_w, row_h);
	create_picture(pic_row, pix_row);
}

static void fill_row(int x, int y, int w, int h, u32 rgb)
{
	rect_on(pic_row, x, y, w, h, rgb);
}

static void glyphs(int x, u32 rgb, const u32 *ids, int n)
{
	if (nhave + n > MAX_GLYPHS) forget_glyphs();
	for (int i = 0; i < n; i++) if (add_id(ids[i])) upload(ids[i]);
	if (rgb != ink) {
		if (ink != ~0u) {
			req(render_op, 7, 2);
			put32(pic_ink);
		}
		req(render_op, 33, 4);
		put32(pic_ink);
		color(rgb);
		ink = rgb;
	}
	req(render_op, 25, 9 + n);
	put32(3); /* over */
	put32(pic_ink);
	put32(pic_row);
	put32(0);
	put32(glyphset);
	put32(0);
	put32(n);
	put16(x, 0);
	put(ids, n * 4);
}

static void end_row(int x, int w)
{
	req(62, 0, 7);
	put32(pix_row);
	put32(window);
	put32(gc);
	put16(x, 0);
	put16(pad_x + x, pad_y + row_y * cell_h);
	put16(w, cell_h);
}

static void border(void)
{
	u32 c = T.mode & M_REVERSE ? col_fg : col_bg, p = pixel(c);
	int r = pad_x + T.cols * cell_w, b = pad_y + T.rows * cell_h;
	if (!window) return;
	if (p != back) {
		req(2, 0, 4);
		put32(window);
		put32(2);
		put32(back = p);
	}
	rect_on(pic_window, 0, 0, win_w, pad_y, c);
	rect_on(pic_window, 0, b, win_w, win_h - b, c);
	rect_on(pic_window, 0, pad_y, pad_x, b - pad_y, c);
	rect_on(pic_window, r, pad_y, win_w - r, b - pad_y, c);
}

/* Asks a small question after each frame. The answer means that the server
 * has caught up, so slow connections do not fill with outdated frames. */
static void frame(void)
{
	req(43, 0, 1);
	fence = 1;
	fence_seq = seq;
	xflush();
}

static int ready(void)
{
	return !fence;
}

/* ---------------------------------------------------------------- keyboard */

static struct levels keymap[4][256];   /* for up to four layouts */
static u8 layouts[256];                /* how many of them each key has */
static u8 alt_mask, num_mask, super_mask, level3_mask;

static void set_key(int code, int layout, const struct levels *l)
{
	/* Untouched parts of the table take no memory. */
	if (memcmp(&keymap[layout][code], l, sizeof *l)) keymap[layout][code] = *l;
}

/* The old way of asking only knows two layouts, and mixes up which of them the
 * AltGr symbols belong to. */
static int load_xkb_keymap(void)
{
	u8 r[32], h[8];
	if (!xkb_op) return 0;
	req(xkb_op, 8, 7);
	put16(0x100, 2); /* the symbols of all keys */
	put(&(u32[5]){ 0 }, 20);
	if (!reply(r)) return 0;
	get(NULL, 8);
	for (int code = r[17], end = code + r[20]; code < end; code++) {
		struct levels l[4] = { { { 0 } } };
		get(h, 8);
		for (int i = 0, n = u16_at(h + 6), wide = MAX(h[5], 1); i < n; i++) {
			u32 s;
			get(&s, 4);
			if (i / wide < 4 && i % wide < 4) l[i / wide].s[i % wide] = s;
		}
		layouts[code & 255] = MIN(h[4] & 15, 4);
		for (int g = 0; g < 4; g++) set_key(code & 255, g, &l[g]);
	}
	return 1;
}

static void load_core_keymap(void)
{
	u8 r[32];
	u32 s[64];
	int n = max_code - min_code + 1, per;
	req(101, 0, 2);
	u8 range[4] = { min_code, n };
	put(range, 4);
	if (!reply(r)) return;
	per = r[1];
	for (int c = min_code; c <= max_code; c++) {
		int k = MIN(per, LEN(s));
		memset(s, 0, sizeof s);
		get(s, k * 4);
		get(NULL, (per - k) * 4);
		/* The core protocol lists: group 1 plain and shifted, group 2
		 * plain and shifted, then AltGr for group 1 and for group 2. */
		set_key(c, 0, &(struct levels){ { s[0], s[1], s[4], s[5] } });
		set_key(c, 1, &(struct levels){ { s[2], s[3], s[6], s[7] } });
		layouts[c] = s[2] ? 2 : 1;
	}
}

static void load_keymap(void)
{
	u8 r[32];
	int per;
	if (!load_xkb_keymap()) load_core_keymap();
	req(119, 0, 1);
	if (!reply(r)) return;
	per = r[1];
	alt_mask = num_mask = super_mask = level3_mask = 0;
	for (int m = 0; m < 8; m++)
		for (int i = 0; i < per; i++) {
			u8 c;
			get(&c, 1);
			for (int l = 0; c && l < 4; l++)
				switch (keymap[0][c].s[l]) {
				case 0xffe9: case 0xffea: alt_mask |= 1 << m; break;
				case 0xff7f: num_mask |= 1 << m; break;
				case 0xffeb: case 0xffec: super_mask |= 1 << m; break;
				case 0xfe03: level3_mask |= 1 << m; break;
				}
		}
	if (!alt_mask) alt_mask = 8;
	alt_mask &= ~level3_mask;
	super_mask &= ~alt_mask;
}

static u8 mods_of(int state)
{
	return (state & 1 ? SHIFT : 0) | (state & 4 ? CTRL : 0) | (state & alt_mask ? ALT : 0)
	       | (state & super_mask ? SUPER : 0);
}

static void key_event(const u8 *e)
{
	int state = u16_at(e + 28), code = e[1], n = MAX(layouts[code], 1);
	const struct levels *const all[] = {
		&keymap[0][code], &keymap[1][code], &keymap[2][code], &keymap[3][code]
	};
	const struct levels *l = all[(state >> 13 & 3) % n];
	struct key k = { .mods = mods_of(state), .base = key_base(l, all, n) };
	k.sym = key_pick(l, state & 1, state & 2, state & num_mask, state & level3_mask);
	int bit = k.sym == 0xffe3 || k.sym == 0xffe4 ? CTRL : k.sym == 0xffe1 || k.sym == 0xffe2 ? SHIFT
		  : k.sym == 0xffe9 || k.sym == 0xffea ? ALT : k.sym == 0xffeb || k.sym == 0xffec ? SUPER : 0;
	if (bit) on_mods(e[0] == 2 ? k.mods | bit : k.mods & ~bit);
	if (e[0] == 2 && k.sym) on_key(&k);
}

static void mouse_event(const u8 *e)
{
	int state = u16_at(e + 28);
	struct mouse m = {
		.type = e[0] == 4 ? PRESS : e[0] == 5 ? RELEASE : MOVE,
		.button = e[0] == 6 ? 0 : e[1],
		.px = (short)u16_at(e + 24) - pad_x, .py = (short)u16_at(e + 26) - pad_y,
		.mods = mods_of(state), .time = u32_at(e + 4),
	};
	if (e[0] == 8) m.type = LEAVE;
	for (int i = 0; i < 3 && !m.held; i++) if (state & 256 << i) m.held = i + 1;
	if (m.button > 7 || (m.type == RELEASE && m.button > 3)) return;
	on_mouse(&m);
}

/* --------------------------------------------------------- copy and paste */

static struct { char *s; size_t n; } own[2]; /* selected text, clipboard */
static enum { NOTHING, ASKED, PIECES } incoming; /* large pastes come in pieces */
static char asked;                     /* which selection is being pasted */
static u32 paste_time;                 /* when the last piece came in */
static u32 paste_from;                 /* the window it comes from */

static u32 selection_atom(int clipboard)
{
	return clipboard ? atoms[A_CLIPBOARD] : 1;
}

static u32 owner_of(int clipboard)
{
	u8 r[32];
	req(23, 0, 2);
	put32(selection_atom(clipboard));
	return reply(r) ? u32_at(r + 8) : 0;
}

/* Text too large for one request is handed over piece by piece. */
static struct { u32 who, prop, type, time; char *s; size_t n, at; char mine; } sending;

static void disown(int clipboard)
{
	if (sending.who && sending.s == own[clipboard].s) sending.mine = 1;
	else free(own[clipboard].s);
	own[clipboard].s = NULL;
}

static void copy(int clipboard, char *s, size_t n)
{
	disown(clipboard);
	own[clipboard].s = s;
	own[clipboard].n = n;
	req(22, 0, 4);
	put32(window);
	put32(selection_atom(clipboard));
	put32(last_time);
	/* It is refused if another program copied something since. */
	if (owner_of(clipboard) != window) disown(clipboard);
}

static void ask(int clipboard, u32 target)
{
	req(24, 0, 6);
	put32(window);
	put32(selection_atom(clipboard));
	put32(target);
	put32(atoms[A_PASTE]);
	put32(last_time);
}

static void end_paste(void)
{
	if (incoming == PIECES) on_paste(NULL, 0, 2);
	incoming = NOTHING;
}

/* The program we paste from may have died halfway. */
static void tick(void)
{
	if (incoming != PIECES) return;
	if (now_ms() - paste_time >= 1000 && owner_of(asked) != paste_from) end_paste();
	else wake_in(1000);
}

static void paste(int clipboard)
{
	if (own[clipboard].s) {
		on_paste(NULL, 0, 0);
		on_paste(own[clipboard].s, own[clipboard].n, 1);
		on_paste(NULL, 0, 2);
		return;
	}
	if (incoming && now_ms() - paste_time < 1000) return; /* one at a time */
	end_paste();
	incoming = ASKED;
	paste_time = now_ms();
	asked = clipboard;
	ask(clipboard, atoms[A_UTF8]);
}

/* Reads the pasted property and passes it on. Returns its size, or -1 if the
 * text will follow in pieces. */
static long read_paste(void)
{
	u8 r[32];
	char b[512], w[1024];
	long total = 0;
	u32 after = 1;
	for (u32 at = 0; after; at += 16384) {
		req(20, 1, 6);
		put32(window);
		put32(atoms[A_PASTE]);
		put32(0);
		put32(at);
		put32(16384);
		if (!reply(r)) return total;
		u32 left = u32_at(r + 4) * 4, n = u32_at(r + 16) * (r[1] / 8), type = u32_at(r + 8);
		after = u32_at(r + 12);
		if (type == atoms[A_INCR]) {
			get(NULL, left);
			return -1;
		}
		n = MIN(n, left);
		left -= n;
		total += n;
		while (n) {
			int k = MIN(n, sizeof b), o = 0;
			get(b, k);
			n -= k;
			if (type != 31) on_paste(b, k, 1);
			else { /* old programs send Latin-1 */
				for (int i = 0; i < k; i++) o += utf8_put(w + o, (u8)b[i]);
				on_paste(w, o, 1);
			}
		}
		get(NULL, left);
	}
	return total;
}

static void change_property(u32 who, u32 prop, u32 type, const char *s, size_t n)
{
	u32 words = 6 + (n + 3) / 4;
	if (words < 65536) req(18, 0, words);
	else {
		req(18, 0, 0);
		put32(words + 1);
	}
	put32(who);
	put32(prop);
	put32(type);
	put32(8);
	put32(n);
	put(s, n);
	pad(n);
}

static void listen_to(u32 who, u32 events)
{
	req(2, 0, 4);
	put32(who);
	put32(0x800);
	put32(events);
}

static void end_sending(void)
{
	listen_to(sending.who, 0);
	if (sending.mine) free(sending.s);
	sending.who = sending.mine = 0;
	sending.s = NULL;
}

static void send_piece(void) /* the last one is empty */
{
	size_t n = MIN(sending.n - sending.at, (size_t)65536);
	change_property(sending.who, sending.prop, sending.type, sending.s + sending.at, n);
	sending.at += n;
	sending.time = now_ms();
	if (!n) end_sending();
}

static char *latin1(const char *s, size_t *n) /* for old programs */
{
	const char *end = s + *n;
	char *o = xmalloc(*n + 1);
	for (*n = 0; s < end;) {
		u32 c = utf8_get(&s, end);
		o[(*n)++] = c < 256 ? c : '?';
	}
	return o;
}

static void give(const u8 *e) /* another program wants our text */
{
	u32 who = u32_at(e + 12), sel = u32_at(e + 16), target = u32_at(e + 20), prop = u32_at(e + 24);
	int c = sel == atoms[A_CLIPBOARD], ok = 0;
	if (!prop) prop = target;
	if (own[c].s && target == atoms[A_TARGETS]) {
		req(18, 0, 6 + 4);
		put32(who);
		put32(prop);
		put32(4);
		put32(32);
		put32(4);
		put32(atoms[A_TARGETS]);
		put32(atoms[A_UTF8]);
		put32(atoms[A_TEXT]);
		put32(31);
		ok = 1;
	} else if (own[c].s && (target == atoms[A_UTF8] || target == 31 || target == atoms[A_TEXT])) {
		size_t n = own[c].n;
		char *s = target == 31 ? latin1(own[c].s, &n) : own[c].s, mine = target == 31;
		u32 type = target == 31 ? 31 : atoms[A_UTF8];
		if (n + 32 > maxreq && !big_ok) {
			u8 r[32];
			int op = extension("BIG-REQUESTS", NULL);
			big_ok = 1;
			if (op) {
				req(op, 0, 1);
				if (reply(r)) maxreq = MIN(u32_at(r + 8), 1u << 28) * 4;
			}
		}
		if (sending.who && now_ms() - sending.time > 5000) end_sending();
		if (n + 32 <= maxreq) {
			change_property(who, prop, type, s, n);
			ok = 1;
		} else if (!sending.who) {
			listen_to(who, 0x20000 | 0x400000); /* its end, and when it wants more */
			req(18, 0, 7);
			put32(who);
			put32(prop);
			put32(atoms[A_INCR]);
			put32(32);
			put32(1);
			put32(n);
			sending.who = who;
			sending.prop = prop;
			sending.type = type;
			sending.time = now_ms();
			sending.s = s;
			sending.n = n;
			sending.at = 0;
			sending.mine = mine;
			mine = 0;
			ok = 1;
		}
		if (mine) free(s);
	}
	req(25, 0, 11);
	put32(who);
	put32(0);
	put32(31);
	put32(u32_at(e + 4));
	put32(who);
	put32(sel);
	put32(target);
	put32(ok ? prop : 0);
	put32(0);
	put32(0);
}

/* ------------------------------------------------------------------ events */

static void event(const u8 *e)
{
	int type = e[0] & 127;
	switch (type) {
	case 2: case 3:
		last_time = u32_at(e + 4);
		key_event(e);
		break;
	case 4: case 5: case 6:
		last_time = u32_at(e + 4);
		mouse_event(e);
		break;
	case 8:
		if (!e[30]) mouse_event(e);
		break;
	case 9: case 10:
		if (e[8] == 1 || e[8] == 2 || e[1] == 5) break; /* shortcuts being pressed */
		if (type == 9 && urgent) {
			urgent = 0;
			wm_hints();
		}
		on_focus(type == 9);
		break;
	case 12:
		if (mapped) on_expose(u16_at(e + 10), u16_at(e + 14));
		break;
	case 17:
		if (u32_at(e + 8) == window) on_close(); /* somebody destroyed it */
		else if (sending.who && u32_at(e + 8) == sending.who) end_sending();
		break;
	case 19: mapped = 1; break;
	case 22:
		new_w = u16_at(e + 20);
		new_h = u16_at(e + 22);
		break;
	case 28:
		if (u32_at(e + 4) == window) {
			if (incoming != PIECES || u32_at(e + 8) != atoms[A_PASTE] || e[16]) break;
			paste_time = now_ms();
			if (read_paste() == 0) end_paste();
		} else if (sending.who && u32_at(e + 4) == sending.who
			   && u32_at(e + 8) == sending.prop && e[16] == 1) {
			send_piece();
		}
		break;
	case 29: {
		int c = u32_at(e + 12) == atoms[A_CLIPBOARD];
		if (owner_of(c) != window) disown(c); /* it may be old news */
		break;
	}
	case 30: give(e); break;
	case 31:
		if (!u32_at(e + 20)) {
			if (u32_at(e + 16) == atoms[A_UTF8]) ask(asked, 31);
			else incoming = NOTHING;
			break;
		}
		if (incoming != ASKED) break;
		on_paste(NULL, 0, 0);
		incoming = PIECES;
		if (read_paste() < 0) {
			paste_time = now_ms();
			paste_from = owner_of(asked);
			wake_in(1000);
		} else {
			end_paste();
		}
		break;
	case 33:
		if (u32_at(e + 8) != atoms[A_PROTOCOLS]) break;
		if (u32_at(e + 12) == atoms[A_DELETE]) on_close();
		if (u32_at(e + 12) == atoms[A_PING]) {
			u8 back_to[32];
			memcpy(back_to, e, 32);
			back_to[0] = 33;
			memcpy(back_to + 4, &root, 4);
			req(25, 0, 11);
			put32(root);
			put32(0x180000);
			put(back_to, 32);
		}
		break;
	case 34:
		if (e[4] != 2) load_keymap();
		break;
	default:
		if (xkb_event && type == xkb_event) load_keymap();
	}
}

static void events(void)
{
	for (;;) {
		u8 e[32];
		if (nevq) {
			memcpy(e, evq[0], 32);
			memmove(evq, evq + 1, --nevq * sizeof *evq);
			event(e);
			continue;
		}
		if (evq) {
			free(evq);
			evq = NULL;
			capevq = 0;
		}
		while (wpos - rpos < 32) if (!fill(0)) goto done;
		get(e, 32);
		if (e[0] == 1) {
			if (fence && u16_at(e + 2) == fence_seq) fence = 0;
			get(NULL, u32_at(e + 4) * 4);
		} else if (e[0]) event(e);
		else if (getenv("MOTE_DEBUG"))
			fprintf(stderr, "mote: X error %d, request %d.%d\n", e[1], e[10], u16_at(e + 8));
	}
done:
	if (mapped && (new_w != win_w || new_h != win_h)) on_resize(new_w, new_h);
}

static int flush_events(void)
{
	xflush();
	return nevq || wpos - rpos >= 32;
}

BACKEND(x11) {
	.name = "x11",
	.usable = usable,
	.open = open_display,
	.map = map_window,
	.flush = flush_events,
	.events = events,
	.ready = ready,
	.row = start_row,
	.fill = fill_row,
	.glyphs = glyphs,
	.row_end = end_row,
	.border = border,
	.frame = frame,
	.forget_glyphs = forget_glyphs,
	.title = title,
	.bell = bell,
	.tick = tick,
	.copy = copy,
	.paste = paste,
};
