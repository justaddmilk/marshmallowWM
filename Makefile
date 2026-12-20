CC ?= cc
PKG_CONFIG ?= pkg-config

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
XSESSIONS_DIR ?= $(PREFIX)/share/xsessions

TARGET := marshmallowwm
SESSION_DESKTOP := marshmallowWM.desktop
SOURCES := src/main.c src/gelatin.c
HEADERS := src/gelatin.h
PKGS := xcb xcb-keysyms xcb-composite xcb-damage xcb-render xcb-shape

CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wconversion
CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

.PHONY: all clean install uninstall FORCE

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(SOURCES) $(LDLIBS)

$(SESSION_DESKTOP): FORCE
	@printf '%s\n' \
		'[Desktop Entry]' \
		'Name=marshmallowWM' \
		'Comment=A lightweight floating X11 window manager' \
		'Type=Application' \
		'Exec=$(BINDIR)/$(TARGET)' \
		'TryExec=$(BINDIR)/$(TARGET)' \
		'DesktopNames=marshmallowWM;' \
		> $@

FORCE:

install: $(TARGET) $(SESSION_DESKTOP)
	install -Dm755 $(TARGET) "$(DESTDIR)$(BINDIR)/$(TARGET)"
	install -Dm644 $(SESSION_DESKTOP) "$(DESTDIR)$(XSESSIONS_DIR)/$(SESSION_DESKTOP)"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(TARGET)"
	rm -f "$(DESTDIR)$(XSESSIONS_DIR)/$(SESSION_DESKTOP)"

clean:
	rm -f $(TARGET) $(SESSION_DESKTOP)
