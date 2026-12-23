/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs on the host what a USB storage device's detach decides to do with its
 * disk (include/drivers/usb/usb-storage-removal.h), for every combination of
 * a revoked medium, the answer of the removal and the device going away.
 *
 * Build and run it with tests/usb-storage-removal-host-test.sh.  The last
 * line of a run that passes is "usb-storage-removal-host-test: PASS".
 */

#include <drivers/usb/usb-storage-removal.h>
#include <stdio.h>

/* One combination and the step it must give. */
struct removal_case {
	int revoked;
	int error;
	int force;
	enum storage_removal_step step;
};

/* The combinations: a removal that passed, a busy disk, and another failure. */
static const struct removal_case cases[] = {
	/* Removed or retired: destroyed, whatever else holds. */
	{ 0, 0, 0, STORAGE_REMOVAL_DESTROY },
	{ 0, 0, 1, STORAGE_REMOVAL_DESTROY },
	{ 1, 0, 0, STORAGE_REMOVAL_DESTROY },
	{ 1, 0, 1, STORAGE_REMOVAL_DESTROY },
	/* In use and only asked to detach: wait. */
	{ 0, EBUSY, 0, STORAGE_REMOVAL_WAIT },
	{ 1, EBUSY, 0, STORAGE_REMOVAL_WAIT },
	/* In use and the device gone: revoke and tell, also when I/O failures revoked it first. */
	{ 0, EBUSY, 1, STORAGE_REMOVAL_REVOKE },
	{ 1, EBUSY, 1, STORAGE_REMOVAL_REVOKE },
	/* Another failure: wait. */
	{ 0, EIO, 0, STORAGE_REMOVAL_WAIT },
	{ 0, EIO, 1, STORAGE_REMOVAL_WAIT },
	{ 1, EIO, 0, STORAGE_REMOVAL_WAIT },
	{ 1, EIO, 1, STORAGE_REMOVAL_WAIT }
};

/*
 * Checks every combination.
 */
int
main(
	void)
{
	enum storage_removal_step step;
	unsigned failures;
	unsigned index;

	/* Each combination against the step it must give. */
	failures = 0U;
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		step = storage_removal_decide(cases[index].revoked, cases[index].error, cases[index].force);
		if (step != cases[index].step) {
			printf("FAIL revoked=%d error=%d force=%d: step %d, expected %d\n",
			       cases[index].revoked, cases[index].error, cases[index].force,
			       (int)step, (int)cases[index].step);
			failures++;
		}
	}

	/* A failed combination fails the run. */
	if (failures != 0U) {
		printf("usb-storage-removal-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("usb-storage-removal-host-test: PASS\n");
	return 0;
}
