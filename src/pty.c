/* pty.c - the shell and the pseudo terminal it runs in. */
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "mote.h"

int pty_fd = -1;
char *shell_program, *shell_term;
int shell_login;

static pid_t child;
static char own_shell;                 /* no program was asked for with -e */
static char *queue;                /* output the shell has not read yet */
static size_t qlen, qcap, qpos;

static const char *user_shell(void)
{
	struct passwd *pw;
	const char *s = shell_program ? shell_program : getenv("SHELL");
	if (s && *s) return s;
	pw = getpwuid(getuid());
	return pw && pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
}

static void default_signals(void)
{
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	signal(SIGCHLD, SIG_DFL);
	signal(SIGPIPE, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	signal(SIGQUIT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGALRM, SIG_DFL);
}

/* Splits a command from the config file into its words; "a b" is one word. A
 * file that exists is taken as a whole. `last` is added as another word. */
char **split_words(const char *s, const char *last)
{
	const char *home = getenv("HOME");
	int n = 0, tilde = home && s[0] == '~' && s[1] == '/', whole;
	char *all = xmalloc(strlen(s) + (tilde ? strlen(home) : 0) + 1), **v;
	sprintf(all, "%s%s", tilde ? home : "", s + tilde);
	v = xcalloc(strlen(all) / 2 + 3, sizeof *v);
	whole = strchr(all, '/') && !access(all, X_OK);
	s = all;
	while (*(s += strspn(s, " "))) {
		char *w = xmalloc(strlen(s) + 1), *o = w;
		int quoted = 0;
		for (; *s && (*s != ' ' || quoted || whole); s++)
			if (*s == '"' && !whole) quoted = !quoted;
			else *o++ = *s;
		*o = 0;
		v[n++] = w;
	}
	if (last) v[n++] = xstrdup(last);
	free(all);
	return v;
}

static void run_shell(char **argv, const char *dir, const char *tty)
{
	const char *prog = argv ? argv[0] : NULL;
	int fd;
	setsid();
	fd = open(tty, O_RDWR);
	if (fd < 0) _exit(127);
	ioctl(fd, TIOCSCTTY, 0);
	dup2(fd, 0);
	dup2(fd, 1);
	dup2(fd, 2);
	if (fd > 2) close(fd);
	default_signals();
	if (dir && chdir(dir)) fprintf(stderr, "mote: cannot enter %s\r\n", dir);
	setenv("TERM", shell_term ? shell_term : "xterm-256color", 1);
	setenv("COLORTERM", "truecolor", 1);
	setenv("TERM_PROGRAM", "mote", 1);
	setenv("TERM_PROGRAM_VERSION", MOTE_VERSION, 1);
	unsetenv("COLUMNS");
	unsetenv("LINES");
	unsetenv("TERMCAP");
	unsetenv("VTE_VERSION");
	if (!argv) {
		argv = split_words(user_shell(), NULL);
		prog = argv[0] ? argv[0] : "/bin/sh";
		const char *base = strrchr(prog, '/');
		base = base ? base + 1 : prog;
		char *name = xmalloc(strlen(base) + 2);
		sprintf(name, "%s%s", shell_login ? "-" : "", base);
		argv[0] = name;
	}
	execvp(prog, argv);
	fprintf(stderr, "mote: cannot run %s: %s\r\n", prog, strerror(errno));
	_exit(127);
}

int pty_open(char **argv, const char *dir)
{
	char name[64];
	struct termios t;
	int fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0 || grantpt(fd) || unlockpt(fd) || ptsname_r(fd, name, sizeof name))
		die("cannot open a pseudo terminal: %s", strerror(errno));
	if (!tcgetattr(fd, &t)) {
#ifdef IUTF8
		t.c_iflag |= IUTF8; /* backspace erases whole characters */
#endif
		t.c_cc[VERASE] = 0x7f;
		tcsetattr(fd, TCSANOW, &t);
	}
	pty_fd = fd;
	pty_size();
	own_shell = !argv;
	child = fork();
	if (child < 0) die("cannot start a process: %s", strerror(errno));
	if (!child) run_shell(argv, dir, name);
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	return fd;
}

