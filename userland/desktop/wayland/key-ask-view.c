/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog: whether it is open and which state it shows.
 * Everything here runs on the event loop's thread.
 */

#include "key-ask.h"

#include "userland/desktop/wayland/key-states.h"

/* Marks a parameter a function has for its callers' shape and does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/*
 * The dialog's state: open from kwl_key_view_open to kwl_key_view_close,
 * the state it shows (enum kwl_key_state) and, in NOTICE, why (enum
 * kwl_key_notice); all 0 while it is closed.
 */
static struct {
	unsigned open;
	unsigned state;
	unsigned notice;
} key_view;

/* Opens the dialog for a request, waiting.  Returns 0. */
int
kwl_key_view_open(
	struct kwl_server *server,
	const struct key_ask_request *request)
{
	UNUSED_PARAMETER(server);
	UNUSED_PARAMETER(request);

	/* The dialog starts waiting for the keys. */
	key_view.open = 1U;
	key_view.state = KWL_KEY_STATE_WAIT;
	key_view.notice = 0U;

	/* Succeeded: it is open. */
	return 0;
}

/* Closes the dialog. */
void
kwl_key_view_close(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* Nothing is kept of the dialog. */
	key_view.open = 0U;
	key_view.state = 0U;
	key_view.notice = 0U;
}

/* Shows a state and its counts. */
void
kwl_key_view_state(
	struct kwl_server *server,
	unsigned state,
	unsigned notice,
	unsigned keys,
	unsigned retries,
	int wrong,
	unsigned accounts)
{
	UNUSED_PARAMETER(server);
	UNUSED_PARAMETER(keys);
	UNUSED_PARAMETER(retries);
	UNUSED_PARAMETER(wrong);
	UNUSED_PARAMETER(accounts);

	/* Only an open dialog has a state. */
	if (!key_view.open)
		return;
	key_view.state = state;
	key_view.notice = notice;
}

/* Keeps an account's names for the list to choose from. */
void
kwl_key_view_account(
	unsigned index,
	const struct kl_backend_security_key_account *account)
{
	UNUSED_PARAMETER(index);
	UNUSED_PARAMETER(account);
}

/* The state the dialog shows; 0 while it is closed. */
unsigned
kwl_key_view_state_now(
	void)
{
	/* The state. */
	return key_view.state;
}

/* When the dialog's first frame was drawn; 0 before it. */
uint64_t
kwl_key_view_first_ms(
	void)
{
	/* No frame is drawn yet. */
	return 0U;
}

/* When the dialog must be drawn again; UINT64_MAX for not at all. */
uint64_t
kwl_key_view_due_ms(
	void)
{
	/* Nothing changes with time. */
	return UINT64_MAX;
}
