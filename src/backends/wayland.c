/* wayland.c - Wayland windows without libwayland or xkbcommon.
 *
 * On Wayland a program has to keep the picture of its window itself, in memory
 * it shares with the compositor. That is by far the largest thing in here:
 * width * height * 4 bytes. A second picture is only made if the compositor
 * holds on to the first one. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>
#include "../mote.h"

enum { /* what an object id stands for */
	NONE, DISPLAY, REGISTRY, SYNC, FRAME, COMPOSITOR, SHM, SEAT, WM_BASE, OUTPUT,
	DATA_MANAGER, PRIMARY_MANAGER, DECORATIONS, SHAPES, ACTIVATION,
	SURFACE, XDG_SURFACE, TOPLEVEL, DECORATION, POINTER, KEYBOARD, SHAPE_DEVICE,
	POOL, BUFFER, DATA_DEVICE, PRIMARY_DEVICE, DATA_SOURCE, PRIMARY_SOURCE, TOKEN,
	CURSOR_SURFACE, KINDS,
};

static int fd = -1;
static u8 out[4096], in[4096];
static int nout, nin;
static int fds[28], nfds;             /* the most that come with one message */
static u8 kinds[256];                  /* object id -> kind */
static u8 unused[256];                 /* ids that can be used again */
static int nunused, top_id = 1;
static u32 id_of[KINDS];               /* the one object of a kind */

#define RGB565 0x36314752
static int half_memory, free_when_idle;
static u32 last_frame;
static int configured, waiting, need_resize, need_commit;
static int log_w, log_h, want_w, want_h, scale = 1;
static u32 serial, pointer_serial;
static struct { u32 id, name; int scale; u8 here, version; } outputs[8];
static char told_scale, has_565;

/* ---------------------------------------------------------------- transport */

static void lost(void)
{
	exit(1);
}

static void send_out(int pass) /* pass: a file descriptor to go along, or -1 */
{
	union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr align; } ctl;
	int at = 0;
	while (at < nout) {
		struct iovec v = { out + at, nout - at };
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
		if (pass >= 0) {
			m.msg_control = &ctl;
			m.msg_controllen = sizeof ctl;
			struct cmsghdr *c = CMSG_FIRSTHDR(&m);
			c->cmsg_level = SOL_SOCKET;
			c->cmsg_type = SCM_RIGHTS;
			c->cmsg_len = CMSG_LEN(sizeof(int));
			memcpy(CMSG_DATA(c), &pass, sizeof pass);
		}
		ssize_t k = sendmsg(fd, &m, MSG_NOSIGNAL);
		if (k < 0) {
			if (errno == EINTR) continue;
			lost();
		}
		pass = -1;
		at += k;
	}
	nout = 0;
}

static int msg_at;

static void begin(u32 object, int op)
{
	if (nout > (int)sizeof out - 1024) send_out(-1);
	msg_at = nout;
	memcpy(out + nout, &object, 4);
	u32 v = op;
	memcpy(out + nout + 4, &v, 4);
	nout += 8;
}

static void a32(u32 v)
{
	memcpy(out + nout, &v, 4);
	nout += 4;
}

static void astr(const char *s)
{
	u32 n = MIN(strlen(s), 900);
	while (n && (s[n] & 0xc0) == 0x80) n--; /* no half characters */
	a32(n + 1);
	memset(out + nout, 0, (n + 4) & ~3u);
	memcpy(out + nout, s, n);
	nout += (n + 4) & ~3u;
}

static void end(void)
{
	u32 v;
	memcpy(&v, out + msg_at + 4, 4);
	v |= (u32)(nout - msg_at) << 16;
	memcpy(out + msg_at + 4, &v, 4);
}

static void call(u32 object, int op) /* a request without arguments */
{
	if (!object) return;
	begin(object, op);
	end();
}

static u32 new_id(int kind)
{
	u32 id = nunused ? unused[--nunused] : ++top_id;
	if (id >= LEN(kinds)) die("too many Wayland objects");
	kinds[id] = kind;
	id_of[kind] = id;
	return id;
}

static u32 make(u32 object, int op, int kind) /* a request that creates one */
{
	u32 id = new_id(kind);
	begin(object, op);
	a32(id);
	return id;
}

/* ---------------------------------------------------------------- keyboard */

static struct levels keymap[4][256];
static u32 mod_mask;                   /* active modifiers, X11 bit order */
static int group;
static int repeat_rate = 25, repeat_delay = 400, repeat_timer = -1;
static struct key repeat_key;
static u32 repeat_code;

static const char *space(const char *s, const char *e)
{
	while (s < e && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) s++;
	return s;
}

static const char *find(const char *s, const char *e, const char *what)
{
	return s < e ? memmem(s, e - s, what, strlen(what)) : NULL;
}

