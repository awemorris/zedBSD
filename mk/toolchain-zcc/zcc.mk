TARGET_ZCC_BIN := $(abspath build/zcc/bin)
ZEDBSD_TARGET_ZCC_BIN := $(TARGET_ZCC_BIN)

# Target Triple
ifeq ($(ARCHITECTURE),x86_64)
TARGET_TRIPLE  := x86_64-unknown-zedbsd
else ifeq ($(ARCHITECTURE),i386)
TARGET_TRIPLE  := i386-unknown-zedbsd
else ifeq ($(ARCHITECTURE),arm64)
TARGET_TRIPLE  := aarch64-unknown-zedbsd
else ifeq ($(ARCHITECTURE),armv7)
TARGET_TRIPLE  := armv7-unknown-zedbsd
else ifeq ($(ARCHITECTURE),riscv64)
TARGET_TRIPLE  := riscv64-unknown-zedbsd
else ifeq ($(ARCHITECTURE),riscv32)
TARGET_TRIPLE  := riscv32-unknown-zedbsd
else ifeq ($(ARCHITECTURE),mips64)
TARGET_TRIPLE  := mips64-unknown-zedbsd
else ifeq ($(ARCHITECTURE),mips32)
TARGET_TRIPLE  := mips-unknown-zedbsd
else ifeq ($(ARCHITECTURE),ppc32)
TARGET_TRIPLE  := powerpc-unknown-zedbsd
else ifeq ($(ARCHITECTURE),ppc64)
TARGET_TRIPLE  := powerpc64-unknown-zedbsd
endif

TARGET_SYSROOT := $(abspath $(or $(BUILD),build/$(PLATFORM))/sysroot)

# Toolchain Commands
CC      := $(TARGET_ZCC_BIN)/cc
AS      := $(CC)
LD      := $(TARGET_LLVM_BIN)/ld
AR      := $(TARGET_LLVM_BIN)/ar
RANLIB  := $(TARGET_LLVM_BIN)/ranlib
NM      := $(TARGET_LLVM_BIN)/nm
OBJCOPY := $(TARGET_LLVM_BIN)/objcopy
OBJDUMP := $(TARGET_LLVM_BIN)/objdump
READELF := $(TARGET_LLVM_BIN)/readelf
STRIP   := $(TARGET_LLVM_BIN)/strip
CFLAGS  := --target=$(TARGET_TRIPLE) --sysroot=$(TARGET_SYSROOT)

REPO_ROOT ?= $(abspath $(LLVM_DIR)/../..)
include $(REPO_ROOT)/mk/build-jobs.mk

toolchain-zcc:
