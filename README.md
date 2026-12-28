<img src="docs/logo.png" width="128" alt="mote logo">

# mote

A very small terminal emulator for Linux, for X11 and Wayland, written in C
without any libraries.

## Install

```bash
make && make install
```

This needs `make` and either `musl-gcc` (package `musl-tools`; smallest result)
or `gcc`. It installs to `~/.local/bin`, so no password is needed. Use
`sudo make install PREFIX=/usr/local` for everyone on the computer; each person
then gets their own settings file with
`mkdir -p ~/.config/mote && mote --print-config > ~/.config/mote/config`.

If the shell does not find `mote`, `~/.local/bin` is missing from your `PATH`.
Logging out and in again often fixes that; `~/.local/bin/mote` always works.

`make uninstall` removes the program and its menu entry and keeps your settings.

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
