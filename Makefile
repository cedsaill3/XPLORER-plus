# XPLORER + - (c) 2026 cedsaill
# XPLORER + : le bootstrap (build/xplorer.elf), qui contient l'application compilee dans build/app.
# Passer par « bash build.sh » : il construit d'abord l'application, puis appelle ce Makefile.

SDK ?= $(HOME)/ps5-payload-sdk-full
CC  := $(SDK)/bin/prospero-clang
STRIP := $(SDK)/bin/prospero-strip
HB  := $(SDK)/target/user/homebrew

CFLAGS := -O2 -Wall -Wno-unused-parameter -Wno-format-truncation -D__PS5__ \
          -I$(HB)/include -Isrc -Igpl \
          -ffile-prefix-map=$(CURDIR)=. -ffile-prefix-map=$(SDK)=/sdk

APP_FILES := build/app/eboot.bin build/app/sce_module/libc.prx build/app/sce_sys/param.json build/app/sce_sys/icon0.png
SRCS := src/bootstrap.c src/i18n.c src/sha256.c gpl/elfldr.c gpl/pt.c

all: build/xplorer.elf

build/xplorer.elf: $(SRCS) src/xmtp.c src/xpc.c src/i18n.h src/version.h gpl/elfldr.h gpl/pt.h assets/fond.jpg assets/fond_mac.jpg assets/icones_windows.png assets/icones_mac.png $(APP_FILES)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(HB)/lib/libsqlite3.a \
	  $(HB)/lib/libarchive.a $(HB)/lib/liblzma.a $(HB)/lib/libbz2.a $(HB)/lib/libzstd.a $(HB)/lib/libz.a $(HB)/lib/libcrypto.a \
	  -lkernel_sys -lSceSystemService -lSceUserService -lSceAppInstUtil -lpthread
	$(STRIP) --strip-debug $@

clean:
	rm -rf build

.PHONY: all clean
