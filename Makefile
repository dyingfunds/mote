# make            build ./mote
# make install    put it in ~/.local, and the settings in ~/.config/mote
#                 (for everyone: sudo make install PREFIX=/usr/local)
# make uninstall  take the program out again; your settings stay
# make test       build with memory checks and run the tests
# make debug      build ./mote-debug, which stops at the first memory error
#
# What goes into the program is chosen in modules.mk.

include modules.mk

PREFIX ?= $(HOME)/.local
CONFIG ?= $(or $(XDG_CONFIG_HOME),$(HOME)/.config)/mote

# musl makes the smallest program. Without it the normal C library is used.
CC := $(or $(shell command -v musl-gcc),$(shell command -v gcc),cc)

WARN   = -Wall -Wextra -Wno-missing-field-initializers
CFLAGS = -std=gnu11 -Os $(WARN) -fno-asynchronous-unwind-tables -ffunction-sections \
         -fdata-sections -fno-math-errno -fstack-protector-strong
CPPFLAGS = -D_GNU_SOURCE
LDFLAGS = -static -s -Wl,--gc-sections -Wl,-z,noseparate-code -Wl,--build-id=none
LDLIBS = -lm

CORE = main vt grid colors render font raster sfnt keys config pty util
SRC  = $(CORE:%=src/%.c) $(BACKENDS:%=src/backends/%.c) $(MODULES:%=src/modules/%.c)
OBJ  = $(SRC:src/%.c=build/%.o)

ifeq ($(strip $(BACKENDS)),)
$(error modules.mk has no display left: switch on at least one BACKENDS line)
endif

mote: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

# Build everything again when the compiler or its options change.
HOW = $(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)
build/how: FORCE
	@mkdir -p build
	@echo '$(HOW)' | cmp -s - $@ || echo '$(HOW)' > $@

build/%.o: src/%.c src/mote.h Makefile build/how
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

mote $(OBJ): modules.mk
build/config.o: config/config
build/util.o: src/gen/width.h src/gen/marks.h
build/keys.o: src/gen/keysyms.h
build/modules/box.o: src/gen/box.h

install: mote
	install -Dm755 mote "$(DESTDIR)$(PREFIX)/bin/mote"
	install -d "$(DESTDIR)$(PREFIX)/share/applications"
	sed 's|^Exec=.*|Exec="$(PREFIX)/bin/mote"|' config/mote.desktop > "$(DESTDIR)$(PREFIX)/share/applications/mote.desktop"
	@case "$(DESTDIR)$(PREFIX)" in \
	"$(HOME)"/*) \
		mkdir -p "$(CONFIG)/themes"; \
		for t in config/themes/*; do \
			[ -e "$(CONFIG)/themes/$${t##*/}" ] || cp "$$t" "$(CONFIG)/themes/"; done; \
		if [ -e "$(CONFIG)/config" ]; then echo "keeping your $(CONFIG)/config"; \
		else cp config/config "$(CONFIG)/config"; echo "settings: $(CONFIG)/config"; fi; \
		case ":$$PATH:" in *":$(PREFIX)/bin:"*) ;; \
		*) echo "note: $(PREFIX)/bin is not in your PATH; start it as $(PREFIX)/bin/mote";; esac;; \
	*) install -d "$(DESTDIR)$(PREFIX)/share/mote/themes"; \
		install -m644 config/themes/* "$(DESTDIR)$(PREFIX)/share/mote/themes/"; \
		echo "Everyone can get a settings file to edit with:"; \
		echo "  mkdir -p ~/.config/mote && mote --print-config > ~/.config/mote/config";; \
	esac

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/mote" "$(DESTDIR)$(PREFIX)/share/applications/mote.desktop"
	@echo "Your settings in $(CONFIG) are still there."

test:
	$(MAKE) -C tests

debug:
	gcc $(CPPFLAGS) -std=gnu11 $(WARN) -g -O1 -fsanitize=address,undefined \
		-fno-sanitize-recover=undefined -o mote-debug $(SRC) $(LDLIBS)

clean:
	rm -rf build mote mote-debug
	$(MAKE) -C tests clean

# Only needed to update to newer Unicode or keyboard data.
generated:
	python3 tools/gen_width.py > src/gen/width.h
	python3 tools/gen_compose.py > src/gen/marks.h
	python3 tools/gen_box.py > src/gen/box.h
	python3 tools/gen_keysyms.py > src/gen/keysyms.h

.PHONY: FORCE install uninstall test debug clean generated
