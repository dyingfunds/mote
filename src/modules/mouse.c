/* mouse.c - tells programs such as vim, tmux or htop about the mouse. Hold
 * Shift to select text instead. */
#include <stdio.h>
#include "../mote.h"

static int alt_lines;
static int px = -1, py = -1, down;     /* button whose press was reported */

static void report(int code, const struct mouse *m, int release)
{
	char b[48];
	int n;
	code += (m->mods & SHIFT ? 4 : 0) + (m->mods & ALT ? 8 : 0) + (m->mods & CTRL ? 16 : 0);
	if (T.mode & M_MOUSE_SGR) {
		n = snprintf(b, sizeof b, "\033[<%d;%d;%d%c", code, m->x + 1, m->y + 1,
			     release ? 'm' : 'M');
	} else {
		if (m->x > 222 || m->y > 222) return;
		if (release) code = (code & ~3) | 3;
		n = snprintf(b, sizeof b, "\033[M%c%c%c", 32 + code, 33 + m->x, 33 + m->y);
	}
	pty_write(b, n);
}

static int code_of(int button)
{
	return button <= 3 ? button - 1 : button + 60;
}

static int mouse(struct mouse *m)
{
	int wheel = m->button >= 4;
	if (m->type == RELEASE && down && m->button == down) {
		down = 0;
		if (T.mode & M_MOUSE && !(T.mode & M_MOUSE_X10)) report(code_of(m->button), m, 1);
		return 1;
	}
	if (m->mods & SHIFT && !down) return 0;
	if (!(T.mode & M_MOUSE)) {
		/* Full-screen programs without mouse support scroll by arrow key. */
		if (m->type != PRESS || (m->button != 4 && m->button != 5)
		    || T.scr != &T.alt || !(T.mode & M_ALTSCROLL))
			return 0;
		for (int i = 0; i < alt_lines; i++) {
			char s[3] = { 27, T.mode & M_APPCURSOR ? 'O' : '[', m->button == 4 ? 'A' : 'B' };
			pty_write(s, 3);
		}
		return 1;
	}
	if (m->type == PRESS) {
		if (T.view) return 0;
		if (T.mode & M_MOUSE_X10) {
			struct mouse plain = *m;
			plain.mods = 0;
			if (!wheel) report(code_of(m->button), &plain, 0);
			return 1;
		}
		report(code_of(m->button), m, 0);
		if (!wheel) down = m->button;
		px = m->x;
		py = m->y;
		return 1;
	}
	if (m->type == MOVE) {
		if (m->x == px && m->y == py) return 1;
		px = m->x;
		py = m->y;
		if (T.mode & M_MOUSE_MOVE || (T.mode & M_MOUSE_DRAG && down))
			report(32 + (down ? code_of(down) : 3), m, 0);
		return down || T.mode & M_MOUSE_MOVE;
	}
	return 0;
}

static const struct option options[] = {
	{ "scroll", "wheel_in_programs", T_INT, &alt_lines, 0, 100 },
	{ 0 }
};

MODULE(mouse) {
	.name = "mouse",
	.options = options,
	.mouse = mouse,
};
