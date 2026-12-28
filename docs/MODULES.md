# Changing mote

Everything is built from small files, and [modules.mk](../modules.mk) decides
which of them go into the program. Turn a line off there, run `make`, and that
part is gone: no code, no memory, no settings.

| Where | What |
|---|---|
| `src/*.c` | the core: escape codes, screen, fonts, painting, keys, config |
| `src/modules/*.c` | optional features, one file each |
| `src/backends/*.c` | displays: X11 and Wayland |
| `src/mote.h` | every interface, with comments. Read this first |
| `config/config` | the default settings, built into the program |

## Write a module

A module is one file. This one adds an action that types the date. Save it as
`src/modules/date.c`:

```c
#include <stdio.h>
#include <time.h>
#include "../mote.h"

static char *format;

static void type_date(const char *arg)
{
	char s[64];
	time_t now = time(NULL);
	(void)arg;
	type_text(s, strftime(s, sizeof s, format ? format : "%Y-%m-%d", localtime(&now)));
}

static const struct option options[] = {   /* new settings */
	{ "date", "format", T_STR, &format },
	{ 0 }
};
static const struct action actions[] = {   /* new names for [keys] */
	{ "type_date", type_date },
	{ 0 }
};

MODULE(date) {
	.name = "date",
	.options = options,
	.actions = actions,
};
```

Add `MODULES += date` to `modules.mk`, run `make`, and put this in your config:

```ini
[date]
format = %d.%m.%Y

[keys]
ctrl+shift+d = type_date
```

No other file has to change.

## Settings

The type of an option says what its pointer points to:

| Type | Variable | In the config |
|---|---|---|
| `T_INT` | `int` | a whole number |
| `T_FLOAT` | `float` | a number |
| `T_BOOL` | `int` | yes or no |
| `T_STR` | `char *` | text |
| `T_PATH` | `char *` | a file; `~/` works, and so do paths relative to the config file |
| `T_COLOR` | `u32` | a color such as `#1e1e2e` or `red` |
| `T_FN` | none | your function `fn(name, value)` decides |

Two numbers after the variable set the smallest and largest value. For defaults,
give the variable a value, or add the setting to `config/config`, which is built
in and read first. In a `T_FN` function return 1 if all is well, or
`return refuse("what is wrong")`; the user then sees that with the line number.

## What a module can do

Fill in only the fields you need; they are all explained in `struct module` in
`src/mote.h`.

| Field | Use |
|---|---|
| `options`, `actions` | add settings and things that keys can do |
| `init` | run once after the config was read |
| `key`, `mouse` | see input first; return 1 to keep it from everyone else |
| `mods` | Ctrl, Shift, Alt or Super went up or down |
| `paint` | change how a row looks before it is drawn |
| `glyph` | draw a character by hand |
| `outline` | read another font format |
| `osc` | handle an OSC escape sequence |
| `history` | store lines that leave the screen |
| `tick` | called after `wake_in(milliseconds)` |

Handy functions: `type_text` (send to the program), `line_at` (read any line),
`damage_all` (repaint), `spawn` (start a program; returns 0 or the error),
`watch_fd` (wait for a file).

Good to know:

- If two modules want the same mouse click or key, the one listed first in
  `modules.mk` gets it. Whoever takes a click also gets the rest of that drag.
- `mouse` is also called with the type `LEAVE` when the pointer left the window.
- `tick` runs for every module when any of them called `wake_in`, so check
  whether it is your turn.
- `paint` gets a copy of the row. Changing it changes only what is shown.
- A cell holds colors as small numbers. `color_rgb(0xff8000)` makes one from any
  color. Between `tables_hold(1)` and `tables_hold(0)` the numbers in cells you
  keep outside the screen stay valid.

## Another display

A display is a `struct backend`: open a window, fill rectangles, draw glyphs,
report input. `tests/screen.c` has the smallest possible one, which draws
nothing and is used for testing.

## After a change

`make test` runs the tests with memory checks. `python3 tests/fuzz.py 500` throws random
input at the terminal. `make debug` builds `./mote-debug`, which stops with an
explanation at the first memory error.
