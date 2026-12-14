/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares shared userland ELF stripping support.
 */

#ifndef KERN_USERLAND_ELF_STRIP_H
#define KERN_USERLAND_ELF_STRIP_H

#include <stddef.h>

int elf_strip(const unsigned char *data, size_t size, unsigned char **out, size_t *out_size);

#endif
