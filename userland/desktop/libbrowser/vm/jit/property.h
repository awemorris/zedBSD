/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The short functions the machine code of the named-property and global
 * instructions calls (baseline-property.c).  Each answers what the
 * instruction's inline cache answers without calling anything, and else runs
 * the instruction's cached read or write (property.c).
 *
 * run->pc is at the instruction; regs is its frame's registers, cache the
 * instruction's entry and operands its register operands in 16 bits each, the
 * first in the low half (a global instruction has one).  Each returns 0, or
 * the status the machine code leaves with.
 */

#ifndef KEILAND_BROWSER_VM_JIT_PROPERTY_H
#define KEILAND_BROWSER_VM_JIT_PROPERTY_H

#include "vm/bytecode.h"
#include "vm/interpreter-run.h"
#include "vm/jit/abi.h"
#include "vm/vm.h"

#include <stdint.h>

/* The bits of one register operand in the operands' argument. */
#define VM_JIT_PROPERTY_REGISTER_BITS	16U

/* The largest register the operands' argument holds. */
#define VM_JIT_PROPERTY_REGISTER_MAX	0xFFFFU

/* get_prop: the destination, then the base. */
int VM_JIT_ABI vm_jit_get_prop(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t operands);

/* get_prop of "length", which a string answers itself: the same operands. */
int VM_JIT_ABI vm_jit_get_length(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t operands);

/* put_prop: the base, then the value. */
int VM_JIT_ABI vm_jit_put_prop(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t operands);

/* get_global and get_global_typeof: the destination. */
int VM_JIT_ABI vm_jit_get_global(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t operands);

/* put_global: the value. */
int VM_JIT_ABI vm_jit_put_global(struct interpreter *run, vm_value *regs, const struct vm_inline_cache *cache, uint32_t operands);

#endif
