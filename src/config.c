/* config.c - reads the config file.
 *
 * The defaults are not written down in code: the commented config file that
 * ships with mote is built into the program and is read first, so what it says
 * is always true. The user's file is read second and overrides it. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "mote.h"

__asm__(".section .rodata\n"
	"default_config: .incbin \"config/config\"\n"
	"default_config_end: .byte 0\n"
	".previous\n");
extern const char default_config[], default_config_end[];

static char *errors[8];
static int nerrors, more_errors;
static char *path;
static char why[320];              /* what was wrong with the last setting */
static const char *reading;        /* the file being read, NULL for -o */
static int builtin;                /* reading the defaults */
int config_checking;               /* --check: print problems right away */

const char *config_text(size_t *n)
{
	*n = default_config_end - default_config;
	return default_config;
}

const char *config_path(void)
{
	const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
	if (!path) {
		size_t n = strlen(x && *x ? x : h ? h : "") + 32;
		path = xmalloc(n);
		if (x && *x) snprintf(path, n, "%s/mote/config", x);
		else snprintf(path, n, "%s/.config/mote/config", h ? h : "");
	}
	return path;
}

/* Problems are kept until there is a window to show them in. */
void problem(const char *fmt, ...)
{
	char buf[640];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	for (u8 *p = (u8 *)buf; *p; p++) /* a config file must not send escape codes */
		if (*p < ' ' || *p == 0x7f || (*p == 0xc2 && p[1] >= 0x80 && p[1] < 0xa0)) *p = '?';
	if (config_checking) puts(buf);
	if (config_checking || nerrors == LEN(errors)) more_errors++;
	else errors[nerrors++] = xstrdup(buf);
}

int config_errors(void (*show)(const char *line))
{
	int n = nerrors + more_errors;
	for (int i = 0; i < nerrors; i++) {
		show(errors[i]);
		free(errors[i]);
	}
	if (more_errors && show) show("(there are more problems; mote --check lists them all)");
	nerrors = more_errors = 0;
	return n;
}

int refuse(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(why, sizeof why, fmt, ap);
	va_end(ap);
	return 0;
}

/* ---------------------------------------------------------- helpful errors */

int word_distance(const char *a, const char *b) /* edits between two words */
{
	int d[32], la = strlen(a), lb = strlen(b);
	if (la > 30 || lb > 30) return 99;
	for (int j = 0; j <= lb; j++) d[j] = j;
	for (int i = 1; i <= la; i++) {
		int diag = d[0];
		d[0] = i;
		for (int j = 1; j <= lb; j++) {
			int up = d[j], v = diag + (a[i - 1] != b[j - 1]);
			v = MIN(v, up + 1);
			v = MIN(v, d[j - 1] + 1);
			d[j] = v;
			diag = up;
		}
	}
	return d[lb];
}

/* The default config names every setting there is, also those of modules that
 * were left out. This steps through it; start with *s = default_config. */
struct entry { char section[32], key[32]; const char *val; };

static int next_default(const char **s, struct entry *e)
{
	while (*s < default_config_end) {
		const char *l = *s, *nl = memchr(l, '\n', default_config_end - l);
		size_t n = (nl ? nl : default_config_end) - l, k;
		*s = l + n + 1;
		if (n && *l == '[') {
			k = strcspn(l + 1, "]");
			snprintf(e->section, sizeof e->section, "%.*s", (int)k, l + 1);
			*e->key = 0;
			return 1;
		}
		k = n ? strcspn(l, " \n") : 0;
		if (!k || *l == '#') continue;
		snprintf(e->key, sizeof e->key, "%.*s", (int)k, l);
		e->val = l + k + strspn(l + k, " =");
		return 1;
	}
	return 0;
}

/* Is it an action of a module that was left out? */
int action_known(const char *name, int n)
{
	const char *s = default_config, *p;
	struct entry e = { 0 };
	while (next_default(&s, &e))
		if (*e.key && !strcmp(e.section, "keys") && !strncmp(e.val, name, n) && e.val[n] == '\n')
			return 1;
	p = strstr(default_config, "# Other actions:"); /* the ones without a key */
	p = p ? strstr(p, name) : NULL;
	return p && memchr(name, '_', n) && strchr(" ,\n", p[n]);
}

