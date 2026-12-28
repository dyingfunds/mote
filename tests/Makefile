# Builds the terminal without a window, with every memory check gcc has.
MODULES = links mouse selection scrollback box cff compose
CC = gcc
CORE = vt grid colors render font raster sfnt keys config pty util
SRC = $(CORE:%=src/%.c) $(MODULES:%=src/modules/%.c)
CFLAGS = -std=gnu11 -g -O1 -Wall -Wextra -Wno-missing-field-initializers -D_GNU_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=undefined

all: screen
	./run.sh

screen: screen.c ../src/main.c $(SRC:%=../%) ../src/mote.h ../config/config
	cd .. && $(CC) $(CFLAGS) -Dmain=mote_main -c -o tests/main.o src/main.c
	cd .. && $(CC) $(CFLAGS) -o tests/$@ tests/screen.c tests/main.o $(SRC) -lm

clean:
	rm -f screen *.o tmp.conf
.PHONY: all clean
