CC ?= gcc
CFLAGS ?= -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O2 -pthread
LDFLAGS ?= -pthread

BUILD_DIR := build
SRC_DIR := src
WEB_DIR := web

SRCS := \
	$(SRC_DIR)/main.c \
	$(SRC_DIR)/util.c \
	$(SRC_DIR)/mpd.c \
	$(SRC_DIR)/net.c \
	$(SRC_DIR)/http.c \
	$(SRC_DIR)/api.c

HDRS := \
	$(SRC_DIR)/assets.h \
	$(SRC_DIR)/util.h \
	$(SRC_DIR)/mpd.h \
	$(SRC_DIR)/net.h \
	$(SRC_DIR)/http.h \
	$(SRC_DIR)/api.h

OBJS := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(SRCS)) $(BUILD_DIR)/assets_gen.o

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
MANDIR ?= $(PREFIX)/share/man/man1
DESTDIR ?=

.PHONY: all test asan install uninstall clean

all: hackjuke

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/embed: tools/embed.c | $(BUILD_DIR)
	$(CC) -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O2 $< -o $@

$(BUILD_DIR)/assets_gen.c: $(BUILD_DIR)/embed $(WEB_DIR)/index.html $(WEB_DIR)/style.css $(WEB_DIR)/app.js hackjuke-banner.jpeg
	$(BUILD_DIR)/embed $@ \
		asset_index_html $(WEB_DIR)/index.html \
		asset_style_css $(WEB_DIR)/style.css \
		asset_app_js $(WEB_DIR)/app.js \
		asset_banner_jpeg hackjuke-banner.jpeg

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c $(HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/assets_gen.o: $(BUILD_DIR)/assets_gen.c $(SRC_DIR)/assets.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -O0 -c $< -o $@

hackjuke: $(OBJS)
	$(CC) $(OBJS) $(LDFLAGS) -o $@

tests/test_unit: tests/test_unit.c $(SRC_DIR)/util.c $(SRC_DIR)/mpd.c $(SRC_DIR)/net.c $(SRC_DIR)/util.h $(SRC_DIR)/mpd.h $(SRC_DIR)/net.h
	$(CC) $(CFLAGS) -I$(SRC_DIR) tests/test_unit.c $(SRC_DIR)/util.c $(SRC_DIR)/mpd.c $(SRC_DIR)/net.c $(LDFLAGS) -o $@

test: hackjuke tests/test_unit
	./tests/test_unit
	./tests/test_e2e.sh

asan: tests/test_unit.c $(SRC_DIR)/util.c $(SRC_DIR)/mpd.c $(SRC_DIR)/net.c $(SRC_DIR)/util.h $(SRC_DIR)/mpd.h $(SRC_DIR)/net.h | $(BUILD_DIR)
	$(CC) -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -pthread -I$(SRC_DIR) \
		tests/test_unit.c $(SRC_DIR)/util.c $(SRC_DIR)/mpd.c $(SRC_DIR)/net.c -pthread -o $(BUILD_DIR)/test_unit_asan
	./$(BUILD_DIR)/test_unit_asan

install: hackjuke hackjuke.1
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(MANDIR)
	install -m 0755 hackjuke $(DESTDIR)$(BINDIR)/hackjuke
	install -m 0644 hackjuke.1 $(DESTDIR)$(MANDIR)/hackjuke.1

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/hackjuke $(DESTDIR)$(MANDIR)/hackjuke.1

clean:
	rm -rf $(BUILD_DIR) hackjuke tests/test_unit
