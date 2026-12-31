/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's work on the chip (tpm.h): what the helper does with the
 * claimed chip and the records it sends back to the root side.
 *
 * Not implemented yet.
 */

#include "tpm.h"

/*
 * Does the helper's job on the claimed chip.
 */
void
tpm_chip_run(
	struct tpm_job *job,
	int from_main,
	int to_main)
{
	(void)job;
	(void)from_main;
	(void)to_main;

	/* Not implemented yet. */
}
