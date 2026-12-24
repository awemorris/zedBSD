/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * For the host tests that build userland/base/common/command.c: it names the
 * command with getprogname(), which the zedBSD C library has and the host's
 * may not.  Given to the compiler with -include, this takes the name the
 * GNU C library keeps.
 */

#ifndef ZEDBSD_TESTS_HOST_GETPROGNAME_H
#define ZEDBSD_TESTS_HOST_GETPROGNAME_H

extern char *program_invocation_short_name;

#define getprogname() ((const char *)program_invocation_short_name)

#endif
