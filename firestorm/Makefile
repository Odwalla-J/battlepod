# firestorm-shim: a 32-bit ddraw.dll for Firestorm's MW4.exe.
# Needs MSYS2's i686 toolchain (pacman -S mingw-w64-i686-gcc).
CC      := /c/msys64/mingw32/bin/gcc
CFLAGS  := -O2 -Wall -Wno-unused-parameter
BUILD   := build
# Where `make install` copies the DLL: a working copy of the game, never the original.
GAME    ?= ../../firestorm-run/MW4
# Where `make package` lays out a copy that starts from Firestorm.exe (tools/package.py).
DEST    ?= $(BUILD)/package

# Windows toolchains inherit a TMP that may not be writable; keep scratch local.
export TMPDIR := $(CURDIR)/$(BUILD)/tmp
export TMP    := $(TMPDIR)
export TEMP   := $(TMPDIR)

all: $(BUILD)/ddraw.dll $(BUILD)/fsrun.exe $(BUILD)/Firestorm.exe $(BUILD)/texbc.exe

$(BUILD)/ddraw.dll: src/ddraw.c src/d3dprobe.c src/r11.c src/r11tex.c src/bcenc.h src/r11grass.c src/r11radar.c src/r11flip.c src/r11lamps.c src/mw4addr.h src/conapi.c src/gditext.c src/mlrprobe.c src/mlr.c src/mfdstream.c src/mfdstream.h src/ddraw.def | $(BUILD)/tmp
	$(CC) $(CFLAGS) -shared -static-libgcc -o $@ src/ddraw.c src/mfdstream.c src/ddraw.def -ldxguid -ld3d11 -ldxgi -lwindowscodecs -lole32 -luuid -lgdi32 -luser32 -lws2_32 -lwinmm

# The MFD stream's encoder alone, and the tests that hold it to the Python
# reference (tools/test_mfdstream.py, which needs only Python).
$(BUILD)/streamtest.exe: tests/streamtest.c src/mfdstream.c src/mfdstream.h | $(BUILD)/tmp
	$(CC) $(CFLAGS) -static-libgcc -o $@ tests/streamtest.c src/mfdstream.c

test: $(BUILD)/streamtest.exe
	python ../tools/test_mfdstream.py

# Ultimate's HD pictures compressed for the card ahead of time (BC1/BC3 DDS files the shim draws instead).
$(BUILD)/texbc.exe: src/texbc.c src/bcenc.h | $(BUILD)/tmp
	$(CC) $(CFLAGS) -static-libgcc -o $@ src/texbc.c -lwindowscodecs -lole32 -luuid

$(BUILD)/fsrun.exe: src/fsrun.c | $(BUILD)/tmp
	$(CC) $(CFLAGS) -static-libgcc -o $@ src/fsrun.c

$(BUILD)/Firestorm.exe: src/firestorm.c | $(BUILD)/tmp
	$(CC) $(CFLAGS) -mwindows -static-libgcc -o $@ src/firestorm.c

package: all
	python tools/package.py --game "$(GAME)" --dest "$(DEST)"

$(BUILD)/tmp:
	mkdir -p $(BUILD)/tmp

install: $(BUILD)/ddraw.dll $(BUILD)/fsrun.exe
	cp $(BUILD)/ddraw.dll $(BUILD)/fsrun.exe "$(GAME)/"

uninstall:
	rm -f "$(GAME)/ddraw.dll" "$(GAME)/fsrun.exe"

clean:
	rm -rf $(BUILD)

.PHONY: all install uninstall clean test package
