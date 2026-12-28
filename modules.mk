# modules.mk - what goes into your copy of mote.
#
# Put a # in front of a line to leave that part out, then run "make" again.
# What is left out is not in the program at all, so it costs no memory.
# To add your own: put my_thing.c in src/modules/ and add a line for it here
# (docs/MODULES.md shows how).
#
# When several modules want the same mouse click, the one listed first gets it.

# ---- displays: at least one ------------------------------------------------
BACKENDS += wayland      # Sway, GNOME, KDE and other Wayland desktops
BACKENDS += x11          # i3 and every other X11 desktop

# ---- features ----------------------------------------------------------------
MODULES += links         # Ctrl+click opens links
MODULES += mouse         # mouse support inside vim, tmux, htop...
MODULES += selection     # select, copy and paste
MODULES += scrollback    # scroll up to see old output
MODULES += box           # perfect lines, blocks and prompt arrows
MODULES += cff           # .otf fonts and Noto CJK
MODULES += compose       # dead keys and the Compose key (é, ñ, €)
