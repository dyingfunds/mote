/* main.c - command line, settings of the core, and the event loop. */
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "mote.h"

const struct backend *B;
int win_w, win_h, pad_x, pad_y;
int cursor_shape;
const char *win_class = "mote", *first_title = "mote";

static int padding, start_cols, start_rows, blink_ms, use_bell, hold;
static char *opt_config, *opt_dir, *opt_backend;
static char **main_argv;
static int main_opts;              /* how many arguments come before -e */
static int finished, exit_status;  /* the shell is gone, the window stays */
static u32 started;
static volatile sig_atomic_t child_event;

#define FRAME_MS 16                /* at most about 60 frames a second */

/* ---------------------------------------------------------------- settings */

static int set_shape(const char *key, const char *v)
{
	static const char *const names[] = { "block", "underline", "bar" };
	for (int i = 0; i < 3; i++) if (!strcasecmp(v, names[i])) {
		cursor_shape = i;
		return 1;
	}
	return refuse("\"%s\" should be block, underline or bar, not \"%s\"", key, v);
}

extern char *font_names[4], *font_fallback, *shell_program, *shell_term;
extern float font_line_height, font_spacing;
extern int font_crisp, bold_is_bright, plain_prompt, shell_login;

const struct option core_options[] = {
	{ "font", "file", T_PATH, &font_names[0] },
	{ "font", "bold", T_PATH, &font_names[1] },
	{ "font", "italic", T_PATH, &font_names[2] },
	{ "font", "bold_italic", T_PATH, &font_names[3] },
	{ "font", "fallback", T_STR, &font_fallback },
	{ "font", "size", T_FLOAT, &font_size, 4, 100 },
	{ "font", "line_height", T_FLOAT, &font_line_height, 0.5, 4 },
	{ "font", "letter_spacing", T_FLOAT, &font_spacing, -20, 50 },
	{ "font", "crisp", T_BOOL, &font_crisp },
	{ "window", "columns", T_INT, &start_cols, 2, 1000 },
	{ "window", "rows", T_INT, &start_rows, 1, 1000 },
	{ "window", "padding", T_INT, &padding, 0, 200 },
	{ "window", "bell", T_BOOL, &use_bell },
	{ "cursor", "shape", T_FN, .fn = set_shape },
	{ "cursor", "blink", T_INT, &blink_ms, 0, 5000 },
	{ "shell", "program", T_STR, &shell_program },
	{ "shell", "login", T_BOOL, &shell_login },
	{ "shell", "hold", T_BOOL, &hold },
	{ "shell", "term", T_STR, &shell_term },
	{ "colors", "bold_is_bright", T_BOOL, &bold_is_bright },
	{ "colors", "plain_prompt", T_BOOL, &plain_prompt },
	{ "colors", "*", T_FN, .fn = colors_set },
	{ "keys", "*", T_FN, .fn = binding_set },
	{ 0 }
};

/* ----------------------------------------------------------------- actions */

static void new_size(void);

static void zoom(float size)
{
	font_size = CLAMP(size, 4, 100);
	font_load();
	B->forget_glyphs();
	new_size();
}

static float first_size;
static void act_bigger(const char *a) { (void)a; zoom(font_size + 1); }
static void act_smaller(const char *a) { (void)a; zoom(font_size - 1); }
static void act_normal(const char *a) { (void)a; zoom(first_size); }

static void act_window(const char *a)
{
	char **v = xcalloc(main_opts + 3, sizeof *v), exe[512], dir[1024];
	ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
	int n = 1;
	(void)a;
	exe[MAX(k, 0)] = 0;
	/* After an update the file this runs from has no name any more. */
	v[0] = k > 0 && !access(exe, X_OK) ? exe : "/proc/self/exe";
	for (int i = 1; i < main_opts; i++) {
		if (!strcmp(main_argv[i], "-d") || !strcmp(main_argv[i], "--directory")) i++;
		else v[n++] = main_argv[i];
	}
	shell_dir(dir, sizeof dir);
	v[n++] = "-d";
	v[n] = dir;
	spawn(v, 0); /* from here, so that relative paths in the options still work */
	free(v);
}

static void act_run(const char *a)
{
	char *v[] = { "/bin/sh", "-c", (char *)a, NULL };
	if (a) spawn(v, 1);
}

