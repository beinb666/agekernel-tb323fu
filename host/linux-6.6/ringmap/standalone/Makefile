NDK_LLVM_BIN ?= $(shell dirname "$$(command -v clang 2>/dev/null)" 2>/dev/null)
ifeq ($(origin CC),default)
CC := $(NDK_LLVM_BIN)/clang
endif
ifeq ($(origin LD),default)
LD := $(NDK_LLVM_BIN)/ld.lld
endif

ABI_DIR ?=
NO_HIDE ?= 0

CFLAGS := --target=aarch64-linux-gnu -std=gnu11 -O2 -Wall -Wextra -Werror
CFLAGS += -ffreestanding -nostdlib -fno-builtin -fno-stack-protector
CFLAGS += -fno-pic -fno-pie -mcmodel=large -mgeneral-regs-only
CFLAGS += -mbranch-protection=pac-ret+leaf

ASFLAGS := --target=aarch64-linux-gnu -x assembler-with-cpp

ifneq ($(strip $(ABI_DIR)),)
CFLAGS  += -DHAVE_GKI_ABI_H -I$(ABI_DIR)
ASFLAGS += -DHAVE_KCFI_INC -I$(ABI_DIR)
endif

ifeq ($(NO_HIDE),1)
CFLAGS += -DAGE_RING_NO_HIDE
endif

.PHONY: all clean

all: age_ring_map.ko

age_ring_map_standalone.o: age_ring_map_standalone.c
	$(CC) $(CFLAGS) -c $< -o $@

age_ring_kcfi.o: age_ring_kcfi.S
	$(CC) $(ASFLAGS) -c $< -o $@

age_ring_map.ko: age_ring_map_standalone.o age_ring_kcfi.o
	$(LD) -r -o $@ $^

clean:
	rm -f age_ring_map_standalone.o age_ring_kcfi.o age_ring_map.ko
