/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A target that exists only for the tests of the linker core: 32-bit,
 * big endian, RELA objects, with a few relocation types of its own.  It
 * lets the core's 32-bit and big-endian paths be tested before any real
 * 32-bit target has a relocation part.
 */

#ifndef ZCC_TESTS_UNIT_LK_FAKE32_H
#define ZCC_TESTS_UNIT_LK_FAKE32_H

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/* The test target's description: ILP32, big endian, ELF32, RELA objects. */
extern const struct zc_target lk_fake32_target;

/* The test target's relocation part, for the linker core's tests. */
extern const struct lk_target_ops lk_fake32_ops;

#endif
