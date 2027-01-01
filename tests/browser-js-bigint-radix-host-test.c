/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the radixes vm_bigint_from_digits takes: 2, 8, 10 and 16 make the
 * number their digits are, and one below 2 or above 16 is EINVAL and makes
 * nothing.  The digits are few, so that a refusal that is missing shows as an
 * answer and not as a write past the number's room.
 */

#include "page/page.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* One numeral: its radix, and the status and the number wanted (0 when it is refused). */
struct radix_case {
	const char *digits;
	int radix;
	int status;
	int64_t number;
};

static const struct radix_case cases[] = {
	{ "101", 2, 0, 5 },
	{ "777", 8, 0, 511 },
	{ "1234567890123", 10, 0, 1234567890123LL },
	{ "fFfF", 16, 0, 65535 },
	{ "", 16, EINVAL, 0 },
	{ "g", 16, EINVAL, 0 },
	{ "0", 0, EINVAL, 0 },
	{ "0", 1, EINVAL, 0 },
	{ "1", 17, EINVAL, 0 },
	{ "z", 36, EINVAL, 0 }
};

static int radix_check(struct vm_heap *heap, const struct radix_case *wanted);

int
main(void)
{
	struct page *page;
	size_t index;
	int error;
	int failed;

	/* A page, for its heap. */
	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		printf("browser-js-bigint-radix-host-test: FAIL (page_create %d)\n", error);
		return 1;
	}

	/* Each numeral. */
	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		failed |= radix_check(page->heap, &cases[index]);
	page_destroy(page);
	if (failed) {
		printf("browser-js-bigint-radix-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded. */
	printf("browser-js-bigint-radix-host-test: PASS\n");
	return 0;
}

/* Makes one numeral's number and compares it; tells whether it is not the one wanted. */
static int
radix_check(
	struct vm_heap *heap,
	const struct radix_case *wanted)
{
	vm_value got;
	vm_value want;
	size_t mark;
	int status;
	int failed;

	/* The two numbers, registered while they are made. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &got);
	vm_pin_local(heap, &want);
	status = vm_bigint_from_digits(heap, wanted->digits, strlen(wanted->digits), wanted->radix, 0, &got);
	failed = status != wanted->status;
	if (failed)
		printf("FAIL: \"%s\" in radix %d: status %d, want %d\n", wanted->digits, wanted->radix, status, wanted->status);

	/* The number, when there is to be one. */
	if (!failed && status == 0) {
		status = vm_bigint_from_int64(heap, wanted->number, &want);
		if (status != 0 || !vm_strict_equals(got, want)) {
			printf("FAIL: \"%s\" in radix %d: another number\n", wanted->digits, wanted->radix);
			failed = 1;
		}
	}
	vm_pin_leave(heap, mark);
	return failed;
}
