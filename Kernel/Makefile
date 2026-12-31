CC      := gcc
LD      := ld
AS      := nasm
QEMU    := qemu-system-x86_64
OBJCOPY := objcopy
PYTHON  := python3

KCONFIG_SCRIPT := ../Tools/2kResolve.py
KCONFIG_FILE   := ../2k.config
KCONFIG_HEADER := Include/AutoConfig.h
KCONFIG_MK     := Build/AutoConfig.mk

ifdef AUTO_DEPS
  KCONFIG_FLAGS := --auto-deps
else
  KCONFIG_FLAGS :=
endif

-include $(KCONFIG_MK)

BASE_CFLAGS := -ggdb3 -gstrict-dwarf -mcmodel=kernel -m64 -fno-merge-constants -fno-ident -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-omit-frame-pointer -fno-builtin -ffunction-sections -fdata-sections -IInclude -Os -ffreestanding -fstack-protector-strong -mstack-protector-guard=global -fcf-protection=none -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-avx -mgeneral-regs-only -fno-pie -fno-allow-store-data-races -fno-delete-null-pointer-checks -fno-optimize-sibling-calls -fno-common -fno-strict-aliasing -Wno-address-of-packed-member -Wno-unused-parameter -fno-asynchronous-unwind-tables -freorder-blocks-algorithm=stc -mindirect-branch=thunk-extern -fpartial-inlining -MMD -MP -include Include/AutoConfig.h
DEBUG_CFLAGS := -m64 -ggdb3 -gstrict-dwarf -O0 -DDEBUG -fno-lto -fno-omit-frame-pointer -fno-stack-protector -MMD -MP

LDFLAGS := -m elf_x86_64 -nostdlib -static -T Link.ld --gc-sections --emit-relocs --no-eh-frame-hdr -z max-page-size=0x1000 -z common-page-size=0x1000 -Map=Bin/kernel.map

ASMFLAGS       := -f elf64 -O2
ASMFLAGS_DEBUG := -f elf64 -ggdb3 -gstrict-dwarf -F dwarf

EXCLUDE_DIRS :=

filter_sources = $(filter-out $(foreach dir,$(EXCLUDE_DIRS),./$(dir)/%),$(1))

SRCS_ASM := $(call filter_sources,$(shell find . -type f -name '*.asm' ! -path './Bin/*'))
SRCS_C   := $(call filter_sources,$(shell find . -type f -name '*.c' ! -path './Bin/*'))
SRCS_S   := $(call filter_sources,$(shell find . -type f -name '*.S' ! -path './Bin/*'))

ifdef CONFIG_SRCS
  SRCS_ASM := $(filter-out $(addprefix ./,$(filter %.asm,$(CONFIG_SRCS))),$(SRCS_ASM))
  SRCS_C   := $(filter-out $(addprefix ./,$(filter %.c,$(CONFIG_SRCS))),$(SRCS_C))
  SRCS_S   := $(filter-out $(addprefix ./,$(filter %.S,$(CONFIG_SRCS))),$(SRCS_S))
endif

ASM_OBJS := $(patsubst ./%.asm,Bin/%.asm.o,$(SRCS_ASM))
C_OBJS   := $(patsubst ./%.c,Bin/%.c.o,$(SRCS_C))
S_OBJS   := $(patsubst ./%.S,Bin/%.S.o,$(SRCS_S))

SIMD_OBJS := Bin/Source/Lib/String.c.o Bin/Source/Lib/StdIo.c.o Bin/Source/Gui/BootScreen.c.o Bin/Source/Cmd/DiskMgr.c.o
$(SIMD_OBJS): BASE_CFLAGS := $(filter-out -mno-sse -mno-sse2 -mno-mmx -mno-avx -mgeneral-regs-only,$(BASE_CFLAGS))

ifdef CONFIG_SRCS
  CONFIG_C_OBJS   := $(filter %.c,$(CONFIG_SRCS))
  CONFIG_S_OBJS   := $(filter %.S,$(CONFIG_SRCS))
  CONFIG_ASM_OBJS := $(filter %.asm,$(CONFIG_SRCS))

  CONFIG_C_OBJS   := $(patsubst %.c,Bin/%.c.o,$(CONFIG_C_OBJS))
  CONFIG_S_OBJS   := $(patsubst %.S,Bin/%.S.o,$(CONFIG_S_OBJS))
  CONFIG_ASM_OBJS := $(patsubst %.asm,Bin/%.asm.o,$(CONFIG_ASM_OBJS))

  C_OBJS   += $(CONFIG_C_OBJS)
  S_OBJS   += $(CONFIG_S_OBJS)
  ASM_OBJS += $(CONFIG_ASM_OBJS)
endif

VRF_O := Build/2kvrf.o

OBJECTS  := $(S_OBJS) $(ASM_OBJS) $(C_OBJS) $(VRF_O)

