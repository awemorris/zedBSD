/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A toy assembler target for the tests of the assembler core: instructions
 * t.nop, t.abs8, t.abs32, t.rel32, t.keep and t.relkeep, data relocation
 * numbers 110 to 115, code padding with 0xCC, and the directives .toyflag,
 * .toystate and .toyconst.  A second table has passes (may_relax) and the
 * instructions t.br and t.imm that are short or long.
 */

#ifndef ZCC_TESTS_UNIT_AS_TOY_H
#define ZCC_TESTS_UNIT_AS_TOY_H

#include "lib/zc.h"
#include "as/as.h"

/* The toy target's operations, for as_assemble_ops. */
extern const struct as_target_ops as_toy_ops;

/* The same target with may_relax, t.br, t.imm and code padding with 0xDD. */
extern const struct as_target_ops as_toy_relax_ops;

#endif
