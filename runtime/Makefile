# rocketjs - the ModelRocket app host
#
#   make              build build/rocketjs (Wayland backend on Linux, headless only elsewhere)
#   make install      install the binary, framework and apps under $(DESTDIR)$(PREFIX)
#
# Needs: cc, pkg-config, cairo, pangocairo. On Linux also wayland-client,
# wayland-protocols, wayland-scanner and xkbcommon.

PREFIX ?= /usr
BUILD := build
QJS := vendor/quickjs
UNAME := $(shell uname -s)

PKGS := cairo pangocairo
SRCS := src/main.c src/js_display.c src/js_sys.c src/backend_headless.c
QJS_SRCS := $(QJS)/quickjs.c $(QJS)/libregexp.c $(QJS)/libunicode.c $(QJS)/dtoa.c
DEFS := -D_GNU_SOURCE
PROTO_OBJS :=

ifeq ($(UNAME),Linux)
PKGS += wayland-client xkbcommon
SRCS += src/backend_wayland.c
DEFS += -DHAVE_WAYLAND
WP := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
SCANNER := $(shell pkg-config --variable=wayland_scanner wayland-scanner)
# name=path pairs; the two wlr protocols are not in wayland-protocols and are vendored
PROTOS := \
  xdg-shell=$(WP)/stable/xdg-shell/xdg-shell.xml \
  xdg-decoration-unstable-v1=$(WP)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml \
  tablet-unstable-v2=$(WP)/unstable/tablet/tablet-unstable-v2.xml \
  cursor-shape-v1=$(WP)/staging/cursor-shape/cursor-shape-v1.xml \
  wlr-layer-shell-unstable-v1=protocols/wlr-layer-shell-unstable-v1.xml \
  wlr-foreign-toplevel-management-unstable-v1=protocols/wlr-foreign-toplevel-management-unstable-v1.xml
PROTO_NAMES := $(foreach p,$(PROTOS),$(firstword $(subst =, ,$(p))))
PROTO_HDRS := $(PROTO_NAMES:%=$(BUILD)/proto/%-client-protocol.h)
PROTO_OBJS := $(PROTO_NAMES:%=$(BUILD)/proto/%-protocol.o)
endif

CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -Wall -Wno-unused-parameter $(DEFS) -I$(QJS) -I$(BUILD)/proto $(shell pkg-config --cflags $(PKGS))
LDLIBS := $(shell pkg-config --libs $(PKGS)) -lm -lpthread

OBJS := $(SRCS:src/%.c=$(BUILD)/%.o)
QJS_OBJS := $(QJS_SRCS:$(QJS)/%.c=$(BUILD)/qjs/%.o)

all: $(BUILD)/rocketjs

$(BUILD)/rocketjs: $(OBJS) $(QJS_OBJS) $(PROTO_OBJS)
	$(CC) -o $@ $^ $(LDLIBS)

$(BUILD)/%.o: src/%.c src/rt.h $(PROTO_HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/qjs/%.o: $(QJS)/%.c | $(BUILD)
	$(CC) -O2 -std=gnu11 -D_GNU_SOURCE -w -I$(QJS) -c -o $@ $<

ifeq ($(UNAME),Linux)
define PROTO_RULE
$(BUILD)/proto/$(1)-client-protocol.h: $(2) | $(BUILD)
	$(SCANNER) client-header $$< $$@
$(BUILD)/proto/$(1)-protocol.c: $(2) | $(BUILD)
	$(SCANNER) private-code $$< $$@
endef
$(foreach p,$(PROTOS),$(eval $(call PROTO_RULE,$(firstword $(subst =, ,$(p))),$(lastword $(subst =, ,$(p))))))

$(BUILD)/proto/%-protocol.o: $(BUILD)/proto/%-protocol.c
	$(CC) -O2 -w -c -o $@ $<
endif

$(BUILD):
	mkdir -p $(BUILD)/qjs $(BUILD)/proto

install: all
	install -Dm755 $(BUILD)/rocketjs $(DESTDIR)$(PREFIX)/bin/rocketjs
	mkdir -p $(DESTDIR)$(PREFIX)/share/rocket/lib $(DESTDIR)$(PREFIX)/share/rocket/apps
	cp -r ../framework/*.js $(DESTDIR)$(PREFIX)/share/rocket/lib/
	cp -r ../apps/* $(DESTDIR)$(PREFIX)/share/rocket/apps/

clean:
	rm -rf $(BUILD)

.PHONY: all install clean
