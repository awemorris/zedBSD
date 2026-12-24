/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calling convention between C and the machine code of the just-in-time
 * compilers.
 *
 * The code the macro assembler writes for a machine calls C functions, and is
 * called by C, in that machine's own convention.  That is what the C compiler
 * uses by itself for everything but the x86_64 code of Windows, whose
 * convention a build may have to be told: VM_JIT_ABI names it there, and is
 * nothing in every other build.  It follows the macro assembler's machine and
 * not the system the build is for, so that the code of Windows can be run by
 * a program of another system.
 *
 * The functions machine code may call:
 *   1. At most four arguments (VM_MASM_ARGS_MAX), each a pointer or an
 *	integer of 32 or 64 bits: no double, structure or bool, and no
 *	variable arguments.
 *   2. The result is an int, an integer of 64 bits, a pointer or nothing.
 *	The high 32 bits of an int's register may be anything, so it is
 *	compared as 32 bits (vm_masm_branch32_imm) or becomes the exit's
 *	status as it is.  A function that gives a bool is called through one
 *	that makes an int of it.
 *   3. VM_JIT_ABI is written in the declaration, the definition and the type
 *	of the table or member that holds the function's address, between the
 *	type of the result and the name.  The address is made an integer in
 *	one place of the compilers (vm_jit_bl_callee) and one of the macro
 *	assembler's self-test (check_address in masm-check.c), after an
 *	assignment to a member of the function's own type, because the
 *	compiler checks the convention in an assignment and not in a cast.
 *   4. C calls machine code through a pointer to a function whose type has
 *	VM_JIT_ABI.
 */

#ifndef KEILAND_BROWSER_VM_JIT_ABI_H
#define KEILAND_BROWSER_VM_JIT_ABI_H

#include "userland/desktop/portable.h"
#include "vm/jit/masm.h"

/* The calling convention of every function machine code calls and of machine code that C calls. */
#if VM_MASM_ARCH == VM_MASM_ARCH_X86_64_WIN64
#define VM_JIT_ABI	PORTABLE_ABI_MS
#else
#define VM_JIT_ABI
#endif

/* A function of that convention whose arguments are not known here: only its address is used. */
typedef void (VM_JIT_ABI *vm_jit_function)(void);

#endif