static int no_such_setting(const char *section, const char *key)
{
	const char *s = default_config;
	struct entry e = { 0 }, best = { 0 };
	int dist = 3;
	if (!*section) return refuse("\"%s\" has to come after a [section] line", key);
	while (next_default(&s, &e)) {
		int d = *e.key ? word_distance(e.key, key) : 99, here = !strcmp(e.section, section);
		if (!d && here) return -1;
		if ((!d || here) && d < dist) dist = d, best = e;
	}
	if (dist == 3) return refuse("no setting called \"%s\" in [%s]", key, section);
	if (!dist) return refuse("\"%s\" belongs in [%s], not in [%s]", key, best.section, section);
	return refuse("no setting called \"%s\" in [%s]; did you mean \"%s\"?", key, section, best.key);
}

/* ---------------------------------------------------------------- settings */

/* Calls fn for every option there is until it returns nonzero. */
static const struct option *find(int (*fn)(const struct option *, const char *, const char *),
				 const char *section, const char *key)
{
	for (const struct option *o = core_options; o->section; o++)
		if (fn(o, section, key)) return o;
	EACH_MODULE(m)
		for (const struct option *o = m->options; o && o->section; o++)
			if (fn(o, section, key)) return o;
	EACH_BACKEND(b)
		for (const struct option *o = b->options; o && o->section; o++)
			if (fn(o, section, key)) return o;
	return NULL;
}

static int is_option(const struct option *o, const char *section, const char *key)
{
	return !strcmp(o->section, section) && (!strcmp(o->key, key) || !strcmp(o->key, "*"));
}

static int in_section(const struct option *o, const char *section, const char *key)
{
	(void)key;
	return !strcmp(o->section, section);
}

static int section_ok(const char *section)
{
	const char *s = default_config;
	struct entry e = { 0 };
	char best[32] = "";
	int dist = 3;
	if (find(in_section, section, NULL)) return 1;
	while (next_default(&s, &e)) {
		int d = word_distance(e.section, section);
		if (!d) return 1;
		if (d < dist) dist = d, strcpy(best, e.section);
	}
	if (*best) return refuse("there is no section called [%s]; did you mean [%s]?", section, best);
	return refuse("there is no section called [%s]", section);
}

static int parse_bool(const char *v)
{
	static const char *const yes[] = { "yes", "true", "on", "1" };
	static const char *const no[] = { "no", "false", "off", "0" };
	for (int i = 0; i < 4; i++) {
		if (!strcasecmp(v, yes[i])) return 1;
		if (!strcasecmp(v, no[i])) return 0;
	}
	return -1;
}

/* A path as seen from the file it is written in. */
static char *full_path(const char *name, const char *from)
{
	const char *home = getenv("HOME"), *slash = from ? strrchr(from, '/') : NULL;
	size_t cap = strlen(name) + (from ? strlen(from) : 0) + (home ? strlen(home) : 0) + 2;
	char *s = xmalloc(cap);
	if (!strncmp(name, "~/", 2) && home) snprintf(s, cap, "%s%s", home, name + 1);
	else if (*name != '/' && slash) snprintf(s, cap, "%.*s/%s", (int)(slash - from), from, name);
	else snprintf(s, cap, "%s", name);
	return s;
}

/* Returns 1 if set. 0 means that it is wrong, and `why` says what is. -1 means
 * that it belongs to a module that was left out. */
