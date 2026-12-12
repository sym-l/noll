CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -fPIC -Wall -Wextra -std=c11

all: libnollruntime.a

noll_runtime.o: noll_runtime.c ../include/noll_runtime.h
	$(CC) $(CFLAGS) -c noll_runtime.c -o noll_runtime.o

libnollruntime.a: noll_runtime.o
	$(AR) rcs libnollruntime.a noll_runtime.o

clean:
	rm -f noll_runtime.o libnollruntime.a

.PHONY: all clean
