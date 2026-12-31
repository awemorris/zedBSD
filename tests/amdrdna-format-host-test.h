/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/amdrdna-format-image.c reaches inside vk-resource.c for
 * tests/amdrdna-format-host-test.c.
 */

#ifndef TESTS_AMDRDNA_FORMAT_HOST_TEST_H
#define TESTS_AMDRDNA_FORMAT_HOST_TEST_H

#include <stdbool.h>
#include <stdint.h>

/* Reports whether a 64x32 image of one level, a format and usages is made, and its bytes a texel and a row. */
bool test_format_image(uint32_t format, uint32_t usage, uint32_t *texel_bytes, uint32_t *pitch);

#endif
