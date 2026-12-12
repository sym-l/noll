PREFIX ?= /usr/local

all:
	cc -o nob nob.c
	./nob

install: all
	mkdir -p $(PREFIX)/bin $(PREFIX)/lib
	install -m 0755 build/noll $(PREFIX)/bin/noll
	install -m 0644 build/libnollruntime.a $(PREFIX)/lib/libnollruntime.a

uninstall:
	rm -f $(PREFIX)/bin/noll $(PREFIX)/lib/libnollruntime.a

.PHONY: all install uninstall
