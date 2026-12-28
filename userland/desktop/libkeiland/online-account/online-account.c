/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <keiland/keiland_online_account.h>.  The library cannot yet
 * talk to the account daemon: every request is refused with ENOTSUP, no
 * answer ever arrives, and closing or freeing has nothing to release.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <stddef.h>

/*
 * Refuses to open the user's online accounts.
 */
int
kl_online_accounts_open(
	const struct kl_online_accounts_options *options,
	struct kl_online_accounts **accounts)
{
	(void)options;

	/* Hands out no handle. */
	if (accounts != NULL)
		*accounts = NULL;

	/* The system has no online accounts for the program. */
	return ENOTSUP;
}

/*
 * Closes a handle; none is ever opened.
 */
void
kl_online_accounts_close(
	struct kl_online_accounts *accounts)
{
	(void)accounts;
}

/*
 * Refuses to list the accounts.
 */
int
kl_online_accounts_list(
	struct kl_online_accounts *accounts,
	unsigned uses,
	uint32_t *request)
{
	(void)accounts;
	(void)uses;
	(void)request;

	/* Nothing is queued. */
	return ENOTSUP;
}

/*
 * Refuses to ask for a token.
 */
int
kl_online_accounts_token(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned use,
	uint64_t rejected,
	uint32_t *request)
{
	(void)accounts;
	(void)id;
	(void)use;
	(void)rejected;
	(void)request;

	/* Nothing is queued. */
	return ENOTSUP;
}

/*
 * Takes the next answer; none ever arrives.
 */
int
kl_online_accounts_take(
	struct kl_online_accounts *accounts,
	struct kl_online_answer **answer)
{
	(void)accounts;

	/* Hands out no answer. */
	if (answer != NULL)
		*answer = NULL;

	/* No answer is ready. */
	return 0;
}

/*
 * Frees an answer; none is ever made.
 */
void
kl_online_answer_free(
	struct kl_online_answer *answer)
{
	(void)answer;
}

/*
 * Refuses to wait for an answer that cannot arrive.
 */
int
kl_online_accounts_wait(
	struct kl_online_accounts *accounts,
	uint32_t timeout_ms)
{
	(void)accounts;
	(void)timeout_ms;

	/* Nothing is waited for. */
	return ENOTSUP;
}

/*
 * Refuses to start a sign-in.
 */
int
kl_online_accounts_sign_in(
	struct kl_online_accounts *accounts,
	const struct kl_online_sign_in *sign_in,
	uint32_t *request)
{
	(void)accounts;
	(void)sign_in;
	(void)request;

	/* Nothing is queued. */
	return ENOTSUP;
}

/*
 * Refuses to cancel a request.
 */
int
kl_online_accounts_cancel(
	struct kl_online_accounts *accounts,
	uint32_t request)
{
	(void)accounts;
	(void)request;

	/* There is no request to cancel. */
	return ENOTSUP;
}

/*
 * Refuses to change what an account is used for.
 */
int
kl_online_accounts_set_uses(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned uses,
	uint32_t *request)
{
	(void)accounts;
	(void)id;
	(void)uses;
	(void)request;

	/* Nothing is queued. */
	return ENOTSUP;
}

/*
 * Refuses to remove an account.
 */
int
kl_online_accounts_remove(
	struct kl_online_accounts *accounts,
	const char *id,
	uint32_t *request)
{
	(void)accounts;
	(void)id;
	(void)request;

	/* Nothing is queued. */
	return ENOTSUP;
}
