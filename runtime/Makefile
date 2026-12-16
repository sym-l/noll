CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -fPIC -Wall -Wextra -std=c11

all: libnollruntime.a libnollruntime_free.a

noll_runtime.o: noll_runtime.c ../include/noll_runtime.h
	$(CC) $(CFLAGS) -c noll_runtime.c -o noll_runtime.o

libnollruntime_free.a: noll_runtime_free.o
	$(AR) rcs libnollruntime_free.a noll_runtime_free.o

noll_runtime_free.o: noll_runtime.c ../include/noll_runtime.h
	$(CC) $(CFLAGS) -DNOLL_FREESTANDING -fno-stack-protector -fno-builtin -nostdlib -c noll_runtime.c -o noll_runtime_free.o

libnollruntime.a: noll_runtime.o
	$(AR) rcs libnollruntime.a noll_runtime.o

clean:
	rm -f noll_runtime.o noll_runtime_free.o libnollruntime.a libnollruntime_free.a

.PHONY: all clean
