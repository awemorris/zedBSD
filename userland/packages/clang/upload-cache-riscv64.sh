#!/bin/sh
# Package and upload the local riscv64 Clang build cache to R2 under a versioned name.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
exec "$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/upload-cache.sh" riscv64
