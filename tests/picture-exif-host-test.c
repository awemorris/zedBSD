/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of the EXIF orientation's reading (userland/desktop/picture/
 * picture.c) on blocks too short to hold a whole entry: a TIFF header too
 * short has no orientation, and nothing past the block is read (each block
 * is its own allocation, under the address sanitizer).
 */

#include "userland/desktop/picture/picture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(void)
{
	/* "Exif", a little-endian TIFF header, a directory of one entry: orientation 6. */
	static const unsigned char whole[] = {
		'E', 'x', 'i', 'f', 0, 0, 'I', 'I', 42, 0, 8, 0, 0, 0,
		1, 0, 0x12, 0x01, 3, 0, 1, 0, 0, 0, 6, 0, 0, 0
	};
	unsigned char *block;
	size_t size;
	int failed;
	int got;

	failed = 0;
	for (size = 12U; size <= 20U; size++) {
		block = malloc(size);
		if (block == NULL)
			return 1;
		memcpy(block, whole, size);
		got = kl_picture_exif_orientation(block, size);
		if (got != 1) {
			printf("FAIL size %zu: orientation %d\n", size, got);
			failed = 1;
		}
		free(block);
	}

	/* The whole block is still read. */
	got = kl_picture_exif_orientation(whole, sizeof(whole));
	if (got != 6) {
		printf("FAIL whole: orientation %d\n", got);
		failed = 1;
	}
	if (failed == 0)
		printf("picture-exif-host-test: PASS\n");
	return failed;
}
