/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Compares the memchr() and strlen() of the C library with byte loops, for
 * every alignment and place in a page whose next page cannot be read.
 *
 * sh tests/libc-string-scan-host-test.sh
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

/* The functions under test, cut out of the library's source by the script, under names of their own beside the host's. */
#define memchr zed_memchr
#define strlen zed_strlen
void *zed_memchr(const void *memory, int character, size_t count);
size_t zed_strlen(const char *string);
#include "libc-string-scan-under-test.c"

/* The longest block tried. */
#define TEST_LENGTH_MAX 40U

static unsigned failures;

static void check(int condition, const char *name, size_t length, size_t place);

/*
 * Runs the comparisons.
 */
int
main(
	void)
{
	unsigned char *page;
	unsigned char *block;
	size_t size;
	size_t length;
	size_t place;
	size_t index;

	/* Two pages, the second one closed: a read past the block's page ends the test. */
	size = (size_t)sysconf(_SC_PAGESIZE);
	page = mmap(NULL, size * 2U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED)
		return 2;
	if (mprotect(page + size, size, PROT_NONE) != 0)
		return 2;

	/* Every length that ends with the page, so that every alignment comes up, and every place of the byte. */
	for (length = 1; length <= TEST_LENGTH_MAX; length++) {
		block = page + size - length;
		for (place = 0; place < length; place++) {
			/* The neighbours of the wanted value are those a word trick confuses with it. */
			for (index = 0; index < length; index++)
				block[index] = index % 2U == 0 ? 0x81U : 0x7fU;
			block[place] = 0x80U;
			check(zed_memchr(block, 0x80, length) == block + place, "memchr", length, place);
			check(zed_memchr(block, 0x180, (size_t)-1) == block + place, "memchr of a longer count", length, place);
			check(zed_memchr(block, 0x01, length) == NULL, "memchr without the byte", length, place);
			check(zed_memchr(block, 0x80, place) == NULL, "memchr before the byte", length, place);

			/* The same place as the end of a string. */
			block[place] = 0;
			if (place != 0)
				block[place - 1U] = 0x01U;
			check(zed_strlen((const char *)block) == place, "strlen", length, place);
		}
	}

	/* Reports the comparisons. */
	if (failures != 0)
		return 1;
	printf("libc-string-scan: PASS\n");
	return 0;
}

/* Counts a comparison that failed and names it. */
static void
check(
	int condition,
	const char *name,
	size_t length,
	size_t place)
{
	/* Nothing is written for one that holds. */
	if (condition)
		return;
	printf("FAIL: %s: length %zu, place %zu\n", name, length, place);
	failures++;
}
