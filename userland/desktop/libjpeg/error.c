/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib AND IJG
 */

/*
 * The errors and warnings the library raises through the program's error
 * manager.  The standard error manager (jpeg_std_error) is
 * parts/error_manager.c.
 */

#include "internal.h"

#include <stdlib.h>

/* Raises an error with no parameter; error_exit does not return. */
void
jpeg_compat_fail(
	j_common_ptr cinfo,
	int code)
{
	/* The message, then the program's exit. */
	jpeg_compat_fail_number(cinfo, code, 0, 0);
}

/* Raises an error with two numbers for its message; error_exit does not return. */
void
jpeg_compat_fail_number(
	j_common_ptr cinfo,
	int code,
	int first,
	int second)
{
	/* The message's code and numbers. */
	cinfo->err->msg_code = code;
	cinfo->err->msg_parm.i[0] = first;
	cinfo->err->msg_parm.i[1] = second;

	/* The program's exit; one that returns breaks libjpeg's contract, so the process ends. */
	cinfo->err->error_exit(cinfo);
	exit(EXIT_FAILURE);
}

/* Emits a warning (the data is corrupt but decoding goes on). */
void
jpeg_compat_warn(
	j_common_ptr cinfo,
	int code)
{
	/* The message's code, then the warning level (-1). */
	cinfo->err->msg_code = code;
	cinfo->err->emit_message(cinfo, -1);
}
