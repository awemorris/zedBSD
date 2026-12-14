/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SYS_UN_H
#define LIBC_SYS_UN_H

#include <features.h>
#include <stddef.h>
#include <sys/socket.h>
#include <uapi/un.h>

#if __LIBC_BSD_VISIBLE
#include <string.h>

/* The length of a local address up to the end of its path, without the NUL. */
#define SUN_LEN(su) \
	(offsetof(struct sockaddr_un, sun_path) + strlen((su)->sun_path))
#endif

#endif
