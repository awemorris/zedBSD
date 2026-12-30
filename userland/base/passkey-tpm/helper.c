/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's helper (tpm.h): the process without rights that speaks to the
 * chip, and the parent's side of its pipes.
 *
 * Not implemented yet.
 */

#include "tpm.h"

#include <errno.h>
#include <stddef.h>

/*
 * Starts the helper with a job.
 */
int
tpm_helper_start(
	struct tpm_helper *helper,
	struct tpm_job *job)
{
	(void)helper;
	(void)job;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reads one record from the helper.
 */
int
tpm_helper_read(
	struct tpm_helper *helper,
	struct tpm_record *record,
	uint64_t deadline_ms)
{
	(void)helper;
	(void)record;
	(void)deadline_ms;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Lets an enrolment that waits go on.
 */
int
tpm_helper_go(
	struct tpm_helper *helper)
{
	(void)helper;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Closes the helper's pipes.
 */
void
tpm_helper_finish(
	struct tpm_helper *helper)
{
	(void)helper;
}
