# Readeck for Kindle
#
#   make kindle    cross-compile for FW 5.16.3+ (hard-float) with koxtoolchain's kindlehf
#                  (CROSS_TC defaults to arm-kindlehf-linux-gnueabihf, must be on PATH)
#   make dist      kindle + dist/readeck-kindle.zip (unzip into /mnt/us/extensions/)
#   make host      native build: app (runs on a fake framebuffer), CLI, typesetter check
#   make test      sync tests against the mock server (ASan/UBSan)
#   make ui-test   checks that our text looks as FBInk's does, then drives the real app on a fake Oasis screen, writes screenshots to build/shots
#   make real-test sync tests against a real Readeck in Docker (READECK_IMAGE= to pick a version)

CROSS_TC   ?= arm-kindlehf-linux-gnueabihf
FBINK_DIR  ?= third_party/FBInk
FBINK_REV  ?= bab62e9
CORE := src/json.c src/http.c src/store.c src/sync.c src/config.c src/html.c src/api.c src/search.c src/dict.c
APP  := src/main.c src/screens_lib.c src/screens_settings.c src/screens_reader.c src/ui.c src/gfx.c src/glyph.c src/input.c \
        src/device.c src/setupd.c src/typeset.c src/sha256.c third_party/qrcodegen/qrcodegen.c
CFLAGS ?= -O2
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-format-truncation
# GCC-only; Apple clang (macOS 'gcc') warns on it
CFLAGS += $(shell gcc -Werror -Wno-stringop-truncation -E -x c /dev/null >/dev/null 2>&1 && echo -Wno-stringop-truncation)
KINDLE_EXTRA := -Wno-stringop-truncation
# Release builds (CI): RK_VERSION=0.4.0 RK_UPDATE_REPO=owner/repo make dist. Unset -> "dev", no default update source.
CFLAGS += $(if $(RK_VERSION),-DRK_VERSION='"$(RK_VERSION)"') $(if $(RK_UPDATE_REPO),-DRK_UPDATE_REPO='"$(RK_UPDATE_REPO)"')
KINDLE_CFLAGS := -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb
SAN := -fsanitize=address,undefined

.PHONY: all kindle host test ui-test real-test dist clean linux-only

linux-only:
	@[ "$$(uname)" = Linux ] || { echo "ui-test needs Linux (LD_PRELOAD framebuffer shim); it runs in CI"; exit 1; }

all: host

$(FBINK_DIR)/fbink.h:
	git clone https://github.com/NiLuJe/FBInk.git $(FBINK_DIR)
	cd $(FBINK_DIR) && git checkout $(FBINK_REV) && git submodule update --init --depth 1 libunibreak stb font8x8

# FBInk only needs i2c-tools on Kobo; mark it done so the Kindle build doesn't fetch it.
build/kindle/libfbink.a: $(FBINK_DIR)/fbink.h
	mkdir -p build/kindle
	touch $(FBINK_DIR)/libi2c.built
	$(MAKE) -C $(FBINK_DIR) clean
	$(MAKE) -C $(FBINK_DIR) staticlib KINDLE=true CROSS_TC=$(CROSS_TC)
	cp $(FBINK_DIR)/Release/libfbink.a $@

build/host/libfbink.a: $(FBINK_DIR)/fbink.h
	mkdir -p build/host
	touch $(FBINK_DIR)/libi2c.built
	$(MAKE) -C $(FBINK_DIR) clean
	$(MAKE) -C $(FBINK_DIR) staticlib KINDLE=true
	cp $(FBINK_DIR)/Release/libfbink.a $@

kindle: build/kindle/libfbink.a
	$(CROSS_TC)-gcc $(CFLAGS) $(KINDLE_CFLAGS) $(KINDLE_EXTRA) -I$(FBINK_DIR) -o build/kindle/readeck $(APP) $(CORE) build/kindle/libfbink.a -lm -ldl
	$(CROSS_TC)-gcc $(CFLAGS) $(KINDLE_CFLAGS) $(KINDLE_EXTRA) -o build/kindle/rk-cli tools/cli.c $(CORE) -lm
	$(CROSS_TC)-strip build/kindle/readeck build/kindle/rk-cli

dist: kindle
	rm -rf build/dist && mkdir -p build/dist dist
	cp -r kual/readeck build/dist/readeck
	cp build/kindle/readeck build/kindle/rk-cli build/dist/readeck/bin/
	cd build/dist && zip -qr ../../dist/readeck-kindle.zip readeck
	cd dist && sha256sum readeck-kindle.zip >readeck-kindle.sha256 2>/dev/null || shasum -a 256 readeck-kindle.zip >readeck-kindle.sha256
	@echo "-> dist/readeck-kindle.zip (+ readeck-kindle.sha256, which in-app updates check)"

host: build/host/libfbink.a
	gcc $(CFLAGS) -g -I$(FBINK_DIR) -o build/host/readeck $(APP) $(CORE) build/host/libfbink.a -lm -ldl
	gcc $(CFLAGS) -g -o build/host/rk-cli tools/cli.c $(CORE) -lm
	gcc $(CFLAGS) -g -I$(FBINK_DIR) -o build/host/render-test tools/render_test.c src/json.c src/html.c src/typeset.c src/gfx.c src/glyph.c build/host/libfbink.a -lm -ldl
	gcc -shared -fPIC -O2 -o build/host/fakefb.so tools/fakefb.c -ldl

test:
	mkdir -p build
	gcc $(CFLAGS) -g $(SAN) -o build/rk-cli-asan tools/cli.c $(CORE) -lm
	sh tools/test_sync.sh build/rk-cli-asan

real-test:
	mkdir -p build
	gcc $(CFLAGS) -g $(SAN) -o build/rk-cli-asan tools/cli.c $(CORE) -lm
	sh tools/test_readeck.sh build/rk-cli-asan

ui-test: linux-only build/host/libfbink.a
	mkdir -p build/host
	gcc $(CFLAGS) -g $(SAN) -I$(FBINK_DIR) -o build/host/readeck-asan $(APP) $(CORE) build/host/libfbink.a -lm -ldl
	gcc $(CFLAGS) -g $(SAN) -I$(FBINK_DIR) -o build/host/text-test tools/text_test.c src/json.c src/gfx.c src/glyph.c build/host/libfbink.a -lm -ldl
	gcc -shared -fPIC -O2 -o build/host/fakefb.so tools/fakefb.c -ldl
	sh tools/text_test.sh build/host/text-test build/host/fakefb.so
	sh tools/ui_smoke.sh build/host/readeck-asan build/host/fakefb.so

clean:
	rm -rf build dist
