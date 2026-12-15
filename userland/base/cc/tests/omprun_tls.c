/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The static thread-local area omprun gives a test program's threadprivate
 * variables.  It is a _Thread_local array of the host, so this file is
 * written in C11 and is not part of the C89 sources.
 *
 * omprun asks for the area's offset from the thread pointer and its size
 * and alignment (filling struct x64run_tls), and the __zomp_fork shim calls
 * the function here on each thread to copy the program's .tdata image into
 * the thread's copy of the area and clear the rest before the thread first
 * calls the body.  A program whose thread-local data does not fit the area
 * is refused at load time.
 */

#include <stddef.h>
#include <stdint.h>
