# rp4shim: a 32-bit dinput8.dll for Red Planet 4.11's rpl4opt.exe - the
# pod's Remote I/O board, answered in-process, fed by the keyboard and USB
# controllers. Needs MSYS2's i686 toolchain, as ../firestorm does.
CC      := /c/msys64/mingw32/bin/gcc
CFLAGS  := -O2 -Wall -Wno-unused-parameter
BUILD   := build
GAME    ?= ../../FirestormPlay/rp4/game

export TMPDIR := $(CURDIR)/$(BUILD)/tmp
export TMP    := $(TMPDIR)
export TEMP   := $(TMPDIR)

all: $(BUILD)/dinput8.dll

$(BUILD)/dinput8.dll: src/dinput8.c src/displays.h src/dinput8.def ../firestorm/src/mfdstream.c | $(BUILD)/tmp
	$(CC) $(CFLAGS) -shared -static-libgcc -o $@ src/dinput8.c ../firestorm/src/mfdstream.c src/dinput8.def -lwinmm -luser32 -ladvapi32 -lgdi32 -lws2_32

$(BUILD)/tmp:
	mkdir -p $(BUILD)/tmp

install: $(BUILD)/dinput8.dll
	cp $(BUILD)/dinput8.dll "$(GAME)/"

clean:
	rm -rf $(BUILD)

.PHONY: all install clean
