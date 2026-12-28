/* keys.c - key bindings, and what each key sends to the shell. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mote.h"
#include "gen/keysyms.h"

/* ---------------------------------------------------------------- keysyms */

u32 keysym_by_name(const char *s, int n)
{
	int a = 0, b = LEN(sym_values) - 1;
	while (a <= b) {
		int m = (a + b) / 2;
		const char *t = sym_names + sym_offsets[m];
		int c = strncmp(s, t, n);
		if (!c && t[n]) c = -1;
		if (!c) return sym_values[m];
		if (c < 0) b = m - 1;
		else a = m + 1;
	}
	if (n > 1 && n < 9 && s[0] == 'U') { /* U20AC */
		u32 v = 0;
		int i = 1;
		for (; i < n; i++) {
			int c = s[i] | 32;
			if (c >= '0' && c <= '9') v = v * 16 + c - '0';
			else if (c >= 'a' && c <= 'f') v = v * 16 + c - 'a' + 10;
			else break;
		}
		if (i == n && v < 0x110000) return v < 0x100 ? v : 0x1000000 | v;
	}
	if (n > 2 && s[0] == '0' && s[1] == 'x') return strtoul(s, NULL, 16);
	return 0;
}

u32 keysym_to_ucs(u32 s)
{
	int a = 0, b = LEN(sym_ucs) - 1;
	if ((s >= 0x20 && s < 0x7f) || (s >= 0xa0 && s < 0x100)) return s;
	if (s >= 0x1000100 && s < 0x1110000) return s - 0x1000000;
	if (s >= 0xffaa && s <= 0xffb9) return s - 0xff80; /* keypad * to 9 */
	if (s == 0xffbd) return '=';
	if (s == 0xff80) return ' ';
	while (a <= b) {
		int m = (a + b) / 2;
		if (s < sym_ucs[m][0]) b = m - 1;
		else if (s > sym_ucs[m][0]) a = m + 1;
		else return sym_ucs[m][1];
	}
	return 0;
}

int is_modifier(u32 s)
{
	return (s >= 0xffe1 && s <= 0xffee) || s == 0xff7e || s == 0xff7f || s == 0xff14
	       || (s >= 0xfe01 && s <= 0xfe13);
}

static u32 lower(u32 s)
{
	if ((s >= 'A' && s <= 'Z') || (s >= 0xc0 && s <= 0xde && s != 0xd7)) return s + 32;
	return s;
}

/* The capital of a letter, or 0 if it is none or a capital already. */
static u32 capital(u32 c)
{
	if ((c >= 'a' && c <= 'z') || (c >= 0xe0 && c <= 0xfe && c != 0xf7)) return c - 32;
	if (c == 0xff) return 0x178;
	if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e) || (c >= 0x4c1 && c <= 0x4ce))
		return c & 1 ? 0 : c - 1;
	if ((c >= 0x100 && c <= 0x177 && c != 0x131 && c != 0x138 && c != 0x149)
	    || (c >= 0x460 && c <= 0x481) || (c >= 0x48a && c <= 0x4bf) || (c >= 0x4d0 && c <= 0x52f)
	    || (c >= 0x1e00 && c <= 0x1e95) || (c >= 0x1ea0 && c <= 0x1eff))
		return c & 1 ? c - 1 : 0;
	if (c >= 0x3b1 && c <= 0x3cb && c != 0x3c2) return c - 32;
	if (c >= 0x3ad && c <= 0x3af) return c - 37;
	if (c == 0x3ac) return 0x386;
	if (c == 0x3cc) return 0x38c;
	if (c == 0x3cd || c == 0x3ce) return c - 63;
	if (c >= 0x430 && c <= 0x44f) return c - 32;
	if (c >= 0x450 && c <= 0x45f) return c - 80;
	if (c >= 0x561 && c <= 0x586) return c - 48;
	return 0;
}