static void act_send(const char *a) /* understands \e \n \r \t \\ and \x1b */
{
	char buf[256];
	int n = 0;
	for (; a && *a && n < LEN(buf); a++) {
		if (*a != '\\' || !a[1]) {
			buf[n++] = *a;
			continue;
		}
		switch (*++a) {
		case 'e': buf[n++] = 27; break;
		case 'n': buf[n++] = '\n'; break;
		case 'r': buf[n++] = '\r'; break;
		case 't': buf[n++] = '\t'; break;
		case 'x': {
			char hex[3] = { a[1], a[1] ? a[2] : 0, 0 }, *end;
			buf[n++] = strtol(hex, &end, 16);
			a += end - hex;
			break;
		}
		default: buf[n++] = *a;
		}
	}
	type_text(buf, n);
}

static void act_reset(const char *a)
{
	(void)a;
	vt_reset();
	if (H) H->clear();
}

const struct action core_actions[] = {
	{ "font_bigger", act_bigger },
	{ "font_smaller", act_smaller },
	{ "font_reset", act_normal },
	{ "new_window", act_window },
	{ "run", act_run },
	{ "send", act_send },
	{ "reset", act_reset },
	{ 0 }
};

/* ------------------------------------------------------ events from outside */

void scroll_view(int lines)
{
	int max = H && T.scr == &T.main ? H->count() : 0;
	int v = CLAMP(T.view + lines, 0, max);
	if (v == T.view) return;
	T.view = v;
	damage_all();
}

void type_text(const char *s, int n)
{
	if (T.view) scroll_view(-T.view);
	pty_write(s, n);
}

static u32 blink_at;

static void show_cursor(void)
{
	if (T.blink_off) T.blink_off = 0, T.dirty = 1;
	blink_at = now_ms() + blink_ms;
}

void on_key(struct key *k)
{
	char buf[32];
	int n;
	if (finished) {
		if (!is_modifier(k->sym)) exit(exit_status);
		return;
	}
	EACH_MODULE(m) if (m->key && m->key(k)) return;
	if (is_modifier(k->sym) || binding_run(k)) return;
	if ((n = key_encode(k, buf))) {
		type_text(buf, n);
		show_cursor();
	}
}

void on_mouse(struct mouse *e)
{
	if (e->type == LEAVE) {
		EACH_MODULE(m) if (m->mouse) m->mouse(e);
		return;
	}
	/* The module that took the click also gets the rest of the drag. */
	static const struct module *taker;
	static int taken;
	const struct module *first = e->type != PRESS ? taker : NULL;
	e->x = CLAMP(e->px / cell_w, 0, T.cols - 1);
	e->y = CLAMP(e->py / cell_h, 0, T.rows - 1);
	if (e->type == RELEASE && e->button == taken) taker = NULL, taken = 0;
	if (first && first->mouse(e)) return;
	EACH_MODULE(m)
		if (m != first && m->mouse && m->mouse(e)) {
			if (e->type == PRESS && e->button < 4) taker = m, taken = e->button;
			return;
		}
}

void on_mods(u8 mods)
{
	EACH_MODULE(m) if (m->mods) m->mods(mods);
}

void on_focus(int in)
{
	if (T.focused == in) return;
	T.focused = in;
	T.dirty = 1;
	show_cursor();
	if (T.mode & M_FOCUS) pty_write(in ? "\033[I" : "\033[O", 3);
	if (!in) on_mods(0);
}

static int scaled_padding(void)
{
	return roundf(padding * font_dpi / 96);
}

static void new_size(void)
{
	int p = scaled_padding();
	pad_x = MIN(p, MAX(win_w - cell_w, 0) / 2);
	pad_y = MIN(p, MAX(win_h - cell_h, 0) / 2);
	grid_resize((win_w - 2 * pad_x) / cell_w, (win_h - 2 * pad_y) / cell_h);
	pty_size();
	B->border();
	damage_all();
}

void on_resize(int w, int h)
{
	win_w = w;
	win_h = h;
	new_size();
}

void on_scale(float dpi)
{
	if (dpi == font_dpi) return;
	font_dpi = dpi;
	if (!T.cols) return; /* still starting up */
	font_load();
	B->forget_glyphs();
}

void on_expose(int y, int h)
{
	int a = (y - pad_y) / cell_h, b = (y + h - pad_y + cell_h - 1) / cell_h;
	for (a = MAX(a, 0); a < MIN(b, T.rows); a++) damage(a, 0, T.cols);
	B->border();
}