void pty_size(void)
{
	struct winsize w = {
		.ws_row = T.rows, .ws_col = T.cols,
		.ws_xpixel = MIN(T.cols * cell_w, 65535),
		.ws_ypixel = MIN(T.rows * cell_h, 65535),
	};
	if (pty_fd >= 0) ioctl(pty_fd, TIOCSWINSZ, &w);
}

int pty_flush(void)
{
	while (qpos < qlen) {
		ssize_t n = write(pty_fd, queue + qpos, qlen - qpos);
		if (n < 0) {
			if (errno == EINTR) continue;
			if (errno == EAGAIN) return 1;
			qlen = qpos; /* the shell is gone */
			break;
		}
		qpos += n;
	}
	free(queue);
	queue = NULL;
	qlen = qpos = qcap = 0;
	return 0;
}

/* Never blocks: what the shell is not ready for waits in a queue. */
void pty_write(const void *s, size_t n)
{
	if (pty_fd < 0 || !n) return;
	if (!queue) {
		ssize_t k = write(pty_fd, s, n);
		if (k < 0 && errno != EAGAIN && errno != EINTR) return;
		k = MAX(k, 0);
		s = (const char *)s + k;
		n -= k;
		if (!n) return;
	}
	if (qpos) {
		memmove(queue, queue + qpos, qlen - qpos);
		qlen -= qpos;
		qpos = 0;
	}
	if (qlen + n > 64 << 20) return; /* nobody is reading; stop hoarding */
	if (qlen + n > qcap) queue = xrealloc(queue, qcap = MAX(qcap * 2, qlen + n));
	memcpy(queue + qlen, s, n);
	qlen += n;
}

int pty_exited(int *status)
{
	pid_t p;
	int st, done = 0;
	while ((p = waitpid(-1, &st, WNOHANG)) > 0)
		if (p == child) {
			*status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
			done = 1;
		}
	return done;
}

/* Is the shell itself reading the keyboard, not something it started? */
int shell_in_front(void)
{
	return own_shell && child > 0 && tcgetpgrp(pty_fd) == child;
}

/* The directory that the program in the terminal is in. */
void shell_dir(char *dir, size_t cap)
{
	char link[64];
	pid_t fg = tcgetpgrp(pty_fd);
	ssize_t n;
	snprintf(link, sizeof link, "/proc/%d/cwd", (int)(fg > 0 ? fg : child));
	n = readlink(link, dir, cap - 1);
	if (n < 0) { /* another user's program, such as sudo */
		snprintf(link, sizeof link, "/proc/%d/cwd", (int)child);
		n = readlink(link, dir, cap - 1);
	}
	if (n < 0) *dir = '.', n = 1;
	dir[n] = 0;
}

/* Start an unrelated program, optionally in the directory the shell is in. */
int spawn(char *const argv[], int in_shell_dir)
{
	char dir[1024];
	pid_t p;
	int report[2], err = 0;
	if (in_shell_dir) shell_dir(dir, sizeof dir);
	if (pipe2(report, O_CLOEXEC)) return errno;
	p = fork();
	if (p < 0) {
		err = errno;
		close(report[0]);
		close(report[1]);
		return err;
	}
	if (!p) {
		if (fork()) _exit(0);
		setsid();
		default_signals();
		if (in_shell_dir && chdir(dir)) { /* stay where we are */ }
		int fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2) close(fd);
		}
		execvp(argv[0], argv);
		err = errno;
		if (write(report[1], &err, sizeof err) < 0) { /* nobody to tell */ }
		_exit(127);
	}
	close(report[1]);
	waitpid(p, NULL, 0);
	/* Nothing arrives when it worked: exec closes the pipe. */
	if (read(report[0], &err, sizeof err) != sizeof err) err = 0;
	close(report[0]);
	return err;
}
