/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Response files: an argument @file of a command stands for the arguments
 * written in the file.
 *
 * The files are read by the rules that the manuals of GCC and of the GNU
 * binary utilities give:
 *
 * - the arguments are separated by white space;
 * - an argument with white space in it is written in single or double quotes;
 * - a backslash takes the character after it as it is, in quotes too;
 * - an argument @file in a file is read in the same way, the name being
 *   relative to the working directory, not to the file that names it;
 * - an argument @file whose file cannot be opened stays as it is.
 *
 * This part of the library uses the standard C library alone and nothing of
 * zc.h, so that other commands than the compiler's build it into theirs.
 */

#ifndef ZC_ARGS_H
#define ZC_ARGS_H

#include <stddef.h>

/*
 * The most response files that one command line reads, nested or not.  A file
 * that names itself, directly or through others, ends here.
 */
#define ZC_ARGS_FILES_MAX	2000U

/*
 * The most bytes that the response files of one command line hold together.
 */
#define ZC_ARGS_BYTES_MAX	(64UL * 1024UL * 1024UL)

/*
 * The arguments of a command after its response files are read.
 *
 * values has the layout of the argv of main: count strings and a NULL.  The
 * strings are the structure's own.
 */
struct zc_args {
	int count;
	char **values;
	size_t capacity;	/* the pointers there is room for in values */
};

/*
 * Reads the response files of a command line: 0, or -1 with a message in
 * error.
 *
 * argv[0] is never a response file.  The message has no program name and no
 * newline, and is cut to error_size bytes.  After -1 args holds nothing.
 */
int zc_args_expand(struct zc_args *args, int argc, char **argv, char *error, size_t error_size);

/*
 * Frees the arguments.
 */
void zc_args_free(struct zc_args *args);

#endif