void on_paste(const char *s, int n, int state)
{
	static char cr;
	char buf[256];
	int k = 0;
	if (state == 0) {
		cr = 0;
		if (T.view) scroll_view(-T.view);
		if (T.mode & M_PASTE) pty_write("\033[200~", 6);
	}
	for (; n--; s++) {
		u8 c = *s;
		if (c == '\n' && cr) {
			cr = 0;
			continue;
		}
		cr = c == '\r';
		if (c == '\n') c = '\r';
		/* No control characters: pasted text must not act as keys. */
		if ((c < 0x20 && c != '\r' && c != '\t') || c == 0x7f) continue;
		buf[k++] = c;
		if (k == sizeof buf) {
			pty_write(buf, k);
			k = 0;
		}
	}
	pty_write(buf, k);
	if (state == 2 && T.mode & M_PASTE) pty_write("\033[201~", 6);
}

void on_bell(void)
{
	if (use_bell && !T.focused) B->bell();
}

void on_close(void)
{
	exit(exit_status);
}

/* ------------------------------------------------------------------ timers */

static u32 wake_time;
static char wake_set;

void wake_in(int ms)
{
	u32 t = now_ms() + ms;
	if (!wake_set || (int)(t - wake_time) < 0) wake_time = t;
	wake_set = 1;
}

static struct { int fd; void (*fn)(int); } watched[4];

void watch_fd(int fd, void (*fn)(int))
{
	int slot = -1;
	for (int i = 0; i < LEN(watched); i++) {
		if (watched[i].fn && watched[i].fd == fd) slot = i;
		else if (!watched[i].fn && slot < 0 && fn) slot = i;
	}
	if (slot < 0) return;
	watched[slot].fd = fd;
	watched[slot].fn = fn;
}

/* ------------------------------------------------------------------- start */

static void on_signal(int s)
{
	if (s == SIGCHLD) child_event = 1;
}

static void show_problem(const char *s)
{
	vt_feed((const u8 *)"\033[33mmote: ", 11);
	vt_feed((const u8 *)s, strlen(s));
	vt_feed((const u8 *)"\033[0m\r\n", 6);
}

static void usage(void)
{
	puts("mote " MOTE_VERSION " - a very small terminal emulator\n\n"
	     "Usage: mote [options] [-e program arguments...]\n\n"
	     "  -c, --config FILE       use this config file\n"
	     "  -o SECTION.KEY=VALUE    override one setting (can be repeated)\n"
	     "  -t, --title TEXT        window title\n"
	     "  -d, --directory DIR     start in this directory\n"
	     "  -e PROGRAM ARGS...      run this instead of the shell\n"
	     "      --class NAME        window class, for window manager rules\n"
	     "      --hold              keep the window open when the program ends\n"
	     "      --backend NAME      choose the display system\n"
	     "      --check             look for mistakes in the config file\n"
	     "      --print-config      show the default config file\n"
	     "      --modules           list what this copy was built with\n"
	     "  -v, --version\n"
	     "  -h, --help\n");
	printf("The config file is %s\n", config_path());
}

static char *arg(int argc, char **argv, int *i)
{
	if (*i + 1 >= argc) die("%s needs a value; see mote --help", argv[*i]);
	return argv[++*i];
}

static void list_modules(void)
{
	printf("displays:");
	EACH_BACKEND(b) printf(" %s", b->name);
	printf("\nmodules: ");
	EACH_MODULE(m) printf(" %s", m->name);
	putchar('\n');
}

