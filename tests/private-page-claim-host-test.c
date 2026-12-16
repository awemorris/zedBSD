/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the rule that decides how a fault may hold a private
 * page (src/kern/vm/private-page-logic.h).
 *
 * The rule has four inputs: busy (0 or 1), resident (0 or 1), the number of
 * running operations and the number of pins.  Only whether the last two are
 * zero matters, so each is tried at 0, 1, 2 and UINT_MAX, which makes 64
 * combinations; every one is compared with the expected answer in the table
 * below.  The table is written from the rule, not from a run of the code:
 *
 *   - a page that is busy, or has an operation running, waits;
 *   - otherwise a page with no pins is owned, resident or not;
 *   - otherwise (pinned, not busy, no operation) a resident page is
 *     pinned and a page with no frame waits.
 *
 * cc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
 *    tests/private-page-claim-host-test.c -o <out> && <out>
 *
 * The same check is built with -m32.
 */

#include "../src/kern/vm/private-page-logic.h"

#include <limits.h>
#include <stdio.h>

/* How many values of a count are tried: 0, 1, 2 and UINT_MAX. */
#define COUNT_VALUES	4

/* The values of a count that are tried, in the order of the table. */
static const unsigned count_values[COUNT_VALUES] = { 0U, 1U, 2U, UINT_MAX };

/* The short names the table is written with. */
#define W	VM_PRIVATE_CLAIM_WAIT
#define O	VM_PRIVATE_CLAIM_OWN
#define P	VM_PRIVATE_CLAIM_PIN

/*
 * The expected answer for each combination.
 *
 * The first index is busy, the second is resident, the third is the
 * operation count and the fourth is the pin count; the last two are
 * indexes into count_values.
 */
static const enum vm_private_claim expected[2][2][COUNT_VALUES][COUNT_VALUES] = {
	/* busy = 0 */
	{
		/* resident = 0 */
		{
			/* no operation: owned without pins, waits behind pins */
			{ O, W, W, W },
			/* operations 1, 2 and UINT_MAX: always waits */
			{ W, W, W, W },
			{ W, W, W, W },
			{ W, W, W, W }
		},
		/* resident = 1 */
		{
			/* no operation: owned without pins, pinned behind pins */
			{ O, P, P, P },
			{ W, W, W, W },
			{ W, W, W, W },
			{ W, W, W, W }
		}
	},
	/* busy = 1: always waits */
	{
		{
			{ W, W, W, W },
			{ W, W, W, W },
			{ W, W, W, W },
			{ W, W, W, W }
		},
		{
			{ W, W, W, W },
			{ W, W, W, W },
			{ W, W, W, W },
			{ W, W, W, W }
		}
	}
};

/* The number of combinations that gave the wrong answer. */
static unsigned failures;

/* The number of combinations that were compared. */
static unsigned checks;

/* Names an answer for the failure message. */
static const char *
claim_name(
	enum vm_private_claim claim)
{
	/* Names each answer. */
	if (claim == VM_PRIVATE_CLAIM_WAIT)
		return "WAIT";
	if (claim == VM_PRIVATE_CLAIM_OWN)
		return "OWN";
	if (claim == VM_PRIVATE_CLAIM_PIN)
		return "PIN";

	/* An answer outside the enumeration. */
	return "?";
}

/* Compares every combination with the table. */
int
main(void)
{
	int busy;
	int resident;
	int operation_index;
	int pin_index;
	enum vm_private_claim got;
	enum vm_private_claim want;

	/* Tries every combination of the four inputs. */
	for (busy = 0; busy < 2; busy++) {
		for (resident = 0; resident < 2; resident++) {
			for (operation_index = 0;
			     operation_index < COUNT_VALUES;
			     operation_index++) {
				for (pin_index = 0;
				     pin_index < COUNT_VALUES;
				     pin_index++) {
					got = vm_private_page_claim(busy,
					    resident,
					    count_values[operation_index],
					    count_values[pin_index]);
					want = expected[busy][resident][operation_index][pin_index];
					checks++;

					/* Reports a combination that gave the wrong answer. */
					if (got != want) {
						failures++;
						printf("FAIL busy=%d resident=%d operations=%u pins=%u: got %s, want %s\n",
						    busy,
						    resident,
						    count_values[operation_index],
						    count_values[pin_index],
						    claim_name(got),
						    claim_name(want));
					}
				}
			}
		}
	}

	/* Reports the outcome of the whole run. */
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: every combination gave the expected answer. */
	printf("PASS\n");
	return 0;
}
