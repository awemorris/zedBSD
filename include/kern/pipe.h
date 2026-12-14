/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */
#ifndef KERN_KERN_PIPE_H
#define KERN_KERN_PIPE_H

#include <uapi/limits.h>

struct file;
struct file_ops;

/* What a pipe holds before a writer waits (4 pages; Linux holds 16). */
#define KERN_PIPE_CAPACITY	16384U
#define KERN_PIPE_BUF	512U

_Static_assert(
	KERN_PIPE_CAPACITY >= KERN_PIPE_BUF,
	"pipe capacity must preserve PIPE_BUF atomic writes");

#if !KERN_UAPI_HOST_LIBC
_Static_assert(KERN_PIPE_BUF == PIPE_BUF, "PIPE_BUF of <limits.h> is the kernel's");
#endif

int
pipe_create(
	int flags,
	struct file **read_file,
	struct file **write_file);
int
pipe_file_is_pipe(
	const struct file *file);

unsigned
pipe_count(void);

extern const struct file_ops fifo_file_ops;

#endif
