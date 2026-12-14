/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device number macros where Linux has them.  A program that includes
 * this header asks for them, so they are shown whatever namespace it chose;
 * <sys/types.h> shows the same macros in the default namespace, as BSD does.
 */

#ifndef LIBC_SYS_SYSMACROS_H
#define LIBC_SYS_SYSMACROS_H

#include <sys/types.h>

#ifndef major
#define major(d)	__LIBC_DEV_MAJOR(d)
#endif
#ifndef minor
#define minor(d)	__LIBC_DEV_MINOR(d)
#endif
#ifndef makedev
#define makedev(M, m)	__LIBC_DEV_MAKE(M, m)
#endif

#endif
