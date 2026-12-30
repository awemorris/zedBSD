/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * /usr/libexec/passkey-tpm's root side (tpm.h): the request, the account,
 * /etc/passkey, the challenge and the check of the signature.
 *
 * Not implemented yet: every request is refused, and no program starts this
 * one.
 */

#include "tpm.h"

#include <stdio.h>
#include <stdlib.h>

/*
 * Refuses the request.
 */
int
main(
	void)
{
	const char *reason;

	/* Answers that there is no chip to use, without opening one. */
	reason = tpm_reason_word(TPM_REASON_CHIP_NONE);
	(void)printf("fail %s\n", reason);

	/* Not implemented yet. */
	return EXIT_FAILURE;
}
