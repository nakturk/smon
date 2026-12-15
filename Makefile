CC := gcc
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE \
          $(shell pkg-config --cflags gtk+-3.0 cairo pangocairo x11)
LDFLAGS := $(shell pkg-config --libs gtk+-3.0 cairo pangocairo x11) -lm -ldl

ASAN_CFLAGS := -std=c11 -g -O1 -Wall -Wextra -Werror -D_GNU_SOURCE \
               -fsanitize=address,undefined -fno-omit-frame-pointer \
               $(shell pkg-config --cflags gtk+-3.0 cairo pangocairo x11)
ASAN_LDFLAGS := -fsanitize=address,undefined \
                $(shell pkg-config --libs gtk+-3.0 cairo pangocairo x11) -lm -ldl

SRCS := src/main.c src/config.c src/theme.c src/metrics.c src/render.c src/window.c
OBJS := $(patsubst src/%.c,build/%.o,$(SRCS))
ASAN_OBJS := $(patsubst src/%.c,build-asan/%.o,$(SRCS))

TARGET := smon
ASAN_TARGET := smon-asan

PREFIX_BIN := $(HOME)/.local/bin
PREFIX_APPS := $(HOME)/.local/share/applications

.PHONY: all asan clean install uninstall

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

build/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

asan: $(ASAN_TARGET)

$(ASAN_TARGET): $(ASAN_OBJS)
	$(CC) $(ASAN_OBJS) -o $@ $(ASAN_LDFLAGS)

build-asan/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(ASAN_CFLAGS) -c $< -o $@

install: $(TARGET)
	@mkdir -p $(PREFIX_BIN) $(PREFIX_APPS)
	install -m 0755 $(TARGET) $(PREFIX_BIN)/$(TARGET)
	@printf '[Desktop Entry]\nType=Application\nName=sMon\nComment=Lightweight Linux Desktop Resource Monitor\nExec=%s/%s\nTerminal=false\nCategories=System;Monitor;\nStartupNotify=false\n' \
		"$(PREFIX_BIN)" "$(TARGET)" > $(PREFIX_APPS)/smon.desktop

uninstall:
	rm -f $(PREFIX_BIN)/$(TARGET) $(PREFIX_APPS)/smon.desktop

clean:
	rm -rf build build-asan $(TARGET) $(ASAN_TARGET)
