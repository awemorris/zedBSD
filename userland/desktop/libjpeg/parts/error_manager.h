/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the library does about errors and warnings until a program replaces it.
 *
 * The module defines the public function jpeg_std_error(), which fills in every
 * member of the program's error manager:
 *
 * error_exit prints the message with output_message, ends the object with
 * jpeg_destroy() and ends the process with a failure.  It does not return.
 *
 * emit_message takes a level below zero as a warning and any other as a trace
 * message.  It counts every warning in num_warnings, and prints the first one of
 * an image, or all of them when trace_level is 3 or more.  It prints a trace
 * message when its level is not above trace_level.
 *
 * output_message prints the message and a line break to the standard error.
 *
 * format_message writes the text of msg_code with the numbers or the string of
 * msg_parm.  The buffer has JMSG_LENGTH_MAX characters.
 *
 * reset_error_mgr forgets the last message and the count of the warnings, and
 * leaves trace_level alone.
 *
 * All of them call each other through the members of the error manager, so that a
 * program can replace any one.
 */

#ifndef ZJPEG_ERROR_MANAGER_H
#define ZJPEG_ERROR_MANAGER_H

#include <stddef.h>
#include <stdio.h>

#include <jpeglib.h>

/* The number of numbers a message can have. */
#define ZJPEG_ERROR_NUMBERS 8

/*
 * Writes a message.
 *
 * `format` comes from the library's table or from one a program added, and it is
 * not trusted.  Understood are "%%", and conversions made of the flags "-+ #0", a
 * width, a precision, the length letters h and l, and one of d i u o x X c s.  A
 * length letter is ignored.  s takes `text`, of which at most `text_size`
 * characters are read.  Each other conversion takes the next one of the
 * ZJPEG_ERROR_NUMBERS `numbers`, and zero after the last.  Anything else after a
 * percent sign is copied as it stands.
 *
 * Output: at most `size` characters, with a terminating zero whenever `size` is
 * not zero.  What does not fit is cut off.
 */
void zjpeg_error_format(const char *format, const int *numbers, const char *text, size_t text_size, char *output,
	size_t size);

#endif
