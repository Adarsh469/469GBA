CC ?= cc
PYTHON ?= python3
CFLAGS ?= -O2
WARNINGS = -std=c11 -Wall -Wextra -Wpedantic -Werror
CORE = save.c video.c audio.c timing.c bios.c gba.c cpu.c bus.c display.c cartridge.c
HEADERS = gba.h internal.h

.PHONY: all test test-desktop demo-rom clean
all: gba469

gba469: desktop.c $(CORE) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) $$(pkg-config --cflags sdl2) $(LDFLAGS) -o $@ desktop.c $(CORE) $$(pkg-config --libs sdl2) $(LDLIBS)

tests: tests.c $(CORE) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) $(LDFLAGS) -o $@ tests.c $(CORE) $(LDLIBS)

demo.gba: demo.py
	$(PYTHON) demo.py $@

demo-rom: demo.gba

test: tests demo.gba
	./tests demo.gba

test-desktop: gba469
	$(PYTHON) desktop_tests.py ./gba469

clean:
	rm -f gba469 tests demo.gba
