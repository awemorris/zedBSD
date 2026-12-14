/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ISO C alternative spellings of operators (C17 7.9).
 *
 * C++ has these spellings as keywords, so the header defines nothing
 * there.
 */

#ifndef LIBC_ISO646_H
#define LIBC_ISO646_H

#ifndef __cplusplus
#define and	&&
#define and_eq	&=
#define bitand	&
#define bitor	|
#define compl	~
#define not	!
#define not_eq	!=
#define or	||
#define or_eq	|=
#define xor	^
#define xor_eq	^=
#endif

#endif