/* Reads "[ a, A, ... ]" and returns the end of it. */
static const char *read_levels(const char *s, const char *e, struct levels *l)
{
	int i = 0;
	for (s++; s < e && *s != ']';) {
		s = space(s, e);
		int many = s < e && *s == '{';
		if (many) s = space(s + 1, e);
		const char *w = s;
		while (s < e && (*s == '_' || (*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z'))) s++;
		if (i < 4 && l && s > w) {
			u32 v = keysym_by_name(w, s - w);
			l->s[i] = v == 0xffffff ? 0 : v;
		}
		if (many) while (s < e && *s != '}') s++;
		while (s < e && *s != ',' && *s != ']') s++;
		if (s < e && *s == ',') s++;
		i++;
	}
	return s < e ? s + 1 : e;
}

/* The compositor sends its keymap as text with everything resolved, so a
 * small reader for the two interesting sections is enough. */
static void parse_keymap(const char *s, const char *e)
{
	struct { char name[8]; u8 code; } *names = xmalloc(512 * sizeof *names);
	int n = 0;
	const char *codes = find(s, e, "xkb_keycodes"), *syms = find(s, e, "xkb_symbols");
	const char *stop = codes ? find(codes, e, "xkb_types") : NULL;
	memset(keymap, 0, sizeof keymap[0]); /* touch only what is in use */
	for (int g = 1; g < 4; g++)
		for (int c = 0; c < 256; c++)
			if (keymap[g][c].s[0]) memset(&keymap[g][c], 0, sizeof keymap[g][c]);
	if (!stop) stop = syms ? syms : e;
	for (s = codes; s && (s = memchr(s, '<', stop - s)) && n < 512;) {
		const char *close = memchr(s, '>', stop - s), *p;
		if (!close) break;
		p = space(close + 1, stop);
		if (p < stop && *p == '=' && close - s <= 8) {
			int code = 0;
			for (p = space(p + 1, stop); p < stop && *p >= '0' && *p <= '9'; p++)
				code = code * 10 + *p - '0';
			if (code > 0 && code < 256) {
				memset(names[n].name, 0, 8);
				memcpy(names[n].name, s + 1, close - s - 1);
				names[n++].code = code;
			}
		}
		s = close + 1;
	}
	for (s = syms; s && (s = find(s, e, "key <"));) {
		char name[8] = "";
		const char *close = memchr(s, '>', e - s);
		int code = 0, g = 0;
		if (!close) break;
		s += 5;
		if (close - s <= 7) memcpy(name, s, close - s);
		for (int i = 0; i < n; i++) if (!memcmp(names[i].name, name, 8)) code = names[i].code;
		s = space(close + 1, e);
		if (s >= e || *s != '{') continue;
		for (s++; s < e && *s != '}';) {
			if (*s == '"') { /* the name of a type */
				const char *q = memchr(s + 1, '"', e - s - 1);
				s = q ? q + 1 : e;
			} else if (*s == '[') {
				s = read_levels(s, e, g < 4 && code ? &keymap[g][code] : NULL);
				g++;
			} else if (e - s > 8 && (!memcmp(s, "symbols[", 8) || !memcmp(s, "actions[", 8)
						 || !memcmp(s, "virtual", 7) || !memcmp(s, "type[", 5))) {
				const char *p = memchr(s, *s == 'v' ? '=' : ']', e - s);
				if (!p) break;
				if (*s == 'a') { /* actions[Group1]= [ ... ] */
					int deep = 0;
					for (p = memchr(p, '=', e - p); p && p < e; p++) {
						if (*p == '[' || *p == '(') deep++;
						if ((*p == ']' || *p == ')') && !--deep && *p == ']') break;
					}
					if (!p) break;
				} else if (*s == 's') {
					int d = p[-1] - '1';
					if (d >= 0 && d < 4) g = d;
				}
				s = p + 1;
			} else s++;
		}
	}
	free(names);
}

static void set_keymap(int kfd, u32 size)
{
	char *m = size ? mmap(NULL, size, PROT_READ, MAP_PRIVATE, kfd, 0) : MAP_FAILED;
	if (m != MAP_FAILED) {
		const char *nul = memchr(m, 0, size);
		parse_keymap(m, nul ? nul : m + size);
		munmap(m, size);
	}
	close(kfd);
}

static u8 mods_now(void)
{
	return (mod_mask & 1 ? SHIFT : 0) | (mod_mask & 4 ? CTRL : 0) | (mod_mask & 8 ? ALT : 0)
	       | (mod_mask & 64 ? SUPER : 0);
}

static void set_timer(int first, int every)
{
	struct itimerspec t = {
		{ every / 1000, every % 1000 * 1000000L }, { first / 1000, first % 1000 * 1000000L },
	};
	if (repeat_timer >= 0) timerfd_settime(repeat_timer, 0, &t, NULL);
}

static void on_repeat(int tfd)
{
	unsigned long long times = 0;
	if (read(tfd, &times, sizeof times) != sizeof times) return;
	for (times = MIN(times, 4); times--;) {
		struct key k = repeat_key;
		on_key(&k);
	}
}

static void key_event(u32 code, int pressed)
{
	const struct levels *l;
	code += 8;
	if (!pressed) {
		if (code == repeat_code) set_timer(0, 0);
		return;
	}
	if (code > 255) return;
	const struct levels *const all[] = {
		&keymap[0][code], &keymap[1][code], &keymap[2][code], &keymap[3][code],
	};
	l = all[group & 3];
	if (!l->s[0]) l = all[0];
	struct key k = { .mods = mods_now(), .base = key_base(l, all, 4) };
	k.sym = key_pick(l, mod_mask & 1, mod_mask & 2, mod_mask & 16, mod_mask & 128);
	if (!k.sym) return;
	if (!is_modifier(k.sym) && repeat_rate > 0) {
		if (repeat_timer < 0) {
			repeat_timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
			watch_fd(repeat_timer, on_repeat);
		}
		repeat_key = k;
		repeat_code = code;
		set_timer(MAX(repeat_delay, 1), MAX(1000 / repeat_rate, 1));
	}
	on_key(&k);
}

/* ------------------------------------------------------------------- mouse */

static int mouse_x, mouse_y, buttons, steps[2], smooth[2], had_steps[2];
static u32 mouse_time;

static void mouse_event(int type, int button)
{
	struct mouse m = {
		.type = type, .button = button, .px = mouse_x * scale / 256 - pad_x,
		.py = mouse_y * scale / 256 - pad_y, .mods = mods_now(), .time = mouse_time,
	};
	for (int i = 0; i < 3 && !m.held; i++) if (buttons >> i & 1) m.held = i + 1;
	on_mouse(&m);
}

static void wheel(void)
{
	for (int a = 0; a < 2; a++) {
		int n = steps[a];
		if (!n && !had_steps[a]) { /* a touchpad: 15 units make a step */
			n = smooth[a] / (15 * 256);
			smooth[a] -= n * 15 * 256;
		} else smooth[a] = 0;
		steps[a] = had_steps[a] = 0;
		for (int i = 0; i < MIN(abs(n), 20); i++)
			mouse_event(PRESS, 4 + a * 2 + (n > 0));
	}
}

static int shm_file(size_t size, void **map)
{
	int f = memfd_create("mote", MFD_CLOEXEC);
	if (f < 0 || ftruncate(f, size)
	    || (*map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0)) == MAP_FAILED)
		die("cannot get %zu bytes for the window: %s", size, strerror(errno));
	return f;
}

static u32 make_buffer(int f, int w, int h, int stride, u32 format)
{
	u32 pool = make(id_of[SHM], 0, POOL), id;
	a32(stride * h);
	end();
	send_out(f);
	id = make(pool, 0, BUFFER);
	a32(0);
	a32(w);
	a32(h);
	a32(stride);
	a32(format);
	end();
	call(pool, 1);
	return id;
}

static void show_pointer(void)
{
	if (id_of[SHAPES]) {
		if (!id_of[SHAPE_DEVICE]) {
			make(id_of[SHAPES], 1, SHAPE_DEVICE);
			a32(id_of[POINTER]);
			end();
		}
		begin(id_of[SHAPE_DEVICE], 1);
		a32(pointer_serial);
		a32(9); /* the text cursor */
		end();
		return;
	}
	enum { CW = 9, CH = 18 };
	if (!id_of[CURSOR_SURFACE]) { /* draw a small I ourselves */
		static const char shape[] = "wwwwwwwww" "wbbbwbbbw" "wwwwbwwww" "   wbw   ";
		void *map;
		int f = shm_file(CW * CH * 4, &map);
		for (int y = 0; y < CH; y++)
			for (int x = 0; x < CW; x++) {
				char c = shape[MIN(MIN(y, CH - 1 - y), 3) * CW + x];
				((u32 *)map)[y * CW + x] = c == 'w' ? 0xffffffff : c == 'b' ? 0xff000000 : 0;
			}
		munmap(map, CW * CH * 4);
		u32 b = make_buffer(f, CW, CH, CW * 4, 0);
		close(f);
		u32 s = make(id_of[COMPOSITOR], 0, CURSOR_SURFACE);
		end();
		begin(s, 1);
		a32(b);
		a32(0);
		a32(0);
		end();
		begin(s, 9);
		a32(0);
		a32(0);
		a32(CW);
		a32(CH);
		end();
		call(s, 6);
	}
	begin(id_of[POINTER], 0);
	a32(pointer_serial);
	a32(id_of[CURSOR_SURFACE]);
	a32(CW / 2);
	a32(CH / 2);
	end();
}

/* ---------------------------------------------------------- copy and paste */

static struct { u32 source; char *s; size_t n; } own[2]; /* selection, clipboard */
static struct offer { u32 id; u8 text; } offers[8];
static u32 current[2], dragged;
static int paste_fd = -1;
static u32 paste_time;                 /* when the last piece came in */
static const char *const text_types[] = {
	"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING",
};

static void forget_offer(u32 id, int clipboard)
{
	if (!id) return;
	for (int i = 0; i < LEN(offers); i++) if (offers[i].id == id) offers[i].id = 0;
	call(id, clipboard ? 2 : 1);
}

static void copy(int clipboard, char *s, size_t n)
{
	u32 manager = id_of[clipboard ? DATA_MANAGER : PRIMARY_MANAGER];
	u32 device = id_of[clipboard ? DATA_DEVICE : PRIMARY_DEVICE], id;
	if (!manager || !device || !serial) {
		free(s);
		return;
	}
	if (own[clipboard].source) call(own[clipboard].source, 1);
	free(own[clipboard].s);
	id = make(manager, 0, clipboard ? DATA_SOURCE : PRIMARY_SOURCE);
	end();
	for (int i = 0; i < LEN(text_types); i++) {
		begin(id, 0);
		astr(text_types[i]);
		end();
	}
	begin(device, clipboard);
	a32(id);
	a32(serial);
	end();
	own[clipboard].source = id;
	own[clipboard].s = s;
	own[clipboard].n = n;
}

static void lose(u32 source)
{
	for (int i = 0; i < 2; i++)
		if (own[i].source == source) {
			free(own[i].s);
			own[i].s = NULL;
			own[i].source = 0;
			call(source, 1);
		}
}

/* A child process does the writing: the reader may be slow, or be us. */
static void give(u32 source, int to)
{
	for (int i = 0; i < 2; i++)
		if (own[i].source == source && !fork()) {
			char *s = own[i].s;
			size_t n = own[i].n;
			/* The window must be able to close without us. */
			close(fd);
			close(pty_fd);
			fcntl(to, F_SETFL, fcntl(to, F_GETFL) & ~O_NONBLOCK);
			while (n) {
				ssize_t k = write(to, s, n);
				if (k <= 0) break;
				s += k;
				n -= k;
			}
			_exit(0);
		}
	close(to);
}

static void end_paste(void)
{
	on_paste(NULL, 0, 2);
	watch_fd(paste_fd, NULL);
	close(paste_fd);
	paste_fd = -1;
}

static void on_paste_data(int f)
{
	char b[1024];
	ssize_t n = read(f, b, sizeof b);
	if (n > 0) {
		paste_time = now_ms();
		on_paste(b, n, 1);
		return;
	}
	if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
	end_paste();
}

static void paste(int clipboard)
{
	int p[2], type = 0;
	/* The other program may have stopped halfway. */
	if (paste_fd >= 0 && now_ms() - paste_time > 1000) end_paste();
	for (int i = 0; i < LEN(offers); i++)
		if (offers[i].id && offers[i].id == current[clipboard]) type = offers[i].text;
	if (!type || paste_fd >= 0 || pipe2(p, O_CLOEXEC | O_NONBLOCK)) return;
	fcntl(p[1], F_SETFL, 0); /* the other side expects a normal pipe */
	begin(current[clipboard], clipboard);
	astr(text_types[type - 1]);
	end();
	send_out(p[1]);
	close(p[1]);
	paste_fd = p[0];
	paste_time = now_ms();
	on_paste(NULL, 0, 0);
	watch_fd(paste_fd, on_paste_data);
}

/* ---------------------------------------------------------------- painting */

struct picture {
	u32 id;
	u8 *px;
	u8 *old;                       /* rows the other picture has newer */
	size_t size;
	char busy, old_border;
};
static struct picture pics[2], *pic;   /* pic: the one being painted */
static struct picture *front;          /* the one last shown */
static int stride, bytes, painting, border_due = 1, row_y;

static void drop_picture(struct picture *p)
{
	if (!p->id) return;
	call(p->id, 0);
	munmap(p->px, p->size);
	free(p->old);
	memset(p, 0, sizeof *p);
}

static u16 pack565(int r, int g, int b)
{
	return (r * 31 + 127) / 255 << 11 | (g * 63 + 127) / 255 << 5 | (b * 31 + 127) / 255;
}

static void fill_at(int x, int y, int w, int h, u32 rgb)
{
	int x1 = MIN(x + w, win_w), y1 = MIN(y + h, win_h);
	x = MAX(x, 0);
	for (y = MAX(y, 0); y < y1; y++) {
		u8 *line = pic->px + (size_t)y * stride;
		if (bytes == 4) for (int i = x; i < x1; i++) ((u32 *)line)[i] = rgb;
		else {
			u16 c = pack565(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255);
			for (int i = x; i < x1; i++) ((u16 *)line)[i] = c;
		}
	}
}

static void damage_rect(int x, int y, int w, int h)
{
	begin(id_of[SURFACE], 9);
	a32(x);
	a32(y);
	a32(w);
	a32(h);
	end();
}

static void paint_border(void)
{
	u32 c = T.mode & M_REVERSE ? col_fg : col_bg;
	int r = pad_x + T.cols * cell_w, b = pad_y + T.rows * cell_h;
	fill_at(0, 0, win_w, pad_y, c);
	fill_at(0, b, win_w, win_h - b, c);
	fill_at(0, pad_y, pad_x, b - pad_y, c);
	fill_at(r, pad_y, win_w - r, b - pad_y, c);
}

static void start_painting(void)
{
	painting = 1;
	bytes = half_memory ? 2 : 4;
	stride = (win_w * bytes + 3) & ~3;
	pic = front && !front->busy ? front : !pics[0].busy ? &pics[0] : &pics[1];
	if (!pic->id) {
		pic->size = (size_t)stride * win_h;
		int f = shm_file(pic->size, (void **)&pic->px);
		pic->id = make_buffer(f, win_w, win_h, stride, half_memory ? RGB565 : 1);
		close(f);
		pic->old = xmalloc(T.rows);
		memset(pic->old, 1, T.rows);
		pic->old_border = 1;
	}
	if (front && front != pic) /* catch up with what was painted elsewhere */
		for (int y = 0; y < T.rows; y++)
			if (pic->old[y]) {
				size_t at = (size_t)(pad_y + y * cell_h) * stride;
				size_t n = MIN((size_t)cell_h * stride, pic->size - at);
				memcpy(pic->px + at, front->px + at, n);
				pic->old[y] = 0;
			}
	if (border_due || pic->old_border) {
		paint_border();
		damage_rect(0, 0, win_w, win_h);
		pic->old_border = 0;
		if (border_due) pics[pic == &pics[0]].old_border = 1;
		border_due = 0;
	}
}

static void start_row(int y)
{
	if (!painting) start_painting();
	struct picture *other = &pics[pic == &pics[0]];
	if (other->old) other->old[y] = 1;
	pic->old[y] = 0;
	row_y = pad_y + y * cell_h;
}

static void fill_row(int x, int y, int w, int h, u32 rgb)
{
	fill_at(pad_x + x, row_y + y, w, MIN(h, cell_h - y), rgb);
}

/* Drawn glyphs are kept, one slot per column. */
static u8 *slots;
static struct { u32 id; u16 slot; } *index_;
static int nslots, capslots, nindex, capindex;
#define MAX_SLOTS 1024
#define BLANK 0xffff

static void forget_glyphs(void)
{
	free(slots);
	free(index_);
	slots = NULL;
	index_ = NULL;
	nslots = capslots = nindex = capindex = 0;
}

static int lookup(u32 id) /* where the id is, or where it goes */
{
	u32 i = id * 2654435761u >> 16;
	for (;; i++) {
		i &= capindex - 1;
		if (!index_[i].id || index_[i].id == id) return i;
	}
}

static const u8 *glyph(u32 id)
{
	size_t one = (size_t)cell_w * cell_h;
	int w, need = id & GLYPH_WIDE ? 2 : 1, i;
	if (nslots + need > MAX_SLOTS || nindex >= MAX_SLOTS) forget_glyphs();
	if (nindex * 2 >= capindex) {
		void *old = index_;
		int n = capindex;
		struct { u32 id; u16 slot; } *o = old;
		capindex = capindex ? capindex * 2 : 256;
		index_ = xcalloc(capindex, sizeof *index_);
		for (int k = 0; k < n; k++)
			if (o[k].id) memcpy(&index_[lookup(o[k].id)], &o[k], sizeof *o);
		free(old);
	}
	i = lookup(id);
	if (!index_[i].id) {
		const u8 *px = font_glyph(id, &w);
		index_[i].id = id;
		index_[i].slot = px ? nslots : BLANK;
		nindex++;
		if (px) {
			if (nslots + need > capslots)
				slots = xrealloc(slots, (capslots = capslots ? capslots * 2 : 64) * one);
			memcpy(slots + nslots * one, px, one * need);
			nslots += need;
		}
	}
	return index_[i].slot == BLANK ? NULL : slots + index_[i].slot * one;
}

static void glyphs(int x, u32 rgb, const u32 *ids, int n)
{
	int r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
	x += pad_x;
	for (; n--; ids++) {
		int w = *ids & GLYPH_WIDE ? cell_w * 2 : cell_w;
		const u8 *a = glyph(*ids);
		for (int y = 0; a && y < cell_h && row_y + y < win_h; y++, a += w) {
			u8 *line = pic->px + (size_t)(row_y + y) * stride;
			for (int i = 0; i < w && x + i < win_w; i++) {
				int k = a[i], m = 255 - k;
				if (!k) continue;
				if (bytes == 4) {
					u32 *p = (u32 *)line + x + i, d = *p;
					*p = k == 255 ? rgb
						: (u32)((r * k + (d >> 16 & 255) * m + 127) / 255) << 16
						  | ((g * k + (d >> 8 & 255) * m + 127) / 255) << 8
						  | ((b * k + (d & 255) * m + 127) / 255);
				} else {
					u16 *p = (u16 *)line + x + i;
					int dr = (*p >> 11) * 255 / 31, dg = (*p >> 5 & 63) * 255 / 63;
					int db = (*p & 31) * 255 / 31;
					*p = pack565((r * k + dr * m) / 255, (g * k + dg * m) / 255,
						     (b * k + db * m) / 255);
				}
			}
		}
		x += w;
	}
}

static void end_row(int x, int w)
{
	damage_rect(pad_x + x, row_y, w, cell_h);
}

static void border(void) /* also called when the size of the text changed */
{
	for (int i = 0; i < 2; i++)
		if (pics[i].id) {
			pics[i].old = xrealloc(pics[i].old, T.rows);
			memset(pics[i].old, 1, T.rows);
		}
	border_due = 1;
	T.dirty = 1;
}

static void frame(void)
{
	if (border_due && !painting) start_painting();
	if (painting) {
		begin(id_of[SURFACE], 1);
		a32(pic->id);
		a32(0);
		a32(0);
		end();
		if (!id_of[FRAME]) make(id_of[SURFACE], 3, FRAME), end();
		waiting = 1;
		pic->busy = 1;
		front = pic;
		last_frame = now_ms();
	}
	if (painting || need_commit) call(id_of[SURFACE], 6);
	painting = need_commit = 0;
	send_out(-1);
}

/* Once the compositor has copied the picture, nobody needs it any more: the
 * next change can just as well paint a new one. */
static void tick(void)
{
	u32 quiet = now_ms() - last_frame;
	if (!free_when_idle || !(pics[0].id || pics[1].id)) return;
	if (T.dirty || waiting) return; /* asked again when that is over */
	if (quiet < 1000) {
		wake_in(1000 - quiet);
		return;
	}
	for (int i = 0; i < 2; i++) {
		if (pics[i].busy) continue;
		if (front == &pics[i]) {
			front = NULL;
			damage_all();
			T.dirty = 0; /* with the next change, not now */
		}
		drop_picture(&pics[i]);
	}
	send_out(-1);
}

static int ready(void)
{
	return configured && !waiting && !(pics[0].busy && pics[1].busy);
}

/* ------------------------------------------------------------------ events */

static void set_scale(int s)
{
	if (s < 1 || s == scale) return;
	scale = s;
	need_resize = 1;
}

static void scale_from_outputs(void) /* for compositors that do not tell us */
{
	int s = 0;
	for (int i = 0; i < LEN(outputs) && !told_scale; i++)
		if (outputs[i].id && outputs[i].here) s = MAX(s, outputs[i].scale);
	if (s) set_scale(s);
}

static void got_global(u32 name, const char *what, u32 version)
{
	static const struct { const char *name; u8 kind, version; } known[] = {
		{ "wl_compositor", COMPOSITOR, 6 }, { "wl_shm", SHM, 1 }, { "wl_seat", SEAT, 5 },
		{ "xdg_wm_base", WM_BASE, 2 }, { "wl_output", OUTPUT, 3 },
		{ "wl_data_device_manager", DATA_MANAGER, 3 },
		{ "zwp_primary_selection_device_manager_v1", PRIMARY_MANAGER, 1 },
		{ "zxdg_decoration_manager_v1", DECORATIONS, 1 },
		{ "wp_cursor_shape_manager_v1", SHAPES, 1 }, { "xdg_activation_v1", ACTIVATION, 1 },
	};
	for (int i = 0; i < LEN(known); i++) {
		if (strcmp(what, known[i].name)) continue;
		if (known[i].kind != OUTPUT && id_of[known[i].kind]) return;
		if (known[i].kind == COMPOSITOR && version < 4)
			die("this Wayland compositor is too old");
		int slot = 0;
		if (known[i].kind == OUTPUT) {
			while (slot < LEN(outputs) && outputs[slot].id) slot++;
			if (slot == LEN(outputs)) return;
		}
		u32 id = new_id(known[i].kind);
		begin(id_of[REGISTRY], 0);
		a32(name);
		astr(what);
		a32(MIN(version, known[i].version));
		a32(id);
		end();
		if (known[i].kind == OUTPUT) {
			outputs[slot].id = id;
			outputs[slot].name = name;
			outputs[slot].scale = 1;
			outputs[slot].here = 0;
			outputs[slot].version = MIN(version, 3);
		}
	}
}

static void event(u32 id, int op, const u8 *data, int len)
{
	u32 a[8] = { 0 };
	int kind = id < LEN(kinds) ? kinds[id] : NONE;
	const char *s = NULL;
	memcpy(a, data, MIN(len, (int)sizeof a));

	if (id >= 0xff000000) { /* offers of text to paste; made by the server */
		if (op || len < 8 || a[0] > (u32)len - 4) return;
		s = (const char *)data + 4;
		for (int i = 0; i < LEN(offers); i++)
			for (int t = LEN(text_types); offers[i].id == id && t > 0; t--)
				if (!strcmp(s, text_types[t - 1]) && (!offers[i].text || offers[i].text > t))
					offers[i].text = t;
		return;
	}
	switch (kind << 8 | op) {
	case DISPLAY << 8 | 0:
		if (len > 12) die("Wayland error: %.*s", len - 12, (const char *)data + 12);
		lost();
		break;
	case DISPLAY << 8 | 1:
		if (a[0] < LEN(kinds) && kinds[a[0]]) {
			if (id_of[kinds[a[0]]] == a[0]) id_of[kinds[a[0]]] = 0;
			kinds[a[0]] = NONE;
			unused[nunused++] = a[0];
		}
		break;
	case REGISTRY << 8 | 0:
		if (len > 12 && a[1] && a[1] <= (u32)len - 12) {
			u32 version;
			memcpy(&version, data + 8 + ((a[1] + 3) & ~3u), 4);
			got_global(a[0], (const char *)data + 8, version);
		}
		break;
	case REGISTRY << 8 | 1:
		for (int i = 0; i < LEN(outputs); i++)
			if (outputs[i].id && outputs[i].name == a[0]) {
				if (outputs[i].version >= 3) call(outputs[i].id, 0);
				outputs[i].id = 0;
			}
		break;
	case SHM << 8 | 0: if (a[0] == RGB565) has_565 = 1; break;
	case SYNC << 8 | 0: waiting = 0; break;
	case FRAME << 8 | 0:
		if (id_of[FRAME] == id) id_of[FRAME] = 0;
		waiting = 0;
		if (free_when_idle) wake_in(1000);
		break;
	case WM_BASE << 8 | 0:
		begin(id_of[WM_BASE], 3);
		a32(a[0]);
		end();
		break;
	case OUTPUT << 8 | 3:
		for (int i = 0; i < LEN(outputs); i++) if (outputs[i].id == id) outputs[i].scale = a[0];
		scale_from_outputs();
		break;
	case SURFACE << 8 | 0: case SURFACE << 8 | 1:
		for (int i = 0; i < LEN(outputs); i++) if (outputs[i].id == a[0]) outputs[i].here = !op;
		scale_from_outputs();
		break;
	case SURFACE << 8 | 2:
		told_scale = 1;
		set_scale(a[0]);
		break;
	case TOPLEVEL << 8 | 0:
		want_w = a[0];
		want_h = a[1];
		break;
	case TOPLEVEL << 8 | 1: on_close(); break;
	case XDG_SURFACE << 8 | 0:
		begin(id, 4);
		a32(a[0]);
		end();
		if (want_w > 0 && want_h > 0 && (want_w != log_w || want_h != log_h)) {
			log_w = want_w;
			log_h = want_h;
			need_resize = 1;
		}
		configured = need_commit = 1;
		waiting = 0;
		T.dirty = 1;
		break;
	case BUFFER << 8 | 0:
		for (int i = 0; i < 2; i++) if (pics[i].id == id) pics[i].busy = 0;
		if (free_when_idle) wake_in(1000);
		break;

	case SEAT << 8 | 0:
		if (a[0] & 1 && !id_of[POINTER]) make(id, 0, POINTER), end();
		if (a[0] & 2 && !id_of[KEYBOARD]) make(id, 1, KEYBOARD), end();
		if (!(a[0] & 1) && id_of[POINTER]) {
			call(id_of[SHAPE_DEVICE], 0);
			call(id_of[POINTER], 1);
			id_of[POINTER] = id_of[SHAPE_DEVICE] = 0;
			mouse_event(LEAVE, 0);
		}
		if (!(a[0] & 2) && id_of[KEYBOARD]) {
			set_timer(0, 0);
			call(id_of[KEYBOARD], 0);
			id_of[KEYBOARD] = 0;
		}
		break;
	case KEYBOARD << 8 | 0:
		if (!nfds) break;
		if (a[0] == 1) set_keymap(fds[0], a[1]);
		else close(fds[0]);
		memmove(fds, fds + 1, --nfds * sizeof *fds);
		break;
	case KEYBOARD << 8 | 1: serial = a[0]; on_focus(1); break;
	case KEYBOARD << 8 | 2:
		set_timer(0, 0);
		mod_mask = 0;
		on_focus(0);
		break;
	case KEYBOARD << 8 | 3:
		serial = a[0];
		key_event(a[2], a[3]);
		break;
	case KEYBOARD << 8 | 4:
		mod_mask = a[1] | a[2] | a[3];
		group = a[4];
		on_mods(mods_now());
		break;
	case KEYBOARD << 8 | 5:
		repeat_rate = a[0];
		repeat_delay = a[1];
		break;

	case POINTER << 8 | 0:
		pointer_serial = a[0];
		mouse_x = a[2];
		mouse_y = a[3];
		show_pointer();
		break;
	case POINTER << 8 | 1: mouse_event(LEAVE, 0); break;
	case POINTER << 8 | 2:
		mouse_time = a[0];
		mouse_x = a[1];
		mouse_y = a[2];
		mouse_event(MOVE, 0);
		break;
	case POINTER << 8 | 3: {
		int b = a[2] == 0x110 ? 1 : a[2] == 0x112 ? 2 : a[2] == 0x111 ? 3 : 0;
		serial = a[0];
		mouse_time = a[1];
		if (!b) break;
		if (a[3]) mouse_event(PRESS, b), buttons |= 1 << (b - 1);
		else buttons &= ~(1 << (b - 1)), mouse_event(RELEASE, b);
		break;
	}
	case POINTER << 8 | 4:
		mouse_time = a[0];
		if (a[1] < 2) smooth[a[1]] += (int)a[2];
		break;
	case POINTER << 8 | 5: wheel(); break;
	case POINTER << 8 | 7: if (a[1] < 2) smooth[a[1]] = 0; break;
	case POINTER << 8 | 8:
		if (a[0] < 2) steps[a[0]] += (int)a[1], had_steps[a[0]] = 1;
		break;

	case DATA_DEVICE << 8 | 0: case PRIMARY_DEVICE << 8 | 0:
		for (int i = 0; i < LEN(offers); i++)
			if (!offers[i].id) {
				offers[i] = (struct offer){ a[0], 0 };
				break;
			}
		break;
	case DATA_DEVICE << 8 | 1: dragged = a[4]; break;
	case DATA_DEVICE << 8 | 2: case DATA_DEVICE << 8 | 4: forget_offer(dragged, 1); dragged = 0; break;
	case DATA_DEVICE << 8 | 5: forget_offer(current[1], 1); current[1] = a[0]; break;
	case PRIMARY_DEVICE << 8 | 1: forget_offer(current[0], 0); current[0] = a[0]; break;
	case DATA_SOURCE << 8 | 1: case PRIMARY_SOURCE << 8 | 0:
		if (!nfds) break;
		give(id, fds[0]);
		memmove(fds, fds + 1, --nfds * sizeof *fds);
		break;
	case DATA_SOURCE << 8 | 2: case PRIMARY_SOURCE << 8 | 1: lose(id); break;

	case TOKEN << 8 | 0: /* asks for attention */
		if (len < 5 || a[0] > (u32)len - 4) break;
		begin(id_of[ACTIVATION], 2);
		astr((const char *)data + 4);
		a32(id_of[SURFACE]);
		end();
		call(id, 4);
		break;
	}
}

static void receive(int block)
{
	union { char b[CMSG_SPACE(sizeof fds)]; struct cmsghdr align; } ctl;
	struct iovec v = { in + nin, sizeof in - nin };
	struct msghdr m = {
		.msg_iov = &v, .msg_iovlen = 1, .msg_control = &ctl, .msg_controllen = sizeof ctl,
	};
	ssize_t k = recvmsg(fd, &m, MSG_CMSG_CLOEXEC | (block ? 0 : MSG_DONTWAIT));
	if (k == 0 || (k < 0 && errno != EAGAIN && errno != EINTR)) lost();
	if (k < 0) return;
	for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
		if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
		int n = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int), f;
		for (int i = 0; i < n; i++) {
			memcpy(&f, CMSG_DATA(c) + i * sizeof f, sizeof f);
			if (nfds < LEN(fds)) fds[nfds++] = f;
			else close(f);
		}
	}
	nin += k;
	int at = 0;
	while (nin - at >= 8) {
		u32 h[2];
		memcpy(h, in + at, 8);
		int size = h[1] >> 16;
		if (size < 8 || size > (int)sizeof in) lost();
		if (nin - at < size) break;
		event(h[0], h[1] & 0xffff, in + at + 8, size - 8);
		at += size;
	}
	memmove(in, in + at, nin - at);
	nin -= at;
}

