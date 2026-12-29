/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floating-point exception control shared by the files of the mathematical
 * library.
 *
 * By default the compiler assumes no code inspects floating-point exception
 * flags, so it may hoist an operation from inside a guarded branch ahead of
 * the branch condition and raise spurious exceptions such as FE_OVERFLOW or
 * FE_INEXACT on ordinary inputs.  On targets whose environment uses hardware
 * exception flags, setting the Clang fp exceptions mode to maytrap prevents
 * speculative hoisting of floating-point operations across branches while
 * avoiding the extra inexact operations introduced by strict FENV_ACCESS.
 */

#ifndef LIBC_MATH_FENV_H
#define LIBC_MATH_FENV_H

#include <fenv.h>

#if defined(__clang__) && defined(__ZED_FENV_HARDWARE)
#pragma clang fp exceptions(maytrap)
#endif

#endif
