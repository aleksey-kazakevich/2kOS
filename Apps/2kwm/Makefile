CC      := gcc
AS      := gcc
CFLAGS  := -nostdlib -static -ffreestanding -fno-stack-protector \
           -fno-builtin -O2 -Wall -Wextra -I Inc
ASFLAGS := -nostdlib -static -ffreestanding
LDFLAGS := -nostdlib -static

BIN_DIR := Bin
OBJ_DIR := $(BIN_DIR)/obj

SRCS_C := Src/main.c Src/window.c Src/input.c Src/render.c Src/wm_client.c
SRCS_S := Src/crt0.S
OBJS   := $(patsubst Src/%.c,$(OBJ_DIR)/%.o,$(SRCS_C)) \
          ../crt0.o

TARGET := $(BIN_DIR)/2kwm

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS) | $(BIN_DIR)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) -e _start
	cp $(TARGET) ./2kwm
	rm -r $(BIN_DIR)

$(OBJ_DIR)/%.o: Src/%.c Inc/2kwm.h | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/crt0.o: Src/crt0.S | $(OBJ_DIR)
	$(AS) $(ASFLAGS) -c $< -o $@

$(BIN_DIR) $(OBJ_DIR):
	mkdir -p $@

clean:
	rm -rf $(BIN_DIR)