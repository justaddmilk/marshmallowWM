CC ?= cc
PKG_CONFIG ?= pkg-config

CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
          $(shell $(PKG_CONFIG) --cflags xcb xcb-keysyms xcb-composite xcb-damage xcb-render xcb-shape)

LDLIBS += $(shell $(PKG_CONFIG) --libs xcb xcb-keysyms xcb-composite xcb-damage xcb-render xcb-shape)

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

TARGET = marshmallowwm
SOURCES = src/main.c src/gelatin.c
HEADERS = src/gelatin.h

.PHONY: all clean install uninstall

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $(SOURCES) $(LDFLAGS) $(LDLIBS)

clean:
	rm -f $(TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) "$(DESTDIR)$(BINDIR)/$(TARGET)"

uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/$(TARGET)"