static int is_letter(u32 s)
{
	return lower(s) != s || (s >= 'a' && s <= 'z') || (s >= 0xe0 && s < 0xff && s != 0xf7)
	       || (s >= 0x1a0 && s < 0x800) || s >= 0x1000000;
}

/* Which of the symbols on a key is meant. */
u32 key_pick(const struct levels *l, int shift, int caps, int num, int level3)
{
	const u32 *s = l->s;
	int i = !!shift;
	u32 c, up;
	if (s[1] >= 0xffaa && s[1] <= 0xffb9) i = num && !shift; /* the number pad */
	if (level3 && (s[2] || s[3])) s += 2;
	c = s[i] ? s[i] : s[0];
	if (!s[1] && i && (up = capital(keysym_to_ucs(c)))) /* capitals may be left to us */
		c = up < 0x100 ? up : 0x1000000 | up;
	if (!caps) return c;
	/* Caps Lock only does something to letters. Shift undoes it if the key
	 * has both the small and the capital one. */
	if (i && s[0] && capital(keysym_to_ucs(s[0])) == keysym_to_ucs(c)) return s[0];
	if ((up = capital(keysym_to_ucs(c)))) return up < 0x100 ? up : 0x1000000 | up;
	return c;
}

/* The bare key, for shortcuts: with a Greek or Russian layout, whatever a
 * layout with Latin letters has there. */
u32 key_base(const struct levels *now, const struct levels *const other[], int n)
{
	u32 s = now->s[0];
	if ((s && s < 0x80) || (s >= 0xfe00 && s < 0x10000)) return s;
	for (int i = 0; i < n; i++) if (other[i]->s[0] && other[i]->s[0] < 0x80) return other[i]->s[0];
	return s;
}

/* --------------------------------------------------------------- bindings */

struct binding {
	u32 sym;
	u8 mods;
	const struct action *act;
	char *arg;
};
static struct binding *binds;
static int nbinds;

static u32 key_named(const char *s)
{
	static const struct { const char *name; u32 sym; } nice[] = {
		{ "enter", 0xff0d }, { "return", 0xff0d }, { "esc", 0xff1b }, { "escape", 0xff1b },
		{ "backspace", 0xff08 }, { "tab", 0xff09 }, { "space", ' ' }, { "delete", 0xffff },
		{ "insert", 0xff63 }, { "home", 0xff50 }, { "end", 0xff57 }, { "left", 0xff51 },
		{ "up", 0xff52 }, { "right", 0xff53 }, { "down", 0xff54 }, { "pageup", 0xff55 },
		{ "pagedown", 0xff56 }, { "plus", '+' }, { "minus", '-' }, { "equal", '=' },
		{ "menu", 0xff67 }, { "print", 0xff61 }, { "pause", 0xff13 },
	};
	const char *p = s;
	u32 c = utf8_get(&p, s + strlen(s));
	if (!*p) return c < 0x100 ? lower(c) : 0x1000000 | c;
	for (int i = 0; i < LEN(nice); i++) if (!strcasecmp(s, nice[i].name)) return nice[i].sym;
	if ((*s | 32) == 'f' && s[1] >= '1' && s[1] <= '9' && strlen(s) < 4) {
		int n = atoi(s + 1);
		return n <= 24 ? 0xffbd + n : 0;
	}
	return keysym_by_name(s, strlen(s));
}

static const struct action *find_action(const char *name, int n, const char **close)
{
	const struct action *found = NULL;
	char want[32];
	int dist = n > 6 ? 4 : 3;
	snprintf(want, sizeof want, "%.*s", n, name);
#define LOOK(list) \
	for (const struct action *a = list; a && a->name; a++) { \
		int d = word_distance(want, a->name); \
		if (!d) found = a; \
		if (d < dist) dist = d, *close = a->name; \
	}
	LOOK(core_actions)
	EACH_MODULE(m) LOOK(m->actions)
#undef LOOK
	return found;
}

