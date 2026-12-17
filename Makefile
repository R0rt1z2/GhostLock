OUTDIR   ?= build
BINARY32 := $(OUTDIR)/ghostlock
BINARY64 := $(OUTDIR)/ghostlock64
BINARYC  := $(OUTDIR)/ghostlock64c

DEFAULT_NDK := $(HOME)/.cache/android-ndk/android-ndk-r27d
NDK      ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT),$(wildcard $(DEFAULT_NDK)))
HOST_OS  := $(shell uname -s)
NDK_HOST ?= $(if $(filter Darwin,$(HOST_OS)),darwin-x86_64,linux-x86_64)
TOOLCHAIN := $(NDK)/toolchains/llvm/prebuilt/$(NDK_HOST)
SYSROOT  := $(TOOLCHAIN)/sysroot
CC       := $(TOOLCHAIN)/bin/clang

SHA256SUM ?= $(if $(shell command -v sha256sum 2>/dev/null),sha256sum,shasum -a 256)
SRCS      := src/gl_root.c src/gl_profile.c src/gl_shell.c src/gl_profiles.c
HEADERS   := src/gl_arch.h src/gl_log.h src/gl_profile.h src/gl_reclaim.h src/gl_shell.h src/gl_slide.h src/gl_ldisc.h src/gl_stamp.h
DEVICES   := $(wildcard src/devices/*.h)

WARN   := -Wall -Wextra -Wpedantic
COMMON := --sysroot=$(SYSROOT) -O2 -g0 $(WARN)
CFLAGS32 := --target=armv7a-linux-androideabi28 $(COMMON) -static -DGL_STATIC_LIBC -Wl,-s
CFLAGS64 := --target=aarch64-linux-android28 $(COMMON) -static -DGL_STATIC_LIBC -Wl,-s
CFLAGSC  := --target=armv7a-linux-androideabi28 $(COMMON) -static -DGL_ARCH_ARM64 -DGL_STATIC_LIBC -Wl,-s

.PHONY: all arm arm64 compat list info clean
all: arm arm64 compat
arm: $(BINARY32)
arm64: $(BINARY64)
compat: $(BINARYC)

$(BINARY32): $(SRCS) $(HEADERS) $(DEVICES) | $(OUTDIR)
ifeq ($(wildcard $(CC)),)
	$(error no NDK found, set NDK=/path/to/android-ndk-r27d or ANDROID_NDK_HOME)
endif
	$(CC) $(CFLAGS32) $(SRCS) -o $@ -pthread
	@$(SHA256SUM) $@

$(BINARY64): $(SRCS) $(HEADERS) $(DEVICES) | $(OUTDIR)
ifeq ($(wildcard $(CC)),)
	$(error no NDK found, set NDK=/path/to/android-ndk-r27d or ANDROID_NDK_HOME)
endif
	$(CC) $(CFLAGS64) $(SRCS) -o $@ -pthread
	@$(SHA256SUM) $@

$(BINARYC): $(SRCS) $(HEADERS) $(DEVICES) | $(OUTDIR)
ifeq ($(wildcard $(CC)),)
	$(error no NDK found, set NDK=/path/to/android-ndk-r27d or ANDROID_NDK_HOME)
endif
	$(CC) $(CFLAGSC) $(SRCS) -o $@ -pthread
	@$(SHA256SUM) $@

list:
	@grep -hoE '\.target = "[^"]+"' $(DEVICES) | sed -E 's/.*"([^"]+)".*/\1/' | sort

info:
	@echo "NDK=$(NDK)"
	@echo "CC=$(CC)"
	@echo "SRCS=$(SRCS)"
	@echo "devices=$(words $(DEVICES))"

$(OUTDIR):
	mkdir -p $@

clean:
	rm -rf $(OUTDIR)
