/* util.c - memory, messages, time, UTF-8 and character widths. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "mote.h"
#include "gen/width.h"
#include "gen/marks.h"

void die(const char *fmt, ...)
{
	va_list ap;
	fputs("mote: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p) die("out of memory");
	return p;
}

void *xmalloc(size_t n)
{
	return xrealloc(NULL, n);
}

void *xcalloc(size_t n, size_t size)
{
	void *p = calloc(n ? n : 1, size);
	if (!p) die("out of memory");
	return p;
}

char *xstrdup(const char *s)
{
	size_t n = strlen(s) + 1;
	return memcpy(xmalloc(n), s, n);
}

u32 now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u32)(t.tv_sec * 1000u + t.tv_nsec / 1000000);
}

int utf8_put(char *s, u32 c)
{
	if (c < 0x80) {
		s[0] = c;
		return 1;
	}
	if (c < 0x800) {
		s[0] = 0xc0 | c >> 6;
		s[1] = 0x80 | (c & 63);
		return 2;
	}
	if (c < 0x10000) {
		s[0] = 0xe0 | c >> 12;
		s[1] = 0x80 | (c >> 6 & 63);
		s[2] = 0x80 | (c & 63);
		return 3;
	}
	s[0] = 0xf0 | c >> 18;
	s[1] = 0x80 | (c >> 12 & 63);
	s[2] = 0x80 | (c >> 6 & 63);
	s[3] = 0x80 | (c & 63);
	return 4;
}

/* Decode one character and advance. Bad bytes come back as U+FFFD. */
u32 utf8_get(const char **sp, const char *end)
{
	const u8 *s = (const u8 *)*sp;
	u32 c = *s++, min;
	int n;
	*sp = (const char *)s;
	if (c < 0x80) return c;
	if (c >= 0xc2 && c < 0xe0) n = 1, c &= 31, min = 0x80;
	else if (c >= 0xe0 && c < 0xf0) n = 2, c &= 15, min = 0x800;
	else if (c >= 0xf0 && c < 0xf5) n = 3, c &= 7, min = 0x10000;
	else return 0xfffd;
	for (; n; n--) {
		if ((const char *)s == end || (*s & 0xc0) != 0x80) return 0xfffd;
		c = c << 6 | (*s++ & 63);
		*sp = (const char *)s;
	}
	return c < min || c > 0x10ffff || (c >= 0xd800 && c < 0xe000) ? 0xfffd : c;
}

static int in16(const u16 (*t)[2], int n, u32 c)
{
	int a = 0, b = n - 1;
	while (a <= b) {
		int m = (a + b) / 2;
		if (c < t[m][0]) b = m - 1;
		else if (c > t[m][1]) a = m + 1;
		else return 1;
	}
	return 0;
}

static int in32(const u32 (*t)[2], int n, u32 c)
{
	int a = 0, b = n - 1;
	while (a <= b) {
		int m = (a + b) / 2;
		if (c < t[m][0]) b = m - 1;
		else if (c > t[m][1]) a = m + 1;
		else return 1;
	}
	return 0;
}

/* Columns a character takes: 0, 1 or 2. */
int cwidth(u32 c)
{
	if (c < 0x300) return 1;
	if (c < 0x10000) {
		if (in16(zero16, LEN(zero16), c)) return 0;
		return c >= 0x1100 && in16(wide16, LEN(wide16), c) ? 2 : 1;
	}
	if (in32(zero32, LEN(zero32), c)) return 0;
	return in32(wide32, LEN(wide32), c) ? 2 : 1;
}

u32 compose(u32 cp, u32 mark)
{
	int a = 0, b = LEN(pairs) - 1;
	while (a <= b) {
		int m = (a + b) / 2;
		const unsigned short *p = pairs[m];
		if (p[0] == cp && p[1] == mark) return p[2];
		if (p[0] < cp || (p[0] == cp && p[1] < mark)) a = m + 1;
		else b = m - 1;
	}
	return 0;
}