static void resized(void)
{
	need_resize = 0;
	drop_picture(&pics[0]);
	drop_picture(&pics[1]);
	front = NULL;
	painting = 0;
	border_due = 1;
	begin(id_of[SURFACE], 8);
	a32(scale);
	end();
	on_scale(96 * scale);
	on_resize(log_w * scale, log_h * scale);
}

static void events(void)
{
	receive(0);
	if (configured && need_resize) resized();
}

static void roundtrip(void)
{
	waiting = 1;
	make(1, 0, SYNC);
	end();
	send_out(-1);
	while (waiting) receive(1);
}

/* ------------------------------------------------------------------- setup */

static int connect_socket(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	const char *dir = getenv("XDG_RUNTIME_DIR"), *name = getenv("WAYLAND_DISPLAY");
	const char *given = getenv("WAYLAND_SOCKET");
	int s;
	if (given && *given) {
		s = atoi(given);
		fcntl(s, F_SETFD, FD_CLOEXEC);
		unsetenv("WAYLAND_SOCKET");
		return s;
	}
	if (!name || !*name) name = "wayland-0";
	if (*name == '/') snprintf(a.sun_path, sizeof a.sun_path, "%s", name);
	else if (dir) snprintf(a.sun_path, sizeof a.sun_path, "%s/%s", dir, name);
	else return -1;
	s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (s < 0) return -1;
	if (!connect(s, (void *)&a, sizeof a)) return s;
	close(s);
	return -1;
}

