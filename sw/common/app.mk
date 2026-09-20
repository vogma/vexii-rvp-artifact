# Shared build fragment for the benchmark apps.
#
# An app Makefile sets APP and SRCS (paths relative to the app dir), then
# includes this file:
#
#     APP  := kws
#     SRCS := src/main.c src/mfcc.c
#     include ../common/app.mk
#
# Knobs (all overridable on the make command line):
#     XLEN    = 32 | 64                     target XLEN (default 32)
#     IMPL    = scalar | swar | intrinsics  implementation variant (default scalar)
#     CONSOLE = sim | uart                  putchar backend (default sim)
#     TARGET  = bench | paper27             minimal host or frozen MCU host
#     OPT     = -O3                         optimization level (plan §3: -O3)
#     STACK   = 0x1000                      __stack_size for app256k.ld
#     APP_CFLAGS =                           app-owned compile definitions/flags
#     APP_BUILD_TAG =                        app-owned artifact-path component
#
# The variant contract: IMPL selects a compile-time
# define (BENCH_IMPL_SCALAR / _SWAR / _INTRINSICS) and may add sources via
# SRCS_<impl>. A scalar or swar build must contain ZERO draft-P instructions —
# it runs on the baseline bitstream, where a P opcode traps. Only guard P
# code behind BENCH_IMPL_INTRINSICS.
#
# Default bench conventions are inherited from ptest/runner/Makefile: the
# minimal core is rv{32,64}i_zmmul_zba_zbb_zicsr — Zmmul NOT M, it has no
# divider, so `zmmul` in -march keeps gcc from ever emitting div/rem (it
# strength-reduces or calls libgcc's soft division instead). Draft P is
# unknown to binutils, so -march never contains `p`; P ops come from
# sw/include/riscv_packed_simd.h as .insn/.word encodings. TARGET=paper27
# selects the MCU's integer ISA, including M/A/C and Zbs, instead.

ifeq ($(APP),)
  $(error APP must be set before including app.mk)
endif
ifeq ($(SRCS),)
  $(error SRCS must be set before including app.mk)
endif

XLEN    ?= 32
IMPL    ?= scalar
CONSOLE ?= sim
TARGET  ?= bench
OPT     ?= -O3
STACK   ?= 0x1000

ifeq ($(filter $(XLEN),32 64),)
  $(error XLEN must be 32 or 64, got '$(XLEN)')
endif
ifeq ($(filter $(IMPL),scalar swar intrinsics),)
  $(error IMPL must be 'scalar', 'swar' or 'intrinsics', got '$(IMPL)')
endif
ifeq ($(filter $(CONSOLE),sim uart),)
  $(error CONSOLE must be 'sim' or 'uart', got '$(CONSOLE)')
endif

# --- paths ------------------------------------------------------------------
COMMON_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO       := $(abspath $(COMMON_DIR)/../..)
APP_DIR    := $(CURDIR)
VEXII      := $(REPO)/VexiiRiscv
BAREMETAL  := $(VEXII)/ext/NaxSoftware/baremetal
CRT        := $(BAREMETAL)/common/start.S
LDSCRIPT   ?= $(COMMON_DIR)/app256k.ld

# --- toolchain --------------------------------------------------------------
ifeq ($(filter $(TARGET),bench paper27),)
  $(error TARGET must be bench or paper27, got '$(TARGET)')
endif
ifeq ($(TARGET),paper27)
  # The MCU host's integer ISA at either width; the RV64 rows are the same
  # host at --xlen 64.
  RISCV_PREFIX ?= riscv-none-elf
  ifeq ($(XLEN),64)
    MARCH ?= rv64imac_zba_zbb_zbs_zicsr
    MABI  ?= lp64
  else
    MARCH ?= rv32imac_zba_zbb_zbs_zicsr
    MABI  ?= ilp32
  endif
endif
ifeq ($(XLEN),64)
  RISCV_PREFIX ?= riscv64-unknown-elf
  MARCH ?= rv64i_zmmul_zba_zbb_zicsr
  MABI  ?= lp64
else
  RISCV_PREFIX ?= riscv32-unknown-elf
  MARCH ?= rv32i_zmmul_zba_zbb_zicsr
  MABI  ?= ilp32
endif
CC      := $(RISCV_PREFIX)-gcc
OBJCOPY := $(RISCV_PREFIX)-objcopy
OBJDUMP := $(RISCV_PREFIX)-objdump
READELF := $(RISCV_PREFIX)-readelf

