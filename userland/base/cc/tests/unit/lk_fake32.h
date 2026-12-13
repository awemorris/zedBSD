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

/*
 * The test target's relocation types (for an object's relocations; none is a real machine's).
 * P is the place, S the symbol's address, A the addend, all in the target's byte order.
 */
#define LK_FAKE32_R_NONE	0U	/* nothing */
#define LK_FAKE32_R_ABS		1U	/* a pointer-sized word: S + A */
#define LK_FAKE32_R_PCREL32	2U	/* a 32-bit word: S + A - P (signed 32 bits) */
#define LK_FAKE32_R_ABS16	3U	/* a 16-bit word: S + A (must fit signed or unsigned 16 bits) */
#define LK_FAKE32_R_GOT32	4U	/* a 32-bit word: the address of the symbol's GOT slot + A */
#define LK_FAKE32_R_TPOFF	5U	/* a 32-bit word: the offset of S + A from the thread pointer (local-exec) */
#define LK_FAKE32_R_REL26	6U	/* the low 26 bits (bits 2 to 25 hold the value, 0 and 1 stay) of a 32-bit word: S + A - P, a multiple of 4, signed 26 bits; the other bits stay */

/* The test target's description: ILP32, big endian, ELF32, RELA objects. */
extern const struct zc_target lk_fake32_target;

/* The test target's relocation part, for the linker core's tests. */
extern const struct lk_target_ops lk_fake32_ops;

#endif
