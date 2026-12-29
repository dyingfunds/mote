#!/bin/sh
# Installs or updates mote for the current user. No password needed.
#   curl -fsSL https://raw.githubusercontent.com/dyingfunds/mote/main/install.sh | sh
set -eu

main() {
	repo=https://github.com/dyingfunds/mote
	bin=$HOME/.local/bin
	conf=${XDG_CONFIG_HOME:-$HOME/.config}/mote
	apps=$HOME/.local/share/applications
	tmp=$(mktemp -d)
	trap 'rm -rf "$tmp"' EXIT

	if [ "$(uname -m)" = x86_64 ]; then
		echo "Downloading mote..."
		get "$repo/releases/download/latest/mote-linux-x86_64.tar.gz" > "$tmp/mote.tar.gz"
		tar -xzf "$tmp/mote.tar.gz" -C "$tmp"
	else # no ready-made program for this processor
		echo "Building mote (needs make and gcc)..."
		get "$repo/archive/refs/heads/main.tar.gz" > "$tmp/src.tar.gz"
		mkdir "$tmp/src" "$tmp/mote"
		tar -xzf "$tmp/src.tar.gz" -C "$tmp/src" --strip-components=1
		make -C "$tmp/src" > /dev/null
		cp -r "$tmp/src/mote" "$tmp/src/config/mote.desktop" "$tmp/src/config/themes" "$tmp/mote/"
	fi
	"$tmp/mote/mote" --version > /dev/null

	mkdir -p "$bin" "$apps" "$conf/themes"
	cp "$tmp/mote/mote" "$bin/mote.new"
	chmod 755 "$bin/mote.new"
	mv "$bin/mote.new" "$bin/mote" # open windows keep running
	sed "s|^Exec=.*|Exec=\"$bin/mote\"|" "$tmp/mote/mote.desktop" > "$apps/mote.desktop"
	for t in "$tmp"/mote/themes/*; do
		[ -e "$conf/themes/${t##*/}" ] || cp "$t" "$conf/themes/"
	done
	if [ -e "$conf/config" ]; then
		echo "Done. Your settings in $conf/config were kept."
	else
		"$bin/mote" --print-config > "$conf/config"
		echo "Done. The settings are in $conf/config"
	fi
	case ":$PATH:" in
	*":$bin:"*) echo "Start it with: mote" ;;
	*) echo "Start it with: $bin/mote (after logging in again, just mote)" ;;
	esac
}

get() {
	if command -v curl > /dev/null; then curl -fsSL "$1"
	elif command -v wget > /dev/null; then wget -qO- "$1"
	else echo "This needs curl or wget." >&2; exit 1
	fi
}

main # at the end, so that half a download does nothing
