CC      ?= gcc
CFLAGS  ?= -O3 -mpopcnt -std=c11 -D_POSIX_C_SOURCE=200809L -D_FILE_OFFSET_BITS=64 \
           -Wall -Wextra -Wconversion -Wshadow -Wpedantic -Werror -fPIC
INC     := -Iinclude -Isrc
SRCS    := src/arena.c src/xxh3.c src/crc32c.c src/key.c src/codec.c src/build.c src/lookup.c
OBJS    := $(SRCS:src/%.c=build/%.o)

.PHONY: all test clean

all: build/libfidx.a build/libfidx.so build/fidx-dst

build:
	@mkdir -p build

build/%.o: src/%.c include/fidx.h src/internal.h | build
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

build/libfidx.a: $(OBJS)
	ar rcs $@ $^

build/libfidx.so: $(OBJS)
	$(CC) -shared $(OBJS) -lm -o $@

build/fidx-dst: tests/dst.c build/libfidx.a
	$(CC) $(CFLAGS) $(INC) tests/dst.c build/libfidx.a -lm -o $@

test: build/fidx-dst
	./build/fidx-dst 1
	./build/fidx-dst 42
	./build/fidx-dst 1592594996
	./build/fidx-dst 18446744073709551615

clean:
	rm -rf build
