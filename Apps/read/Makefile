# Makefile for read

CC      = gcc
CFLAGS  = -nostdlib -static -ffreestanding -fno-stack-protector \
          -O2 -Wall -Wextra -m64
LDFLAGS = -nostdlib -static

SRC     = Src/read.c
CRT     = ../crt0.S
OUT     = read

# Path to the shared crt0.S (same as hexdump uses)
CRT_DIR = $(shell pwd)

.PHONY: all clean

all: $(OUT)

$(OUT): $(SRC) $(CRT)
	$(CC) $(CFLAGS) -c -o crt0.o $(CRT)
	$(CC) $(CFLAGS) -c -o read.o $(SRC)
	$(CC) $(LDFLAGS) -T ../linker.ld -o $(OUT) crt0.o read.o
	rm -f *.o

clean:
	rm -f $(OUT) *.o
