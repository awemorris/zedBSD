/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device number macros where Linux has them.  A program that includes
 * this header asks for them, so they are shown whatever namespace it chose.
 * <sys/types.h> does not show them (glibc does not either), so that a program
 * that includes only that header may use the names as identifiers.
 */

#ifndef LIBC_SYS_SYSMACROS_H
#define LIBC_SYS_SYSMACROS_H

#include <sys/types.h>

#define major(d)	__LIBC_DEV_MAJOR(d)
#define minor(d)	__LIBC_DEV_MINOR(d)
#define makedev(M, m)	__LIBC_DEV_MAKE(M, m)

#endif
