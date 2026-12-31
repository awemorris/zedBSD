/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's chip-state (tpm.h): what the chip is and can do.
 *
 * Not implemented yet: it answers that there is no chip to use.
 */

#include "tpm.h"

/*
 * Answers what the chip is and can do.  Not implemented yet.
 */
int
tpm_state(
	struct tpm_work *work,
	const char *name,
	uint64_t started_ms)
{
	const char *word;
	int status;

	/* None of them is looked at yet. */
	(void)work;
	(void)name;
	(void)started_ms;

	/* There is no chip to use. */
	word = tpm_reason_word(TPM_REASON_CHIP_NONE);
	status = tpm_answer_fail(word);
	return status;
}
