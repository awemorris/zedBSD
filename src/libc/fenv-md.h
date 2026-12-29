/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_MD_H
#define LIBC_FENV_MD_H

/*
 * Selects the machine layer of the floating-point environment.
 *
 * Each layer provides the same static functions over abstract values, the
 * exception flags and rounding directions <fenv.h> defines:
 *
 *	fenv_md_test(flags)		the flags among `flags' that are raised
 *	fenv_md_clear(flags)		lowers the flags
 *	fenv_md_raise(flags)		raises the flags
 *	fenv_md_get_round()		the rounding direction, or -1 if none
 *	fenv_md_flt_rounds()		the value FLT_ROUNDS has now (hardware layers only)
 *	fenv_md_set_round(direction)	sets the rounding direction
 *	fenv_md_get_env(env)		stores the environment
 *	fenv_md_env_valid(env)		whether the environment may be loaded
 *	fenv_md_set_env(env)		loads a valid environment
 *	fenv_md_default_env()		loads the default environment
 *	fenv_md_hold()			lowers every flag and stops traps
 *
 * The architecture is chosen by name, the same way <fenv.h> chooses the
 * layout of fenv_t.
 */

#if defined(__x86_64__)
#include "fenv-md-x86_64.h"
#elif defined(__aarch64__)
#include "fenv-md-aarch64.h"
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
#include "fenv-md-riscv64.h"
#else
#include "fenv-md-soft.h"
#endif

#endif