# --- sources ----------------------------------------------------------------
# Per-impl extra sources: an app may set SRCS_scalar / SRCS_swar / SRCS_intrinsics.
SRCS_ABS := $(addprefix $(APP_DIR)/,$(SRCS) $(SRCS_$(IMPL))) \
            $(COMMON_DIR)/console.c $(COMMON_DIR)/bench.c \
            $(COMMON_DIR)/string.c $(CRT)

# --- flags ------------------------------------------------------------------
IMPL_UC := $(shell echo $(IMPL) | tr a-z A-Z)

PROJ   := $(APP)_rv$(XLEN)_$(IMPL)
VPATH := $(sort $(dir $(SRCS_ABS)))

CFLAGS  := -march=$(MARCH) -mabi=$(MABI) -mcmodel=medany $(OPT) -ffreestanding \
           -Wall -DUSE_GP -DNO_LIBC_INIT_ARRAY \
           -I$(COMMON_DIR) -I$(REPO)/sw/include -I$(APP_DIR)/src \
           -DBENCH_IMPL_$(IMPL_UC) \
           -DBENCH_IMPL_NAME='"$(IMPL)"' -DBENCH_APP_NAME='"$(APP)"' \
           -DCONSOLE_$(shell echo $(CONSOLE) | tr a-z A-Z) $(APP_CFLAGS)
DEPFLAGS := -MMD -MP
LDFLAGS := -march=$(MARCH) -mabi=$(MABI) -mcmodel=medany -nostdlib -nostartfiles \
           -ffreestanding \
           -Wl,-Bstatic,--defsym,__stack_size=$(STACK),-T,$(LDSCRIPT) \
           -lgcc

# Hash actual flags, compiler identity, selected libgcc, linker script and
# Makefiles. Neither changing -march/-O nor switching compilers can reuse old
# objects. Single-quote each argument, including literal quotes in -D flags.
shquote = '$(subst ','"'"',$(1))'
BUILD_TOOL := $(COMMON_DIR)/app_build.py
CONFIG_MAKEFILES := $(MAKEFILE_LIST)
IDENTITY_ARGS = --cc $(call shquote,$(CC)) --target $(call shquote,$(TARGET)) \
  --cflags $(call shquote,$(CFLAGS)) --ldflags $(call shquote,$(LDFLAGS)) \
  --sources $(call shquote,$(SRCS_ABS)) \
  --files $(call shquote,$(CONFIG_MAKEFILES) $(LDSCRIPT) $(BUILD_TOOL))
ifneq ($(MAKECMDGOALS),clean)
BUILD_KEY := $(shell python3 $(BUILD_TOOL) identity $(IDENTITY_ARGS))
ifeq ($(BUILD_KEY),)
  $(error Cannot determine build identity; check compiler and flags above)
endif
endif
OBJDIR := $(APP_DIR)/build/rv$(XLEN)/$(IMPL)/$(CONSOLE)$(if $(APP_BUILD_TAG),/$(APP_BUILD_TAG))/$(TARGET)/$(BUILD_KEY)
ELF := $(OBJDIR)/$(PROJ).elf
OBJS := $(addprefix $(OBJDIR)/,$(addsuffix .o,$(basename $(notdir $(SRCS_ABS)))))
DEPS := $(OBJS:.o=.d)

# --- rules ------------------------------------------------------------------
.PHONY: all clean print-elf
.DELETE_ON_ERROR:
all: $(ELF) $(OBJDIR)/$(PROJ).asm $(OBJDIR)/$(PROJ).bin

$(OBJDIR)/%.o: %.c | $(OBJDIR)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c -o $@ $<

$(OBJDIR)/%.o: %.S | $(OBJDIR)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c -o $@ $<

# Validate merged attributes against an empty object compiled for this target.
# This includes linked library requirements: C is legal on paper27, while the
# minimal target must still reject C (and either target rejects other extras).
$(ELF): $(OBJS) $(LDSCRIPT) $(MAKEFILE_LIST) $(BUILD_TOOL) | $(OBJDIR)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS) -Wl,-Map,$(OBJDIR)/$(PROJ).map,--print-memory-usage
	python3 $(BUILD_TOOL) validate $(IDENTITY_ARGS) --readelf $(READELF) --elf $@ --output $(OBJDIR)/build.json

$(OBJDIR)/%.bin: $(OBJDIR)/%.elf
	$(OBJCOPY) -O binary $< $@

$(OBJDIR)/%.asm: $(OBJDIR)/%.elf
	$(OBJDUMP) -S -d $< > $@

$(OBJDIR):
	mkdir -p $@

print-elf:
	@echo $(ELF)

clean:
	rm -rf $(APP_DIR)/build

-include $(DEPS)