static int usable(void)
{
	const char *d = getenv("WAYLAND_DISPLAY"), *s = getenv("WAYLAND_SOCKET");
	return (s && *s) || (d && *d && (fd = connect_socket()) >= 0);
}

static int open_display(void)
{
	if (fd < 0 && (fd = connect_socket()) < 0) die("cannot connect to the Wayland display");
	kinds[1] = DISPLAY;
	make(1, 1, REGISTRY);
	end();
	roundtrip();
	if (!id_of[COMPOSITOR] || !id_of[SHM] || !id_of[WM_BASE])
		die("this Wayland compositor lacks something mote needs");
	if (id_of[SEAT] && id_of[DATA_MANAGER]) {
		make(id_of[DATA_MANAGER], 1, DATA_DEVICE);
		a32(id_of[SEAT]);
		end();
	}
	if (id_of[SEAT] && id_of[PRIMARY_MANAGER]) {
		make(id_of[PRIMARY_MANAGER], 1, PRIMARY_DEVICE);
		a32(id_of[SEAT]);
		end();
	}
	roundtrip();
	if (half_memory && !has_565) {
		problem("half_memory does not work with this compositor");
		half_memory = 0;
	}
	for (int i = 0; i < LEN(outputs); i++) if (outputs[i].id) scale = MAX(scale, outputs[i].scale);
	on_scale(96 * scale);
	return fd;
}

