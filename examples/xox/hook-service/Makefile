ROOT := ../../..
NDK_LLVM_BIN := $(shell dirname "$$(command -v clang 2>/dev/null)" 2>/dev/null)
ifeq ($(origin CC),default)
CC := $(NDK_LLVM_BIN)/clang
endif

SIGNING_KEY ?= $(HOME)/.age/keys/age_ed25519_private.pem
CFLAGS := --target=aarch64-none-elf -std=gnu11 -Os -Wall -Wextra -Werror
CFLAGS += -ffreestanding -nostdlib -fno-builtin -fno-stack-protector
CFLAGS += -fno-pic -fno-pie -I$(ROOT)/include -MMD -MP

.PHONY: all clean verify signed
all: module.xox

entry.o: entry.c
	$(CC) $(CFLAGS) -c $< -o $@

module.xox: entry.o manifest.json
	python3 $(ROOT)/scripts/elf2xox.py entry.o --manifest manifest.json \
		-o $@

verify: module.xox
	python3 $(ROOT)/scripts/xox4_tool.py verify $<

signed: module.xox
	python3 $(ROOT)/scripts/xox4_tool.py sign-ed25519 \
		module.xox $(SIGNING_KEY) -o module.signed.xox

clean:
	rm -f entry.o entry.d module.xox module.signed.xox

-include entry.d
