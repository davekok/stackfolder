PKGS    = gtk4 gtksourceview-5
PREFIX ?= $(HOME)/.local
APP_ID  = nl.davekok.StackFolder
VERSION = 0.2.0

CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -DVERSION=\"$(VERSION)\" $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lm

stackfolder: main.c Makefile
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS) $(LDFLAGS)

# The desktop file must be named after the app ID: on Wayland, panels and
# docks find a window's icon through it.
install: stackfolder
	install -Dm755 stackfolder $(DESTDIR)$(PREFIX)/bin/stackfolder
	sed -e 's|@BINDIR@|$(PREFIX)/bin|' -e 's|@APP_ID@|$(APP_ID)|' stackfolder.desktop.in > $(APP_ID).desktop
	install -Dm644 $(APP_ID).desktop $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop
	install -Dm644 $(APP_ID).svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg
	-update-desktop-database -q $(DESTDIR)$(PREFIX)/share/applications 2>/dev/null

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/stackfolder \
	      $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop \
	      $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg

clean:
	rm -f stackfolder $(APP_ID).desktop

.PHONY: install uninstall clean
