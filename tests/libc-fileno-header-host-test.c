/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compile-only test of the header declaration of fileno: stdio.h declares
 * it with a FILE * parameter, and unistd.h included as well does not
 * declare it a second time with another type.  With FILENO_ONLY_UNISTD set
 * only unistd.h is included, and the use of fileno must then be refused
 * (the declaration belongs to stdio.h).
 */

#ifndef FILENO_ONLY_UNISTD
#include <stdio.h>
#endif
#include <unistd.h>

#ifdef FILENO_ONLY_UNISTD
typedef struct __stdio_file FILE;
#endif

int (*use_fileno)(FILE *) = fileno;

int
call_fileno(FILE *stream)
{
	return fileno(stream);
}