int config_set(const char *section, const char *key, const char *val)
{
	const struct option *o = find(is_option, section, key);
	char *end, **str;
	double v;
	int r;
	if (!o) return no_such_setting(section, key);
	switch (o->type) {
	case T_INT:
	case T_FLOAT:
		v = o->type == T_INT ? strtol(val, &end, 10) : strtod(val, &end);
		if (end == val || *end || !(v >= o->lo && v <= o->hi))
			return refuse("\"%s\" should be a %snumber from %g to %g, not \"%s\"", key,
				      o->type == T_INT ? "whole " : "", o->lo, o->hi, val);
		if (o->type == T_INT) *(int *)o->p = v;
		else *(float *)o->p = v;
		return 1;
	case T_BOOL:
		r = parse_bool(val);
		if (r < 0) return refuse("\"%s\" should be yes or no, not \"%s\"", key, val);
		*(int *)o->p = r;
		return 1;
	case T_COLOR:
		return color_parse(val, o->p) ? 1 : refuse(BAD_COLOR, key, val);
	case T_STR:
	case T_PATH:
		str = o->p;
		free(*str);
		if (!*val) *str = NULL;
		else if (o->type == T_PATH && strchr(val, '/')) *str = full_path(val, reading);
		else *str = xstrdup(val);
		return 1;
	default:
		*why = 0;
		r = o->fn(key, val);
		if (r < 0 && strcmp(section, "keys")) return no_such_setting(section, key);
		if (!r && !*why) refuse("I don't understand the value \"%s\" for \"%s\"", val, key);
		return r;
	}
}

static void set(const char *where, const char *section, const char *key, const char *val)
{
	int r = config_set(section, key, val);
	if (!r) problem("%s: %s", where, why);
	if (r < 0 && config_checking && !builtin)
		printf("%s: (note) \"%s = %s\" does nothing in this copy of mote; its module is "
		       "switched off in modules.mk\n", where, key, val);
}

/* ----------------------------------------------------------------- reading */

static char *trim(char *s)
{
	char *e = s + strlen(s);
	while (*s == ' ' || *s == '\t') s++;
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
	*e = 0;
	return s;
}

static char *value(char *s, int comments)
{
	size_t n = strlen(s);
	if (n >= 2 && *s == '"') {
		char *q = strrchr(s + 1, '"');
		if (q) {
			char *rest = trim(q + 1);
			if (!*rest || (*rest == '#' && comments)) {
				*q = 0;
				return s + 1;
			}
		}
	}
	/* " # " starts a comment; "#1e1e2e" is a colour. */
	for (char *p = s; comments && (p = strchr(p, '#')); p++)
		if ((p == s || p[-1] == ' ' || p[-1] == '\t')
		    && (!p[1] || p[1] == ' ' || p[1] == '\t')) {
			*p = 0;
			break;
		}
	return trim(s);
}

/* Upper case and - are fine in names, except for keys. */
static void tidy(char *s, int dashes)
{
	for (; *s; s++) {
		if (*s >= 'A' && *s <= 'Z') *s |= 32;
		if (*s == '-' && dashes) *s = '_';
	}
}

static void read_file(const char *name, const char *from, const char *where,
		      const char *section, int depth);

static void parse(const char *text, size_t len, const char *file, const char *in, int depth)
{
	char section[32], buf[1024], where[320];
	const char *end = text + len;
	int skip = 0; /* inside a section that does not exist */
	snprintf(section, sizeof section, "%s", in);
	for (int line = 1; text < end; line++) {
		const char *nl = memchr(text, '\n', end - text);
		size_t n = (nl ? nl : end) - text;
		reading = file;
		snprintf(where, sizeof where, "%s:%d", file, line);
		if (n >= sizeof buf) {
			problem("%s: this line is too long", where);
			n = 0;
		}
		memcpy(buf, text, n);
		buf[n] = 0;
		text = nl ? nl + 1 : end;
		if (line == 1 && !strncmp(buf, "\357\273\277", 3)) memmove(buf, buf + 3, n - 2);

		char *s = trim(buf), *eq, *key, *val;
		if (!*s || *s == '#' || *s == ';') continue;
		if (*s == '[') {
			char *close = strchr(s, ']');
			if (!close || close - s > (int)sizeof section) {
				problem("%s: a section should look like [name]", where);
				continue;
			}
			*close = 0;
			strcpy(section, trim(s + 1));
			tidy(section, 0);
			skip = !section_ok(section);
			if (skip) problem("%s: %s", where, why);
			continue;
		}
		/* A key binding may contain '=' itself: ctrl+= = font_bigger */
		eq = strstr(s, " = ");
		if (!eq) eq = strchr(s + 1, '=');
		else eq++;
		if (!eq) {
			if (!skip) problem("%s: expected \"name = value\", found \"%s\"", where, s);
			continue;
		}
		*eq = 0;
		key = trim(s);
		val = value(trim(eq + 1), 1);
		if (strcmp(section, "keys") || !strcasecmp(key, "include")) tidy(key, 1);
		if (!strcmp(key, "include")) read_file(val, file, where, section, depth + 1);
		else if (!skip) set(where, section, key, val);
	}
	reading = NULL;
}