static void title(const char *s)
{
	begin(id_of[TOPLEVEL], 2);
	astr(s);
	end();
}

static void map_window(int w, int h)
{
	u32 id;
	log_w = (w + scale - 1) / scale;
	log_h = (h + scale - 1) / scale;
	make(id_of[COMPOSITOR], 0, SURFACE);
	end();
	id = make(id_of[WM_BASE], 2, XDG_SURFACE);
	a32(id_of[SURFACE]);
	end();
	make(id, 1, TOPLEVEL);
	end();
	begin(id_of[TOPLEVEL], 3);
	astr(win_class);
	end();
	if (id_of[DECORATIONS]) { /* the compositor should draw the title bar */
		id = make(id_of[DECORATIONS], 1, DECORATION);
		a32(id_of[TOPLEVEL]);
		end();
		begin(id, 1);
		a32(2);
		end();
	}
	call(id_of[SURFACE], 6);
	send_out(-1);
	while (!configured) receive(1);
	resized();
}

static void bell(void)
{
	if (!id_of[ACTIVATION] || id_of[TOKEN]) return;
	u32 id = make(id_of[ACTIVATION], 1, TOKEN);
	end();
	begin(id, 2);
	a32(id_of[SURFACE]);
	end();
	call(id, 3);
}

static int flush_requests(void)
{
	send_out(-1);
	return 0;
}

static const struct option options[] = {
	{ "wayland", "half_memory", T_BOOL, &half_memory },
	{ "wayland", "free_when_idle", T_BOOL, &free_when_idle },
	{ 0 }
};

BACKEND(wayland) {
	.name = "wayland",
	.options = options,
	.usable = usable,
	.open = open_display,
	.map = map_window,
	.flush = flush_requests,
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
