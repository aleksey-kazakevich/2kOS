# Makefile for rmdir

CC      = gcc
CFLAGS  = -nostdlib -static -ffreestanding -fno-stack-protector \
          -O2 -Wall -Wextra -m64
LDFLAGS = -nostdlib -static

SRC     = Src/rmdir.c
CRT     = ../crt0.S
OUT     = rmdir

# Path to the shared crt0.S (same as hexdump uses)
CRT_DIR = $(shell pwd)

.PHONY: all clean

all: $(OUT)

$(OUT): $(SRC) $(CRT)
	$(CC) $(CFLAGS) -c -o crt0.o $(CRT)
	$(CC) $(CFLAGS) -c -o rmdir.o $(SRC)
	$(CC) $(LDFLAGS) -T ../linker.ld -o $(OUT) crt0.o rmdir.o
	rm -f *.o

clean:
	rm -f $(OUT) *.o
