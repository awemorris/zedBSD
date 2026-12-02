#!/bin/sh
# Package and upload the local x86_64 Clang build cache to the rev-0 release.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
exec "$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/upload-cache.sh" x86_64