DEPS     := $(patsubst Bin/%.c.o,Bin/%.c.d,$(C_OBJS)) $(patsubst Bin/%.S.o,Bin/%.S.d,$(S_OBJS))

BUILD_KERNEL := Bin/kernel
QEMU_OPTS ?=

.PHONY: all clean builddir run debug list exclude-list clean-orphans \
        kconfig sync-config config menuconfig

all: builddir kconfig clean-orphans $(OBJECTS) $(BUILD_KERNEL)

$(KCONFIG_FILE):
	@echo "  GEN     $(KCONFIG_FILE) (first run, defaults)"
	@$(PYTHON) $(KCONFIG_SCRIPT) --sync

kconfig: $(KCONFIG_FILE)
	@echo "  KCONFIG resolving..."
	@$(PYTHON) $(KCONFIG_SCRIPT) $(KCONFIG_FLAGS)
	@echo "  KCONFIG done"

sync-config:
	@$(PYTHON) $(KCONFIG_SCRIPT) --sync
	@echo "  2k.config updated with new defaults"

config:
	@$(EDITOR) $(KCONFIG_FILE)

menuconfig:
	@echo "  TUI menuconfig not yet implemented."
	@echo "  Edit $(KCONFIG_FILE) directly, or run:"
	@echo "    make config"

clean-orphans:
	@echo "=== Checking for orphan object files ==="
	@for obj in $(OBJECTS); do \
		if [ -f "$$obj" ]; then \
			src=""; \
			case "$$obj" in \
				*.c.o)   src=$$(echo "$$obj" | sed 's|^Bin/||' | sed 's|\.c\.o$$|.c|') ;; \
				*.asm.o) src=$$(echo "$$obj" | sed 's|^Bin/||' | sed 's|\.asm\.o$$|.asm|') ;; \
				*.S.o)   src=$$(echo "$$obj" | sed 's|^Bin/||' | sed 's|\.S\.o$$|.S|') ;; \
				Build/2kvrf.o) src="../2kvrf/Src/2kvrf.c" ;; \
			esac; \
			if [ -n "$$src" ] && [ ! -f "$$src" ]; then \
				echo "  Removing orphan: $$obj"; \
				rm -f "$$obj"; \
			fi; \
		fi; \
	done

exclude-list:
	@echo "=== Excluded directories ==="
	@printf '%s\n' $(EXCLUDE_DIRS)

list:
	@echo "=== ASM files ==="
	@echo "$(SRCS_ASM)" | tr ' ' '\n'
	@echo "\n=== C files ==="
	@echo "$(SRCS_C)" | tr ' ' '\n'
	@echo "\n=== S files ==="
	@echo "$(SRCS_S)" | tr ' ' '\n'
	@echo "\n=== Config-enabled sources ==="
	@echo "$(CONFIG_SRCS)" | tr ' ' '\n'
	@echo "\n=== Total: $$(echo $(SRCS_ASM) $(SRCS_C) $(SRCS_S) | wc -w) files"

builddir:
	@mkdir -p Bin
	@mkdir -p Build

define create_dir
	@mkdir -p $(dir $@)
endef

Bin/%.asm.o: %.asm
	$(call create_dir)
	$(AS) $(ASMFLAGS) $< -o $@

Bin/Source/Lib/String.c.o: BASE_CFLAGS := $(filter-out -mno-sse -mno-sse2 -mno-mmx -mno-avx -mgeneral-regs-only,$(BASE_CFLAGS))

Bin/%.c.o: %.c
	$(call create_dir)
	$(CC) $(BASE_CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@

Bin/%.S.o: %.S
	$(call create_dir)
	$(CC) $(BASE_CFLAGS) $(EXTRA_CFLAGS) -c -x assembler-with-cpp $< -o $@

Build/2kvrf.o:
	@true

$(BUILD_KERNEL): $(OBJECTS) Link.ld
	$(call create_dir)
	$(LD) $(LDFLAGS) -o $@ $(OBJECTS)
	@echo "Creating debug symbols file..."
	$(OBJCOPY) --only-keep-debug $@ $@.debug
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=$@.debug $@

debug: EXTRA_CFLAGS=$(DEBUG_CFLAGS)
debug: ASMFLAGS=$(ASMFLAGS_DEBUG)
debug: LDFLAGS = -m elf_x86_64 -nostdlib -static -T Link.ld --no-eh-frame-hdr
debug: clean all
	@echo "=== Debug build ready. Run: qemu-system-x86_64 -kernel $(BUILD_KERNEL) -s -S ==="

run-gdb: all
	$(QEMU) -kernel $(BUILD_KERNEL) -s -S $(QEMU_OPTS)

run: all
	$(QEMU) -kernel $(BUILD_KERNEL) $(QEMU_OPTS)

clean:
	rm -rf Bin
	rm -f $(KCONFIG_HEADER) $(KCONFIG_MK)

-include $(DEPS)