static char **parse_args(int argc, char **argv, int *check)
{
	char **cmd = NULL;
	main_opts = 1;
	for (int i = 1; i < argc; main_opts = ++i) {
		const char *a = argv[i];
#define IS(s, l) (!strcmp(a, s) || !strcmp(a, l))
		if (IS("-e", "--")) {
			if (i + 1 < argc) cmd = argv + i + 1;
			else die("-e needs a program to run");
			break;
		}
		if (IS("-c", "--config")) opt_config = arg(argc, argv, &i);
		else if (IS("-t", "--title") || IS("-T", "-T")) first_title = arg(argc, argv, &i);
		else if (IS("-d", "--directory")) opt_dir = arg(argc, argv, &i);
		else if (IS("--class", "--class")) win_class = arg(argc, argv, &i);
		else if (IS("-o", "-o")) arg(argc, argv, &i);
		else if (IS("--backend", "--backend")) opt_backend = arg(argc, argv, &i);
		else if (IS("--hold", "--hold")) ;
		else if (IS("--check", "--check")) *check = 1;
		else if (IS("--print-config", "--print-config")) {
			size_t n;
			const char *s = config_text(&n);
			fwrite(s, 1, n, stdout);
			exit(0);
		} else if (IS("--modules", "--modules")) {
			list_modules();
			exit(0);
		} else if (IS("-v", "--version")) {
			puts("mote " MOTE_VERSION);
			exit(0);
		} else if (IS("-h", "--help")) {
			usage();
			exit(0);
		} else die("unknown option %s; see mote --help", a);
	}
	return cmd;
}

static void pick_backend(void)
{
	EACH_BACKEND(b)
		if (opt_backend ? !strcmp(b->name, opt_backend) : b->usable()) {
			B = b;
			return;
		}
	if (opt_backend) die("no display called %s; see mote --modules", opt_backend);
	char names[64] = "";
	EACH_BACKEND(b) snprintf(names + strlen(names), sizeof names - strlen(names), " %s", b->name);
	die("no display found. This copy of mote can use:%s (see modules.mk)", *names ? names : " none");
}

/* -------------------------------------------------------------------- loop */

static int until(u32 when, u32 now, int timeout) /* the shorter wait */
{
	int d = MAX((int)(when - now), 0);
	return timeout < 0 ? d : MIN(d, timeout);
}

static void shell_done(void)
{
	char b[96];
	int n;
	if (finished) return;
	/* A program that could not be started should not just vanish. */
	if (!hold && !(exit_status == 127 && now_ms() - started < 2000)) exit(exit_status);
	n = snprintf(b, sizeof b, "\r\n\033[0;33m[finished with status %d; press any key to close]\033[0m",
		     exit_status);
	vt_feed((const u8 *)b, n);
	finished = 1;
	close(pty_fd);
	pty_fd = -1;
}

