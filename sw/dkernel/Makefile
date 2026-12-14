# dkernel -- Q31 FIR kernel with 64-bit accumulation (the register-pair trial).
APP  := dkernel
SRCS := src/main.c
SRCS_scalar     += src/fir_scalar.c

# No swar variant: there is no honest 32-bit SWAR trick for a 32x32->64 MAC
# Fail loudly, not at link time.
ifeq ($(IMPL),swar)
  $(error dkernel has no swar variant)
endif

# VARIANT picks the FIR schedule of the P build:
#
#   k1       header intrinsic, one chain pinned to a0:a1 (the existing row)
#   split2   partial sums over two accumulator pairs, tap loop unrolled x4
#   split4   partial sums over four accumulator pairs, tap loop unrolled x4
#   unroll4  one pair, tap loop unrolled x4 -- the matched control that
#            separates tap unrolling from dependency hiding
#   tile3    three outputs, three pairs, shared coefficient loads
#
#   mhacc_tile3  same tiling as tile3, with scalar low words and mhacc
#
# Everything but k1 is hand-written assembly (src/fir_asm.S): the header's
# pair-destination intrinsics all pin rd to a0:a1, so k C accumulators would
# be shuttled through one physical pair.
VARIANT ?= k1
VARIANTS_ASM := split2 split4 tile3 unroll4 mhacc_tile3

ifeq ($(IMPL),intrinsics)
  ifeq ($(VARIANT),k1)
    SRCS_intrinsics += src/fir_intrinsics.c
  else
    ifeq ($(filter $(VARIANT),$(VARIANTS_ASM)),)
      $(error VARIANT must be k1 or one of $(VARIANTS_ASM), got '$(VARIANT)')
    endif
    SRCS_intrinsics += src/fir_asm.S src/fir_asm_guard.c
    APP_CFLAGS += -DDKERNEL_VARIANT_$(shell echo $(VARIANT) | tr a-z A-Z)
  endif
  APP_BUILD_TAG := $(VARIANT)
else ifneq ($(VARIANT),k1)
  $(error VARIANT=$(VARIANT) is a P kernel schedule; it needs IMPL=intrinsics)
endif

include ../common/app.mk

# The wmacc and mhacc encodings the assembly uses (src/rvp_words.h) were generated from
# the instruction tables of the pinned draft by host/gen_words.py, never typed,
# and are committed. Regeneration is optional.
RVP_WORDS := $(APP_DIR)/src/rvp_words.h
$(OBJDIR)/fir_asm.o: $(RVP_WORDS)
