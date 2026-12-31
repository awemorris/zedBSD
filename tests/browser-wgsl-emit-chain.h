/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The check of a translated module's ways into memory, used by the
 * translation's host test and its fuzzer: every index that is no constant is
 * held below a bound.
 */

#ifndef BROWSER_WGSL_EMIT_CHAIN_H
#define BROWSER_WGSL_EMIT_CHAIN_H

#include <stddef.h>
#include <stdint.h>

/*
 * NULL when every index of every access chain of the module is a constant or
 * the smaller of a value and a bound (a constant, or a run-time length made at
 * least 1, less 1), and no instruction indexes a vector with a value of its
 * own; else a static text saying what was found.
 */
const char *emit_chain_check(const uint32_t *words, size_t count);

#endif
