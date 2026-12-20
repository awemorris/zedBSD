# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Mikuscape for Windows on aarch64 with llvm-mingw: cmake -DCMAKE_TOOLCHAIN_FILE=<this> -DLLVM_MINGW=<root>.
# The toolchain is the one mikuterm's build uses.
include(${CMAKE_CURRENT_LIST_DIR}/../../../terminal/win32/cmake/llvm-mingw-aarch64.cmake)
