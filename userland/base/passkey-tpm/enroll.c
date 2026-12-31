/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's enroll-tpm and make-line (tpm.h): a new key and its line.
 *
 * Not implemented yet: both answer that there is no chip to use.
 */

#include "tpm.h"

#include "userland/base/passkey/passkey.h"

#include <string.h>

/*
 * Makes a new key for an account and writes its line.  Not implemented yet.
 */
int
tpm_enroll(
	struct tpm_work *work,
	const char *name,
	char *pin,
	const char *chip,
	uint64_t started_ms)
{
	const char *word;
	int status;

	/* None of them is looked at yet. */
	(void)work;
	(void)name;
	(void)chip;
	(void)started_ms;

	/* The PIN is not used, and does not stay. */
	passkey_wipe(pin, strlen(pin));

	/* There is no chip to use. */
	word = tpm_reason_word(TPM_REASON_CHIP_NONE);
	status = tpm_answer_fail(word);
	return status;
}

/*
 * Makes a new key and answers its line.  Not implemented yet.
 */
int
tpm_make_line(
	struct tpm_work *work,
	const char *name,
	const char *uid,
	char *pin,
	uint64_t started_ms)
{
	const char *word;
	int status;

	/* None of them is looked at yet. */
	(void)work;
	(void)name;
	(void)uid;
	(void)started_ms;

	/* The PIN is not used, and does not stay. */
	passkey_wipe(pin, strlen(pin));

	/* There is no chip to use. */
	word = tpm_reason_word(TPM_REASON_CHIP_NONE);
	status = tpm_answer_fail(word);
	return status;
}
