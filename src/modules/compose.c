/* compose.c - dead keys and the Compose key.
 *
 * The rules come from ~/.XCompose or the system's Compose file. They are not
 * kept in memory: the file is searched when such a sequence is typed. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../mote.h"

static u32 seq[8];
static int nseq;
static char result[64];
static int nresult, longer;            /* exact match; start of a longer one */

#define SYSTEM "/usr/share/X11/locale/"
static char system_file[128];

static void search(const char *path, int depth);

static void include(const char *s, const char *end, int depth)
{
	char path[512];
	size_t n = 0;
	const char *home = getenv("HOME"), *q = memchr(s, '"', end - s);
	if (!q || depth > 3) return;
	for (s = q + 1; s < end && *s != '"' && n < sizeof path - 1; s++) {
		const char *add = NULL;
		if (*s == '%' && s + 1 < end) {
			s++;
			add = *s == 'H' ? home : *s == 'L' ? system_file
			      : *s == 'S' ? "/usr/share/X11/locale" : "%";
		}
		if (add) n += snprintf(path + n, sizeof path - n, "%s", add);
		else path[n++] = *s;
		if (n >= sizeof path) return;
	}
	path[n] = 0;
	search(path, depth + 1);
}

static void rule(const char *s, const char *end, int depth)
{
	int i = 0;
	while (s < end && (*s == ' ' || *s == '\t')) s++;
	if (end - s > 8 && !memcmp(s, "include ", 8)) {
		include(s, end, depth);
		return;
	}
	for (; s < end && *s == '<'; i++) {
		const char *close = memchr(s, '>', end - s);
		if (!close) return;
		if (i < nseq && keysym_by_name(s + 1, close - s - 1) != seq[i]) return;
		for (s = close + 1; s < end && (*s == ' ' || *s == '\t');) s++;
	}
	if (i < nseq || s >= end || *s != ':') return;
	if (i > nseq) {
		longer = 1;
		return;
	}
	if (!(s = memchr(s, '"', end - s))) return;
	for (nresult = 0, s++; s < end && *s != '"' && nresult < LEN(result); s++) {
		if (*s == '\\' && s + 1 < end) s++;
		result[nresult++] = *s;
	}
}

static void search(const char *path, int depth)
{
	struct stat st;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	char *map = MAP_FAILED;
	if (fd < 0) return;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0)
		map = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	for (const char *s = map, *end = map + st.st_size; s < end;) {
		const char *nl = memchr(s, '\n', end - s);
		if (!nl) nl = end;
		if (*s != '#' && *s != '\n') rule(s, nl, depth);
		s = nl + 1;
	}
	munmap(map, st.st_size);
}

/* Some countries have rules of their own, such as Brazil for the c cedilla. */
static void find_system_file(void)
{
	const char *l = getenv("LC_ALL");
	if (!l || !*l) l = getenv("LC_CTYPE");
	if (!l || !*l) l = getenv("LANG");
	snprintf(system_file, sizeof system_file, SYSTEM "%.*s.UTF-8/Compose",
		 l && !strchr(l, '/') ? (int)MIN(strcspn(l, ".@"), 32) : 0, l ? l : "");
	if (access(system_file, R_OK)) strcpy(system_file, SYSTEM "en_US.UTF-8/Compose");
}

static void look_up(void)
{
	char path[512];
	if (!*system_file) find_system_file();
	const char *home = getenv("HOME"), *own = getenv("XCOMPOSEFILE");
	nresult = longer = 0;
	if (own && *own) snprintf(path, sizeof path, "%s", own);
	else snprintf(path, sizeof path, "%s/.XCompose", home ? home : "");
	if (!access(path, R_OK)) search(path, 0);
	else search(system_file, 0);
}

static int key(struct key *k)
{
	int dead = (k->sym >= 0xfe50 && k->sym < 0xfea0) || k->sym == 0xff20;
	char buf[8];
	if (is_modifier(k->sym) || (!nseq && !dead)) return 0;
	if (nseq && (k->sym == 0xff1b || k->sym == 0xff08)) { /* Escape, Backspace */
		nseq = 0;
		return 1;
	}
	if (nseq == LEN(seq)) nseq = 0;
	seq[nseq++] = k->sym;
	look_up();
	if (longer) return 1;
	if (nresult) type_text(result, nresult);
	else if (nseq > 1 && !dead) { /* no such combination: just the letter */
		u32 c = keysym_to_ucs(k->sym);
		nseq = 0;
		if (!c || k->mods & (CTRL | ALT)) return 0;
		type_text(buf, utf8_put(buf, c));
	}
	nseq = 0;
	return 1;
}

MODULE(compose) {
	.name = "compose",
	.key = key,
};
