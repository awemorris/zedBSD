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
 * The test target's relocation types.  The numbers of every type but REL26 are the i386 numbers of
 * the same meaning (R_386_32, PC32, GOT32, PLT32, TLS_LE, 16), so that an object of the test target also
 * works when the tests give it the i386 machine and REL form.  P is the place, S the symbol's address,
 * A the addend, all in the target's byte order.
 */
#define LK_FAKE32_R_NONE	0U	/* nothing */
#define LK_FAKE32_R_ABS		1U	/* a pointer-sized word: S + A */
#define LK_FAKE32_R_PCREL32	2U	/* a 32-bit word: S + A - P (signed 32 bits) */
#define LK_FAKE32_R_GOT		3U	/* a pointer-sized word: the address of the symbol's GOT slot + A */
#define LK_FAKE32_R_PLT		4U	/* a 32-bit word: S + A - P, through the symbol's PLT entry when it has one (R_386_PLT32's number) */
#define LK_FAKE32_R_TLS_IE	15U	/* a 32-bit word: the address of the symbol's initial-exec GOT slot + A (R_386_TLS_IE's number) */
#define LK_FAKE32_R_TPOFF	17U	/* a 32-bit word: the offset of S + A from the thread pointer (local-exec) */
#define LK_FAKE32_R_ABS16	20U	/* a 16-bit word: S + A (must fit signed or unsigned 16 bits) */
#define LK_FAKE32_R_REL26	100U	/* bits 2 to 25 of a 32-bit word: S + A - P, a multiple of 4, signed 26 bits; the other bits stay */

/* The test target's description: ILP32, big endian, ELF32, RELA objects. */
extern const struct zc_target lk_fake32_target;

/* The test target's relocation part, for the linker core's tests. */
extern const struct lk_target_ops lk_fake32_ops;

#endif
