CC      := gcc
AS      := gcc
CFLAGS  := -nostdlib -static -ffreestanding -fno-stack-protector \
           -fno-builtin -O2 -Wall -Wextra -I ../../Lib/wm
ASFLAGS := -nostdlib -static -ffreestanding
LDFLAGS := -nostdlib -static

BIN_DIR := Bin
OBJ_DIR := $(BIN_DIR)/obj

SRCS_C := Src/main.c ../../Lib/wm/wm.c
OBJS   := $(OBJ_DIR)/main.o $(OBJ_DIR)/wm.o

TARGET := $(BIN_DIR)/wmtest

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS) | $(BIN_DIR)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -e _start
	cp $(TARGET) ./wmtest
	rm -r Bin/

$(OBJ_DIR)/main.o: Src/main.c ../../Lib/wm/wm.h | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/wm.o: ../../Lib/wm/wm.c ../../Lib/wm/wm.h | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BIN_DIR) $(OBJ_DIR):
	mkdir -p $@

clean:
	rm -rf $(BIN_DIR)