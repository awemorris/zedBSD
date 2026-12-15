/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks where major(), minor() and makedev() are shown.  As in glibc they
 * are macros of <sys/sysmacros.h> only: a program that includes only
 * <sys/types.h> may use the three names as identifiers (BUG-811), and one
 * that includes <sys/sysmacros.h> gets the device number split.
 *
 * Build and run from the top of the tree:
 *   for c in TYPES_ONLY SYSMACROS; do
 *     cc -std=c99 -O2 -Wall -Wextra -Werror -ffreestanding -nostdinc \
 *        -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
 *        -isystem include/libc -Iinclude -D$c \
 *        tests/sysmacros-libc-host-test.c -o build/tmp/sysmacros-$c &&
 *     build/tmp/sysmacros-$c; echo "$c: $?"
 *   done
 */

#include <sys/types.h>

#if defined(TYPES_ONLY)

/* The three names are plain identifiers here, as Linux code uses them. */
int major(void);
int minor(void);
int makedev(void);

/* A function-like use and an identifier use must both compile. */
int
main(void)
{
	int (*p)(void) = major;
	int (*q)(void) = minor;
	int (*r)(void) = makedev;

	return (p == 0 || q == 0 || r == 0);
}

int major(void) { return 1; }
int minor(void) { return 2; }
int makedev(void) { return 3; }

#elif defined(SYSMACROS)

#include <sys/sysmacros.h>

int
main(void)
{
	dev_t d = makedev(3, 5);

	if (major(d) != 3)
		return 1;
	if (minor(d) != 5)
		return 2;
	if (major(makedev(0xffff, 0xffff)) != 0xffff)
		return 3;
	return 0;
}

#else
#error "define TYPES_ONLY or SYSMACROS"
#endif
