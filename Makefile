PKGS    = gtk4 gtksourceview-5
PREFIX ?= $(HOME)/.local
APP_ID  = nl.davekok.StackFolder
VERSION = 0.4.5
# sizes that get the simpler two-row icon instead of the scalable one
SMALL_ICONS = 16 24 32 48

CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -DVERSION=\"$(VERSION)\" $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lm

stackfolder: main.c client/stack-theme-client.h client/stack-theme-defaults.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< $(LDFLAGS) $(LDLIBS)

# The desktop file must be named after the app ID: on Wayland, panels and
# docks find a window's icon through it.
install: stackfolder
	install -Dm755 stackfolder $(DESTDIR)$(PREFIX)/bin/stackfolder
	sed -e 's|@BINDIR@|$(PREFIX)/bin|' -e 's|@APP_ID@|$(APP_ID)|' stackfolder.desktop.in > $(APP_ID).desktop
	install -Dm644 $(APP_ID).desktop $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop
	install -Dm644 $(APP_ID).svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg
	for size in $(SMALL_ICONS); do \
	    install -Dm644 $(APP_ID)-small.svg \
	        $(DESTDIR)$(PREFIX)/share/icons/hicolor/$${size}x$${size}/apps/$(APP_ID).svg; \
	done
	sed -e 's|@BINDIR@|$(PREFIX)/bin|' org.freedesktop.FileManager1.service.in > org.freedesktop.FileManager1.service
	install -Dm644 org.freedesktop.FileManager1.service \
	    $(DESTDIR)$(PREFIX)/share/dbus-1/services/$(APP_ID).FileManager1.service
	# caches are for installs on this machine; a package's triggers do its own
	if [ -z "$(DESTDIR)" ]; then \
	    update-desktop-database -q $(PREFIX)/share/applications 2>/dev/null || true; \
	fi

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/share/dbus-1/services/$(APP_ID).FileManager1.service
	rm -f $(DESTDIR)$(PREFIX)/bin/stackfolder \
	      $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop \
	      $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/$(APP_ID).svg
	for size in $(SMALL_ICONS); do \
	    rm -f $(DESTDIR)$(PREFIX)/share/icons/hicolor/$${size}x$${size}/apps/$(APP_ID).svg; \
	done

clean:
	rm -f stackfolder $(APP_ID).desktop org.freedesktop.FileManager1.service

.PHONY: install uninstall clean
