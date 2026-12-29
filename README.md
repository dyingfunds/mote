<img src="docs/logo.png" width="128" alt="mote logo">

# mote

A very small terminal emulator for Linux, for X11 and Wayland, written in C
without any libraries.

## Install

```bash
curl -fsSL https://raw.githubusercontent.com/dyingfunds/mote/main/install.sh | sh
```

That is all: no password, nothing to build, and it works on any Linux. Run it
again to update; your settings are kept.

For i3 or Sway, put this in your config:

```
bindsym $mod+Return exec ~/.local/bin/mote
```

## Settings

Edit `~/.config/mote/config`; every setting is explained in the file. New
windows use the changes. `mote --check` looks for mistakes, and a new window
also shows them, with the line number and often the name you meant. Themes are
in `~/.config/mote/themes`; the `include` line in the config picks one.

To try something without changing the file: `mote -o font.size=16`.

## Keys

| Key | Does |
|---|---|
| Ctrl+Shift+C / V | copy / paste |
| Select, then middle click | copy / paste without keys |
| Double / triple click | select a word / line |
| Ctrl+click | open a link |
| Shift+PageUp / PageDown, wheel | scroll |
| Shift+Home / End | oldest / newest line |
| Ctrl + / - / 0 | bigger / smaller / normal text |
| Ctrl+Shift+N | new window in the same directory |
| Shift+mouse | select text inside programs that use the mouse |

All of them can be changed under `[keys]`.

## Make it yours

To build it yourself, get the code and run `make && make install`. This needs
`make` and `gcc` (or `musl-gcc`, which makes it smaller). `make uninstall` removes
the program and its menu entry and keeps your settings.
`sudo make install PREFIX=/usr/local` installs it for everyone on the computer.

[modules.mk](modules.mk) switches features on and off, and
[docs/MODULES.md](docs/MODULES.md) shows how to write your own in one file.

## What it does not do

Tabs and splits (i3, Sway or tmux do that), images, ligatures, color emoji,
blinking text, right-to-left text, input methods for Chinese, Japanese or
Korean, and links hidden behind other text (OSC 8).

## Memory

On X11 the picture of the window stays in the X server, and mote needs about
0.3 MB. On Wayland a program has to paint its own picture: about 4 MB for a
1280x800 window, twice that while text is streaming past. mote gives it back
after a second without changes if the compositor allows it (`free_when_idle`),
and `half_memory` halves it at the price of less exact colors.

## License

[MIT](LICENSE)