/* Themes of a mote that was installed for everyone: PREFIX/share/mote */
static char *shared_file(const char *name)
{
	char exe[512];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
	char *s;
	for (int i = 0; i < 2; i++) while (n > 0 && exe[--n] != '/') ;
	if (n <= 0) return NULL;
	s = xmalloc(n + strlen(name) + 32);
	sprintf(s, "%.*s/share/mote/%s", (int)n, exe, name);
	return s;
}

/* `from` is the file that includes this one, `where` its name and line; both
 * are NULL for the main file. */
static void read_file(const char *name, const char *from, const char *where,
		      const char *section, int depth)
{
	char *file = full_path(name, from), *text;
	const char *bad = NULL;
	struct stat st = { 0 };
	int fd = open(file, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	ssize_t n;
	if (fd < 0 && errno == ENOENT && from && *name != '/' && *name != '~') {
		char *other = shared_file(name);
		fd = other ? open(other, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1;
		if (fd >= 0) free(file), file = other;
		else free(other), errno = ENOENT;
	}
	if (depth > 4) bad = "too many files include each other";
	else if (fd < 0 || fstat(fd, &st)) bad = strerror(errno);
	else if (S_ISDIR(st.st_mode)) bad = "it is a folder";
	else if (!S_ISREG(st.st_mode) && !S_ISCHR(st.st_mode)) bad = "it is not a normal file";
	else if (st.st_size > 1 << 20) bad = "it is larger than 1 MB";
	if (bad) {
		problem("%s%scannot read %s: %s", where ? where : "", where ? ": " : "", file, bad);
	} else {
		text = xmalloc(st.st_size + 1);
		n = read(fd, text, st.st_size);
		if (n > 0) parse(text, n, file, section, depth);
		free(text);
	}
	if (fd >= 0) close(fd);
	free(file);
}

void config_load(const char *file)
{
	builtin = 1;
	parse(default_config, default_config_end - default_config, "(built-in config)", "", 0);
	builtin = 0;
	if (file) read_file(file, NULL, NULL, "", 0);
	else if (!access(config_path(), F_OK)) read_file(config_path(), NULL, NULL, "", 0);
	else if (config_checking) printf("%s does not exist; the default settings are used\n", config_path());
}

/* -o section.key=value, and -o include=FILE */
void config_arg(const char *arg, const char *file)
{
	char *s = xstrdup(arg), where[128], *dot = strchr(s, '.'), *eq = strchr(s, '=');
	const char *section = s;
	snprintf(where, sizeof where, "-o %s", arg);
	if (eq && !strncasecmp(s, "include", eq - s) && eq - s == 7) {
		read_file(value(eq + 1, 0), file ? file : config_path(), where, "", 1);
		goto out;
	}
	if (dot && dot[1]) eq = strchr(dot + 2, '=');
	if (dot && eq && eq[-1] == '+' && eq[1] == '=') eq++; /* keys.ctrl+==... */
	if (!dot || !dot[1] || !eq) {
		problem("%s: this should look like section.key=value, for example -o font.size=14", where);
		goto out;
	}
	*dot = *eq = 0;
	tidy(s, 0);
	section = trim(s);
	dot = trim(dot + 1);
	if (strcmp(section, "keys")) tidy(dot, 1);
	if (!section_ok(section)) problem("%s: %s", where, why);
	else set(where, section, dot, value(trim(eq + 1), 0));
out:
	free(s);
}
