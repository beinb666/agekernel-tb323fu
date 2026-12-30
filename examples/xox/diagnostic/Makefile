ROOT := ../../..
NDK_LLVM_BIN := $(shell dirname "$$(command -v clang 2>/dev/null)" 2>/dev/null)
ifeq ($(origin CC),default)
CC := $(NDK_LLVM_BIN)/clang
endif
ifeq ($(origin LD),default)
LD := $(NDK_LLVM_BIN)/ld.lld
endif
ifeq ($(origin OBJCOPY),undefined)
OBJCOPY := $(NDK_LLVM_BIN)/llvm-objcopy
endif

PROFILE_BIN ?=
DIAGNOSTIC_PID ?= 1
SIGNING_KEY ?= $(HOME)/.age/keys/age_ed25519_private.pem

CFLAGS := --target=aarch64-none-elf -std=gnu11 -Os -Wall -Wextra -Werror
CFLAGS += -ffreestanding -nostdlib -fno-builtin -fno-stack-protector
CFLAGS += -fno-pic -fno-pie -I$(ROOT)/include
CFLAGS += -MMD -MP
CFLAGS += -DAGE_DIAGNOSTIC_PID=$(DIAGNOSTIC_PID)

.PHONY: all clean verify signed check-profile

all: module.xox

check-profile:
	@test -n "$(PROFILE_BIN)" || { echo "ERROR: set PROFILE_BIN to a 256-byte Arrogance profile"; exit 2; }
	@test -f "$(PROFILE_BIN)" || { echo "ERROR: profile not found: $(PROFILE_BIN)"; exit 2; }
	@test "$$(wc -c < "$(PROFILE_BIN)")" -eq 256 || { echo "ERROR: profile must be 256 bytes"; exit 2; }

profile.bin: check-profile
	cp "$(PROFILE_BIN)" $@

entry.o: entry.c
	$(CC) $(CFLAGS) -c $< -o $@

profile.o: profile.bin
	$(OBJCOPY) -I binary -O elf64-littleaarch64 -B aarch64 $< $@

module.o: entry.o profile.o
	$(LD) -r entry.o profile.o -o $@

module.xox: module.o manifest.json
	python3 $(ROOT)/scripts/elf2xox.py module.o --manifest manifest.json \ -o module.xox

signing.bin: module.xox
	@test -f $@

verify: module.xox
	python3 $(ROOT)/scripts/xox4_tool.py verify module.xox

signed: module.xox
	python3 $(ROOT)/scripts/xox4_tool.py sign-ed25519 \
		module.xox $(SIGNING_KEY) -o module.signed.xox

clean:
	rm -f entry.o entry.d profile.o profile.bin module.o module.xox \
		module.signed.xox signing.bin

-include entry.d
