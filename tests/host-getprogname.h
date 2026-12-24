/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * For the host programs and host tests built with
 * userland/base/common/command.c: it names the command with getprogname(),
 * which zedBSD's C library has and Linux's do not.  Given to the compiler with
 * -include, this takes the name Linux's C libraries keep; on any other host it
 * is empty.
 */

#ifndef ZEDBSD_TESTS_HOST_GETPROGNAME_H
#define ZEDBSD_TESTS_HOST_GETPROGNAME_H

#if defined(__linux__)

extern char *program_invocation_short_name;

#define getprogname() ((const char *)program_invocation_short_name)

#endif

#endif
