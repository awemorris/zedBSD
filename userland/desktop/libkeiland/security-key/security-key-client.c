/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The application's side of the security keys
 * (<keiland/keiland_security_key.h>).  The system carries an operation out;
 * this build of the library serves none yet, so it says that no keys are
 * offered.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <stddef.h>

/* Marks a parameter a function takes for its type's sake and does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* Tells what this system serves. */
unsigned
kl_security_key_capabilities(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	/* Succeeded: no keys are offered. */
	return 0U;
}

/* Starts an operation. */
int
kl_security_key_start(
	const struct kl_security_key_request *request,
	struct kl_security_key **operation)
{
	UNUSED_PARAMETER(request);

	/* No operation is made. */
	if (operation != NULL)
		*operation = NULL;
	return ENOTSUP;
}

/* Tells whether an operation ended. */
int
kl_security_key_finished(
	struct kl_security_key *operation,
	unsigned *error)
{
	UNUSED_PARAMETER(operation);
	UNUSED_PARAMETER(error);

	/* There is no operation to end. */
	return 0;
}

/* Gives an operation's answer. */
const struct kl_security_key_result *
kl_security_key_result(
	const struct kl_security_key *operation)
{
	UNUSED_PARAMETER(operation);

	/* There is none. */
	return NULL;
}

/* Asks an operation to end. */
void
kl_security_key_cancel(
	struct kl_security_key *operation)
{
	UNUSED_PARAMETER(operation);
}

/* Ends an operation and frees it. */
void
kl_security_key_destroy(
	struct kl_security_key *operation)
{
	UNUSED_PARAMETER(operation);
}
