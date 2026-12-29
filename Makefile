VERSION = 0.1.0
PREFIX  = /usr/local
MANPREFIX = $(PREFIX)/share/man

PKGS     = libcurl mpv
CFLAGS   = -std=c99 -Os -Wall -Wextra -Wno-unused-parameter
CPPFLAGS = -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DVERSION=\"$(VERSION)\"
INCS     = `pkg-config --cflags $(PKGS)`
LIBS     = `pkg-config --libs $(PKGS)` -lpthread

SRC  = hum.c json.c
DEPS = $(SRC) json.h config.h Makefile
DIST = hum-$(VERSION)

hum: $(DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(INCS) -o $@ $(SRC) $(LDFLAGS) $(LIBS)

config.h:
	cp config.def.h $@

# tests talk to a stand-in for YouTube on this machine, never to the real one
tests/hum: $(DEPS)
	$(CC) $(CPPFLAGS) -DAPI='"http://127.0.0.1:18099/"' $(CFLAGS) $(INCS) -o $@ $(SRC) $(LDFLAGS) $(LIBS)

tests/json: tests/json.c json.c json.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tests/json.c json.c $(LDFLAGS)

check: tests/hum tests/json
	./tests/json
	./tests/run.sh

dist:
	git archive --prefix=$(DIST)/ -o $(DIST).tar.gz HEAD

clean:
	rm -rf hum tests/hum tests/json tests/tmp

install: hum
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(MANPREFIX)/man1
	install -m 755 hum $(DESTDIR)$(PREFIX)/bin/hum
	install -m 644 hum.1 $(DESTDIR)$(MANPREFIX)/man1/hum.1

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/hum $(DESTDIR)$(MANPREFIX)/man1/hum.1

.PHONY: check clean dist install uninstall