/* ctrl+shift+c = copy */
int binding_set(const char *key, const char *val)
{
	static const struct { const char *name; u8 mod; } mods[] = {
		{ "ctrl", CTRL }, { "control", CTRL }, { "shift", SHIFT }, { "alt", ALT },
		{ "super", SUPER }, { "win", SUPER }, { "mod1", ALT }, { "mod4", SUPER },
	};
	const struct action *act = NULL;
	const char *close = NULL, *all = key;
	u8 m = 0;
	u32 sym;
	int i, n;
	for (;;) { /* the last part may itself be '+' */
		const char *plus = strchr(key + 1, '+');
		if (!plus) break;
		n = plus - key;
		while (n && key[n - 1] == ' ') n--;
		for (i = 0; i < LEN(mods); i++)
			if ((int)strlen(mods[i].name) == n && !strncasecmp(key, mods[i].name, n)) break;
		if (i == LEN(mods))
			return refuse("I don't know the modifier \"%.*s\" in \"%s\"; there are ctrl, shift, "
				      "alt and super", n, key, all);
		m |= mods[i].mod;
		key = plus + 1 + strspn(plus + 1, " ");
		if (!*key) return refuse("the key is missing in \"%s\"", all);
	}
	if (!(sym = key_named(key))) {
		if (strchr(key + 1, '-'))
			return refuse("I don't know the key \"%s\"; keys are joined with +, like ctrl+shift+c", key);
		return refuse("I don't know the key \"%s\"", key);
	}

	n = strcspn(val, " ");
	const char *arg = val + n + strspn(val + n, " ");
	if (strcmp(val, "none")) {
		act = find_action(val, n, &close);
		if (!act && action_known(val, n)) return -1;
		if (!act && close) return refuse("there is no action \"%.*s\"; did you mean \"%s\"?", n, val, close);
		if (!act) return refuse("there is no action \"%.*s\"", n, val);
		if (!*arg && (!strcmp(act->name, "run") || !strcmp(act->name, "send")))
			return refuse("\"%s\" needs something to %s, like %s", act->name, act->name,
				      *act->name == 'r' ? "run firefox" : "send ls\\r");
	}
	for (i = 0; i < nbinds; i++) if (binds[i].sym == sym && binds[i].mods == m) break;
	if (i == nbinds) {
		if (!act) return 1;
		if (nbinds % 16 == 0) binds = xrealloc(binds, (nbinds + 16) * sizeof *binds);
		nbinds++;
	} else {
		free(binds[i].arg);
	}
	binds[i] = (struct binding){ sym, m, act, act && *arg ? xstrdup(arg) : NULL };
	return 1;
}

/* The number pad works like the keys it doubles. */
static u32 off_keypad(u32 s)
{
	static const u16 nav[] = { 0xff50, 0xff51, 0xff52, 0xff53, 0xff54, 0xff55,
				   0xff56, 0xff57, 0xff58, 0xff63, 0xffff };
	if (s >= 0xff95 && s <= 0xff9f) return nav[s - 0xff95];
	if (s >= 0xffaa && s <= 0xffb9) return s - 0xff80;
	return s == 0xff8d ? 0xff0d : s;
}

int binding_run(const struct key *k)
{
	u32 sym = lower(off_keypad(k->sym)), base = lower(off_keypad(k->base));
	for (int i = 0; i < nbinds; i++) {
		const struct binding *b = &binds[i];
		if (!b->act) continue;
		if ((b->mods == k->mods && (b->sym == sym || b->sym == base || b->sym == k->sym))
		    /* "ctrl+plus" should not need shift to be written down */
		    || (b->sym == sym && sym != base && !is_letter(sym)
			&& b->mods == (k->mods & ~SHIFT))) {
			b->act->fn(b->arg);
			return 1;
		}
	}
	return 0;
}

/* ------------------------------------------------------- what keys send */

