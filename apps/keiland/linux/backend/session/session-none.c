/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The session where no session manager speaks to the compositor (Linux and
 * FreeBSD).
 *
 * A native system session takes the display at once, has no login screen
 * and no lock through a manager, and ends with Log Out through the
 * compositor's ordinary shutdown: every request answers ENOTSUP and the
 * tick has nothing to read.
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/*
 * Has no hand-over to wait for.
 */
int
kl_backend_session_ready(
	struct kl_backend *backend)
{
	/* The display may be taken at once. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no manager to ask for a Log Out.
 */
int
kl_backend_session_logout(
	struct kl_backend *backend)
{
	/* The compositor ends by itself. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no manager to tell about the lock screen.
 */
int
kl_backend_session_lock_state(
	struct kl_backend *backend,
	unsigned locked)
{
	/* Nothing is sent. */
	(void)locked;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no login screen to log in from.
 */
int
kl_backend_session_authenticate(
	struct kl_backend *backend,
	const char *user,
	unsigned style,
	const char *secret)
{
	/* Nothing is sent, and nothing is kept. */
	(void)user;
	(void)style;
	(void)secret;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no manager to unlock through.
 */
int
kl_backend_session_unlock(
	struct kl_backend *backend,
	unsigned style,
	const char *secret)
{
	/* Nothing is sent, and nothing is kept. */
	(void)style;
	(void)secret;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no manager to ask for the styles.
 */
int
kl_backend_session_styles(
	struct kl_backend *backend,
	const char *user)
{
	/* Nothing is asked. */
	(void)user;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Gives the password alone.
 */
unsigned
kl_backend_session_styles_get(
	const struct kl_backend *backend)
{
	/* No other style without a manager. */
	(void)backend;
	return KL_BACKEND_STYLE_PASSWORD;
}

/*
 * Has no manager to set a PIN through.
 */
int
kl_backend_session_set_pin(
	struct kl_backend *backend,
	const char *password,
	const char *pin)
{
	/* Nothing is sent, and nothing is kept. */
	(void)password;
	(void)pin;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no manager to ask what is enrolled.
 */
int
kl_backend_session_enrolled(
	struct kl_backend *backend)
{
	/* Nothing is asked. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Gives no PIN and no key.
 */
void
kl_backend_session_enrolled_get(
	const struct kl_backend *backend,
	unsigned *pin,
	unsigned *keys)
{
	/* Nothing is enrolled without a manager. */
	(void)backend;
	*pin = 0U;
	*keys = 0U;
}

/*
 * Has no security chip to keep a Secure PIN.
 */
int
kl_backend_session_chip(
	const struct kl_backend *backend)
{
	/* No manager, so none. */
	(void)backend;
	return 0;
}

/*
 * Gives no key.
 */
size_t
kl_backend_session_keys_get(
	const struct kl_backend *backend,
	struct kl_backend_key *keys,
	size_t capacity)
{
	/* Nothing is enrolled without a manager. */
	(void)backend;
	(void)keys;
	(void)capacity;
	return 0U;
}

/*
 * Has no manager to register a key through.
 */
int
kl_backend_session_add_key(
	struct kl_backend *backend,
	const char *password,
	const char *label,
	const char *pin)
{
	/* Nothing is sent, and nothing is kept. */
	(void)password;
	(void)label;
	(void)pin;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* Gives the key options' defaults. */
void
kl_backend_session_options_get(
	const struct kl_backend *backend,
	unsigned *key_pin,
	unsigned *key_touch)
{
	/* Both asked. */
	(void)backend;
	*key_pin = 1U;
	*key_touch = 1U;
}

/* Sets no key options. */
int
kl_backend_session_set_options(
	struct kl_backend *backend,
	const char *password,
	unsigned key_pin,
	unsigned key_touch)
{
	/* Nothing is sent, and nothing is kept. */
	(void)password;
	(void)key_pin;
	(void)key_touch;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* Gives every method: nothing is turned off without a session manager. */
unsigned
kl_backend_session_methods_get(
	const struct kl_backend *backend)
{
	/* Every method. */
	(void)backend;
	return KL_BACKEND_METHODS_ALL;
}

/* Sets no methods. */
int
kl_backend_session_set_methods(
	struct kl_backend *backend,
	const char *password,
	unsigned methods)
{
	/* Nothing is sent, and nothing is kept. */
	(void)password;
	(void)methods;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* Asks nothing about the keys. */
int
kl_backend_session_key_info(
	struct kl_backend *backend)
{
	/* Not here. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* Gives no key. */
void
kl_backend_session_key_info_get(
	const struct kl_backend *backend,
	struct kl_backend_key_info *info)
{
	/* None. */
	(void)backend;
	memset(info, 0, sizeof(*info));
}

/* Asks nobody whose a key is. */
int
kl_backend_session_key_owner(
	struct kl_backend *backend)
{
	/* Not here. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* Gives no owner. */
void
kl_backend_session_key_owner_get(
	const struct kl_backend *backend,
	struct kl_backend_key_owner *owner)
{
	/* None. */
	(void)backend;
	memset(owner, 0, sizeof(*owner));
}

/* Sets no key's PIN. */
int
kl_backend_session_key_pin(
	struct kl_backend *backend,
	const char *current,
	const char *pin)
{
	/* Nothing is sent, and nothing is kept. */
	(void)current;
	(void)pin;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* Resets no key. */
int
kl_backend_session_key_reset(
	struct kl_backend *backend,
	const char *password)
{
	/* Nothing is sent, and nothing is kept. */
	(void)password;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/* No registration removed. */
unsigned
kl_backend_session_key_removed(
	const struct kl_backend *backend)
{
	/* None. */
	(void)backend;
	return 0U;
}

/* No registered key details. */
int
kl_backend_session_key_enrolled(
	const struct kl_backend *backend,
	unsigned *kind,
	char *name,
	size_t size)
{
	/* None. */
	(void)backend;
	(void)kind;
	(void)name;
	(void)size;
	return 0;
}

/*
 * Has no manager to remove a key through.
 */
int
kl_backend_session_remove_key(
	struct kl_backend *backend,
	const char *password,
	const char *ref)
{
	/* Nothing is sent. */
	(void)password;
	(void)ref;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no attempt to stop.
 */
int
kl_backend_session_cancel(
	struct kl_backend *backend)
{
	/* Nothing is sent. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no refusal to tell.
 */
const char *
kl_backend_session_reason(
	const struct kl_backend *backend)
{
	/* No manager refused anything. */
	(void)backend;
	return "";
}

/*
 * Tells that no manager started the session.
 */
int
kl_backend_session_managed(
	const struct kl_backend *backend)
{
	/* Neither lock nor Log Out goes through a manager. */
	(void)backend;
	return 0;
}

/*
 * Runs no admin action: no manager runs them here.
 */
int
kl_backend_session_admin_ask(
	struct kl_backend *backend,
	uint32_t id,
	uint64_t client,
	const char *locale,
	unsigned streams,
	const char *action,
	const char *words)
{
	/* Nothing is asked. */
	(void)id;
	(void)client;
	(void)locale;
	(void)streams;
	(void)action;
	(void)words;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no dialog to allow.
 */
int
kl_backend_session_admin_allow(
	struct kl_backend *backend,
	uint32_t id,
	int connection)
{
	/* Nothing is sent; the connection stays the caller's. */
	(void)id;
	(void)connection;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no dialog to cancel.
 */
int
kl_backend_session_admin_cancel(
	struct kl_backend *backend,
	uint32_t id)
{
	/* Nothing is sent. */
	(void)id;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Keeps no permission to forget.
 */
int
kl_backend_session_admin_forget(
	struct kl_backend *backend,
	uint64_t client)
{
	/* Nothing is sent. */
	(void)client;
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Has no manager to prepare a network display's account with.
 */
int
kl_backend_session_extend_prepare(
	struct kl_backend *backend)
{
	/* Nothing is sent. */
	if (backend == NULL)
		return EINVAL;
	return ENOTSUP;
}

/*
 * Waits for nothing: no manager sends anything.
 */
int
kl_backend_session_wait(
	const struct kl_backend *backend,
	uint64_t *due_ms)
{
	/* Nothing to read, nothing due. */
	(void)backend;
	*due_ms = UINT64_MAX;
	return -1;
}

/*
 * Has nothing to read.
 */
void
kl_backend_session_tick(
	struct kl_backend *backend,
	uint64_t now_ms)
{
	/* No manager sends anything. */
	(void)backend;
	(void)now_ms;
}

/*
 * Asks for no change of the PIN.
 */
int
kl_backend_session_change(
	struct kl_backend *backend,
	unsigned origin,
	unsigned what)
{
	(void)origin;
	(void)what;

	/* Nothing to ask it of. */
	if (backend == NULL)
		return EINVAL;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Answers no question about who the person is; nothing of the secret is
 * kept.
 */
int
kl_backend_session_confirm(
	struct kl_backend *backend,
	uint32_t id,
	unsigned style,
	const char *secret)
{
	(void)id;
	(void)style;
	(void)secret;

	/* Nothing to answer. */
	if (backend == NULL)
		return EINVAL;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Gives no new PIN; nothing of the secrets is kept.
 */
int
kl_backend_session_give(
	struct kl_backend *backend,
	uint32_t id,
	const char *pin,
	const char *password)
{
	(void)id;
	(void)pin;
	(void)password;

	/* Nothing to give it to. */
	if (backend == NULL)
		return EINVAL;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Gives up no change: none is ever under way.
 */
int
kl_backend_session_change_cancel(
	struct kl_backend *backend)
{
	/* Nothing to say it to. */
	if (backend == NULL)
		return EINVAL;

	/* Not on this system. */
	return ENOTSUP;
}
