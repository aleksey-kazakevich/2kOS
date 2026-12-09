# Makefile for cfgparse - 2kOS user-space config parser
#
# Builds cfgparse as a static ELF64 binary with no libc dependency.

CC      = gcc
CFLAGS  = -nostdlib -static -ffreestanding -fno-stack-protector \
          -O2 -Wall -Wextra -m64
LDFLAGS = -nostdlib -static

SRC     = Src/cfgparse.c
CRT     = ../crt0.S
OUT     = cfgparse

# Path to the shared crt0.S (same as hexdump uses)
CRT_DIR = $(shell pwd)

.PHONY: all clean

all: $(OUT)

$(OUT): $(SRC) $(CRT)
	$(CC) $(CFLAGS) -c -o crt0.o $(CRT)
	$(CC) $(CFLAGS) -c -o cfgparse.o $(SRC)
	$(CC) $(LDFLAGS) -T ../linker.ld -o $(OUT) crt0.o cfgparse.o
	rm -f *.o

clean:
	rm -f $(OUT) *.o