static void loop(int display)
{
	static u8 buf[4096]; /* the kernel never hands out more than this at once */
	u32 dirty_since = 0, sync_since = 0;
	char was_dirty = 0, was_sync = 0, hung = 0;
	u32 hung_at = 0;
	sigset_t block, during;

	sigemptyset(&block);
	sigaddset(&block, SIGCHLD);
	sigprocmask(SIG_BLOCK, &block, &during);
	sigdelset(&during, SIGCHLD);

	for (;;) {
		struct pollfd p[2 + LEN(watched)];
		int n = 2, wait = -1, pending, more = 0;
		u32 now = now_ms();

		if (T.watch_hit) {
			T.watch_hit = 0;
			EACH_MODULE(m) if (m->changed) m->changed();
		}

		/* Decide whether to paint now or to collect more changes first. */
		if (!T.dirty) was_dirty = 0;
		else if (!was_dirty) was_dirty = 1, dirty_since = now;
		if (!(T.mode & M_SYNC)) was_sync = 0;
		else if (!was_sync) was_sync = 1, sync_since = now;
		else if (now - sync_since > 150) T.mode &= ~M_SYNC;
		if (was_dirty) {
			if (T.mode & M_SYNC) wait = until(sync_since + 151, now, wait);
			else wait = until(dirty_since + 2, now, wait);
		}
		if (wake_set) wait = until(wake_time, now, wait);
		if (blink_ms && T.focused && T.mode & M_SHOWCURSOR && !finished)
			wait = until(blink_at, now, wait);
		if (was_dirty && !B->ready()) wait = wake_set ? until(wake_time, now, -1) : -1;

		if (hung && now - hung_at >= 100) hung = 0;
		if (hung) wait = until(hung_at + 100, now, wait);

		pending = B->flush();
		p[0] = (struct pollfd){ .fd = display, .events = POLLIN };
		p[1] = (struct pollfd){ .fd = hung ? -1 : pty_fd, .events = POLLIN };
		if (pty_fd >= 0 && pty_flush()) p[1].events |= POLLOUT;
		for (int i = 0; i < LEN(watched); i++)
			if (watched[i].fn)
				p[n++] = (struct pollfd){ .fd = watched[i].fd, .events = POLLIN };

		struct timespec ts = { wait / 1000, wait % 1000 * 1000000L };
		if (ppoll(p, n, pending ? &(struct timespec){ 0 } : wait < 0 ? NULL : &ts, &during) < 0) {
			if (errno != EINTR) die("poll: %s", strerror(errno));
			for (int i = 0; i < n; i++) p[i].revents = 0;
		}

		if (pending || p[0].revents) B->events();
		for (int i = 2; i < n; i++)
			for (int k = 0; p[i].revents && k < LEN(watched); k++)
				if (watched[k].fn && watched[k].fd == p[i].fd) {
					watched[k].fn(p[i].fd);
					break;
				}

		now = now_ms();
		if (pty_fd >= 0 && p[1].fd == pty_fd && p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
			/* Read on while there is more, but keep the window alive. */
			ssize_t r = 0;
			for (int i = 0; i < 64; i++) {
				r = read(pty_fd, buf, sizeof buf);
				if (r <= 0) break;
				vt_feed(buf, r);
				if (now_ms() - now >= FRAME_MS / 2) break;
			}
			more = r > 0;
			/* Every program let go of the terminal. That stays "readable"
			 * for ever, so look away until the shell has ended. */
			if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
				hung = 1;
				hung_at = now;
			}
		}
		if (child_event) {
			child_event = 0;
			int done = pty_exited(&exit_status);
			if (pty_fd >= 0 && done) {
				ssize_t r;
				while ((r = read(pty_fd, buf, sizeof buf)) > 0) vt_feed(buf, r);
				shell_done();
			}
		}

		now = now_ms();
		if (wake_set && (int)(now - wake_time) >= 0) {
			wake_set = 0;
			EACH_MODULE(m) if (m->tick) m->tick();
			if (B->tick) B->tick();
		}
		if (blink_ms && T.focused && !finished && (int)(now - blink_at) >= 0) {
			T.blink_off = !T.blink_off;
			T.dirty = 1;
			blink_at = now + blink_ms;
		}
		if (T.dirty && !was_dirty) was_dirty = 1, dirty_since = now;
		if (T.dirty && !(T.mode & M_SYNC) && B->ready()
		    && now - dirty_since >= (more ? FRAME_MS : 2)) {
			if (T.watch_hit) continue;
			render();
		}
	}
}

/* Starting up took more stack than anything later on will. */
static void trim_stack(void)
{
	char here;
	uintptr_t page = (uintptr_t)&here & ~4095ul;
	madvise((void *)(page - 17 * 4096), 16 * 4096, MADV_DONTNEED);
}

int main(int argc, char **argv)
{
	int check = 0, display;
	char **cmd;
	struct sigaction sa = { .sa_handler = on_signal };

	main_argv = argv;
	cmd = parse_args(argc, argv, &check);
	EACH_MODULE(m) if (m->history) H = m->history;
	config_checking = check;
	config_load(opt_config);
	for (int i = 1; i < main_opts; i++) {
		if (!strcmp(argv[i], "-o")) config_arg(argv[++i], opt_config);
		else if (!strcmp(argv[i], "--hold")) hold = 1;
		else if (argv[i][0] == '-' && !strchr("vh", argv[i][1]) && strcmp(argv[i], "--check")) i++;
	}
	if (check) {
		font_check();
		if (config_errors(NULL)) return 1;
		const char *file = opt_config ? opt_config : config_path();
		printf(access(file, R_OK) ? "no problems found\n" : "no problems found in %s\n", file);
		return 0;
	}
	EACH_MODULE(m) if (m->init) m->init();
	colors_reset(-1);
	first_size = font_size;

	pick_backend();
	display = B->open();
	font_load();
	grid_resize(start_cols, start_rows);
	pad_x = pad_y = scaled_padding();
	win_w = T.cols * cell_w + 2 * pad_x;
	win_h = T.rows * cell_h + 2 * pad_y;
	vt_reset();

	sigaction(SIGCHLD, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	win_class = clean_text(win_class, strlen(win_class));
	first_title = clean_text(first_title, strlen(first_title));
	B->map(win_w, win_h);
	B->title(first_title);
	config_errors(show_problem);
	pty_open(cmd, opt_dir);
	started = now_ms();
	show_cursor();
	trim_stack();
	loop(display);
	return 0;
}
