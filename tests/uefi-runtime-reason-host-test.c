/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/drivers/platform/pcat/uefi-runtime-reason.c: the
 * sentence the kernel logs when the boot gave it no UEFI runtime services.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     tests/uefi-runtime-reason-host-test.c \
 *     src/drivers/platform/pcat/uefi-runtime-reason.c \
 *     -o build/uefi-runtime-reason-host-test && \
 *     ./build/uefi-runtime-reason-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/drivers/platform/pcat/uefi-runtime-reason.h"

/* The loader's status word: a code and its detail. */
#define LOADER(code, detail) ((uint64_t)(((code) & 0xffU) | ((uint32_t)(detail) << 8)))

/* How many checks failed. */
static int failures;

/* Checks the sentence of a status word contains a text. */
static void
expect_text(
	uint64_t status,
	const char *wanted,
	const char *what)
{
	char text[160];
	size_t length;

	/* Writes the sentence and looks for the wanted words in it. */
	length = drv_pcat_uefi_runtime_reason(status, text, sizeof(text));
	if (strstr(text, wanted) == NULL || length != strlen(text)) {
		printf("FAIL: %s: \"%s\"\n", what, text);
		failures++;
	}
}

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	char small[8];
	size_t length;

	/* A boot with no runtime part says so. */
	expect_text(0, "no runtime services", "a boot with no runtime part");

	/* The loader's reasons are named, with their details. */
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(9, 0), "uefi-runtime=off", "disabled");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(3, 345), "need 345 MiB", "window too small");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(8, 1), "five-level paging", "page table, LA57");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(8, 2), "page pool", "page table, pool");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(8, 77), "reason 77", "page table, other");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(6, 9), "EFI error 9", "refused");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | LOADER(200, 0), "reason 200", "unknown code");

	/* A status the loader left clear and the HAL dropped says the HAL did it. */
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | ((uint64_t)UEFI_RUNTIME_HAL_ENVELOPE << UEFI_RUNTIME_STATUS_HAL_SHIFT), "HAL dropped", "HAL envelope");
	expect_text(UEFI_RUNTIME_STATUS_PRESENT | ((uint64_t)UEFI_RUNTIME_HAL_DESCRIPTORS << UEFI_RUNTIME_STATUS_HAL_SHIFT), "ranges were not usable", "HAL descriptors");

	/* A present part with nothing wrong and nothing handed over says there is no system table. */
	expect_text(UEFI_RUNTIME_STATUS_PRESENT, "no system table", "nothing recorded");

	/* A short buffer is cut and terminated; no buffer is left alone. */
	length = drv_pcat_uefi_runtime_reason(UEFI_RUNTIME_STATUS_PRESENT | LOADER(9, 0), small, sizeof(small));
	if (length != sizeof(small) - 1U || small[sizeof(small) - 1U] != '\0') {
		printf("FAIL: a short buffer is cut and terminated\n");
		failures++;
	}
	length = drv_pcat_uefi_runtime_reason(0, NULL, 0);
	if (length != 0) {
		printf("FAIL: no buffer is left alone\n");
		failures++;
	}

	/* Reports a failed check. */
	if (failures != 0) {
		printf("uefi-runtime-reason-host-test: %d FAILED\n", failures);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check passed. */
	printf("uefi-runtime-reason-host-test: PASS\n");
	return EXIT_SUCCESS;
}