static int put_num(char *o, int v)
{
	int n = 0;
	if (v > 9) o[n++] = '0' + v / 10;
	o[n++] = '0' + v % 10;
	return n;
}

int key_encode(const struct key *k, char *o)
{
	static const char fkeys[] = { 15, 17, 18, 19, 20, 21, 23, 24, 25, 26, 28, 29, 31, 32, 33, 34 };
	int mod = 1 + (k->mods & SHIFT) + (k->mods & ALT) + (k->mods & CTRL), n = 0, tilde = 0;
	int alt = k->mods & ALT, app = T.mode & M_APPCURSOR;
	u32 s = k->sym;
	char letter = 0;

	/* The keypad without Num Lock is a second set of cursor keys. */
	if (s >= 0xff95 && s <= 0xff9f) s = off_keypad(s);
	switch (s) {
	case 0xff08:
		if (alt) o[n++] = 27;
		o[n++] = k->mods & CTRL ? 8 : 0x7f;
		return n;
	case 0xff89: case 0xff09: case 0xfe20:
		if (s == 0xfe20 || k->mods & SHIFT) {
			memcpy(o, "\033[Z", 3);
			return 3;
		}
		if (alt) o[n++] = 27;
		o[n++] = '\t';
		return n;
	case 0xff8d:
		if (T.mode & M_APPKEYPAD) {
			memcpy(o, "\033OM", 3);
			return 3;
		}
		/* fall through */
	case 0xff0d: case 0xff0a:
		if (alt) o[n++] = 27;
		o[n++] = '\r';
		if (T.mode & M_CRLF) o[n++] = '\n';
		return n;
	case 0xff1b:
		if (alt) o[n++] = 27;
		o[n++] = 27;
		return n;
	case 0xff52: letter = 'A'; break;
	case 0xff54: letter = 'B'; break;
	case 0xff53: letter = 'C'; break;
	case 0xff51: letter = 'D'; break;
	case 0xff58: letter = 'E'; break;
	case 0xff57: letter = 'F'; break;
	case 0xff50: letter = 'H'; break;
	case 0xff63: tilde = 2; break;
	case 0xffff: tilde = 3; break;
	case 0xff55: tilde = 5; break;
	case 0xff56: tilde = 6; break;
	case 0xff67: tilde = 29; break; /* Menu */
	}
	if (s >= 0xff91 && s <= 0xff94) s = 0xffbe + s - 0xff91; /* keypad F1-F4 */
	if (s >= 0xffbe && s <= 0xffc1) {
		letter = 'P' + s - 0xffbe;
		app = 1;
	} else if (s >= 0xffc2 && s <= 0xffd1) {
		tilde = fkeys[s - 0xffc2];
	}
	if (letter || tilde) {
		o[n++] = 27;
		o[n++] = letter && mod == 1 && app ? 'O' : '[';
		if (tilde) n += put_num(o + n, tilde);
		else if (mod > 1) o[n++] = '1';
		if (mod > 1) {
			o[n++] = ';';
			n += put_num(o + n, mod);
		}
		o[n++] = letter ? letter : '~';
		return n;
	}

	u32 c = keysym_to_ucs(s);
	if (k->mods & CTRL) {
		u32 b = c < 0x80 ? c : keysym_to_ucs(k->base); /* other alphabets */
		int ctl = -1;
		if (s >= 0xffaa && s <= 0xffbd) b = 0; /* the number pad stays as it is */
		if (b >= '@' && b <= '~') ctl = b & 31;
		else if (b == ' ' || b == '2') ctl = 0;
		else if (b >= '3' && b <= '7') ctl = b - '3' + 27;
		else if (b == '8' || b == '?') ctl = 127;
		else if (b == '/') ctl = 31;
		if (ctl >= 0) c = ctl;
		else if (!c) return 0;
	} else if (!c) return 0;
	if (alt) o[n++] = 27;
	return n + utf8_put(o + n, c);
}
