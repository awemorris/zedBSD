/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The notice that an online account has to be signed in to again.
 *
 * The compositor follows the accounts through libkeiland-backend on its
 * event loop's thread (the system extension's tick), in a user's session
 * only.  In the first list, the accounts that wait for a new sign-in are
 * told by one notification: the address of the one, or how many there are.
 * After that, each account that changes to waiting, or that appears
 * waiting, is told by one of its own; an account told is not told again
 * until it has been signed in to (or has left the list).  A list read
 * again after the service came back is compared with the last one, not
 * taken as the first.
 *
 * A click on the notification opens the Settings' accounts page.  The
 * address is in the title only, never in the command, and nothing is shown
 * of it on the lock screen.
 */

#include "kwl.h"
#include "notify.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* What a click on the notification starts. */
#define ACCOUNTS_SETTINGS	KEILAND_BINDIR "/settings cloud"

/* The most characters of an address a notification's title shows, and the place of it in the pattern. */
#define ACCOUNTS_SHOWN_CHARS	80U
#define ACCOUNTS_PLACE_LENGTH	3U

/*
 * The one view of the accounts: the backend's following (opened on the
 * first tick of a session), whether a list has been compared, and the last
 * one, whose accounts that wait for a sign-in have been told.  Only the
 * event loop's thread touches it.
 */
struct accounts_state {
	unsigned opened;
	unsigned listed;
	struct kl_backend_online_accounts *accounts;
	struct kl_backend_online_account list[KL_BACKEND_ACCOUNTS_MAX];
	size_t count;
};

/* The view. */
static struct accounts_state accounts_state;

static unsigned accounts_first(struct kwl_server *server, const struct kl_backend_online_account *list, size_t count);
static unsigned accounts_next(struct kwl_server *server, const struct kl_backend_online_account *list, size_t count);
static int accounts_waited(const char *id);
static void accounts_tell(struct kwl_server *server, const char *address);
static void accounts_tell_several(struct kwl_server *server, unsigned waiting);
static void accounts_shown(const char *address, char *shown, size_t room);
static size_t accounts_sequence(const unsigned char *text, uint32_t *code);

/*
 * Reads what the backend found and tells of the accounts that have come to
 * wait for a sign-in.
 */
void
kwl_accounts_tick(
	struct kwl_server *server)
{
	struct kl_backend_online_account list[KL_BACKEND_ACCOUNTS_MAX];
	unsigned changed;
	unsigned told;
	size_t count;

	/* The login screen has no user's accounts. */
	if (server->greeter)
		return;

	/* The following, once (the backend connects to the service when it can). */
	if (!accounts_state.opened) {
		accounts_state.opened = 1U;
		accounts_state.accounts = kl_backend_online_accounts_open();
	}

	/* No following (no memory or no thread): no accounts. */
	if (accounts_state.accounts == NULL)
		return;

	/* What arrived. */
	changed = 0U;
	(void)kl_backend_online_accounts_update(accounts_state.accounts, &changed);
	if (changed == 0U)
		return;
	count = kl_backend_online_accounts_get(accounts_state.accounts, list, KL_BACKEND_ACCOUNTS_MAX);

	/* The accounts to tell of: all that wait at first, then the newly waiting. */
	if (accounts_state.listed == 0U) {
		told = accounts_first(server, list, count);
		accounts_state.listed = 1U;
	} else {
		told = accounts_next(server, list, count);
	}

	/* Kept, to compare the next list with, and forwarded to online sync daemon supervision. */
	memcpy(accounts_state.list, list, count * sizeof(list[0]));
	accounts_state.count = count;
	kwl_online_daemons_accounts(server, list, count);
	printf("KWL ACCOUNTS count=%zu told=%u\n", count, told);
}

/*
 * Stops following the accounts at the compositor's end: the connection's
 * thread ends.
 */
void
kwl_accounts_close(
	void)
{
	/* Only an open one. */
	if (accounts_state.accounts == NULL)
		return;
	kl_backend_online_accounts_close(accounts_state.accounts);
	accounts_state.accounts = NULL;
}

/* Tells of the first list's waiting accounts in one notification; how many notifications were posted. */
static unsigned
accounts_first(
	struct kwl_server *server,
	const struct kl_backend_online_account *list,
	size_t count)
{
	const char *address;
	unsigned waiting;
	size_t index;

	/* How many wait, and one of their addresses. */
	waiting = 0U;
	address = "";
	for (index = 0U; index < count; index++) {
		if (!list[index].sign_in)
			continue;
		waiting++;
		address = list[index].address;
	}

	/* None, one by its address, or several by their number. */
	if (waiting == 0U)
		return 0U;
	if (waiting == 1U)
		accounts_tell(server, address);
	else
		accounts_tell_several(server, waiting);

	/* Succeeded: one notification. */
	return 1U;
}

/* Tells of each account that has come to wait since the last list; how many notifications were posted. */
static unsigned
accounts_next(
	struct kwl_server *server,
	const struct kl_backend_online_account *list,
	size_t count)
{
	unsigned told;
	size_t index;
	int waited;

	/* Each account that waits now and did not before. */
	told = 0U;
	for (index = 0U; index < count; index++) {
		if (!list[index].sign_in)
			continue;
		waited = accounts_waited(list[index].id);
		if (waited)
			continue;
		accounts_tell(server, list[index].address);
		told++;
	}

	/* Succeeded: what was told. */
	return told;
}

/* Tells whether an account waited for a sign-in in the last list. */
static int
accounts_waited(
	const char *id)
{
	size_t index;
	int same;

	/* Each account of the last list. */
	for (index = 0U; index < accounts_state.count; index++) {
		same = strcmp(accounts_state.list[index].id, id);
		if (same == 0 && accounts_state.list[index].sign_in)
			return 1;
	}

	/* Not before. */
	return 0;
}

/* Posts the notification of one account that waits, naming its address. */
static void
accounts_tell(
	struct kwl_server *server,
	const char *address)
{
	char title[KWL_NOTIFY_TITLE_MAX + 1U];
	char shown[KWL_NOTIFY_TITLE_MAX + 1U];
	const char *pattern;
	size_t taken;
	size_t room;

	/* The bytes a title leaves to the address: a notification with a longer title is refused. */
	pattern = kl_tr("Sign in to {1} again");
	taken = strlen(pattern);
	if (taken >= ACCOUNTS_PLACE_LENGTH)
		taken -= ACCOUNTS_PLACE_LENGTH;
	room = 0U;
	if (taken < KWL_NOTIFY_TITLE_MAX)
		room = KWL_NOTIFY_TITLE_MAX - taken;

	/* The address as it may be shown, in the title. */
	accounts_shown(address, shown, room + 1U);
	(void)kl_tr_format(title, sizeof(title), pattern, shown, (const char *)NULL);

	/* Posted, with nothing for the lock screen. */
	(void)kwl_notify_system_post(server, title, kl_tr("Synchronizing has stopped."), 0U, ACCOUNTS_SETTINGS);
}

/* Posts the one notification of several accounts that wait. */
static void
accounts_tell_several(
	struct kwl_server *server,
	unsigned waiting)
{
	char title[KWL_NOTIFY_TITLE_MAX + 1U];
	char number[16];

	/* The number, in the title. */
	(void)snprintf(number, sizeof(number), "%u", waiting);
	(void)kl_tr_format(title, sizeof(title), kl_tr("{1} accounts need you to sign in again"), number, (const char *)NULL);

	/* Posted, with nothing for the lock screen. */
	(void)kwl_notify_system_post(server, title, kl_tr("Synchronizing has stopped."), 0U, ACCOUNTS_SETTINGS);
}

/*
 * Copies an address for a notification: its control characters and any
 * byte that is not UTF-8 left out, at most ACCOUNTS_SHOWN_CHARS characters,
 * and only whole characters that fit room with the NUL.
 */
static void
accounts_shown(
	const char *address,
	char *shown,
	size_t room)
{
	const unsigned char *text;
	uint32_t code;
	unsigned characters;
	size_t used;
	size_t length;

	/* Character by character until the limit or the end. */
	text = (const unsigned char *)address;
	used = 0U;
	characters = 0U;
	while (*text != '\0' && characters < ACCOUNTS_SHOWN_CHARS) {
		length = accounts_sequence(text, &code);
		if (length == 0U) {
			text++;
			continue;
		}

		/* The C0 and C1 controls and DEL are not shown. */
		if (code < 0x20U || (code >= 0x7fU && code <= 0x9fU)) {
			text += length;
			continue;
		}

		/* A character that does not fit ends the copy. */
		if (used + length >= room)
			break;
		memcpy(shown + used, text, length);
		used += length;
		text += length;
		characters++;
	}

	/* The text ends where the copy did. */
	if (room > 0U)
		shown[used] = '\0';
}

/*
 * Gives the length of the UTF-8 sequence at the start of a text (1 to 4)
 * and its character, or 0 for bytes that are none.
 */
static size_t
accounts_sequence(
	const unsigned char *text,
	uint32_t *code)
{
	uint32_t value;
	uint32_t least;
	size_t length;
	size_t index;

	/* A byte of ASCII is a character by itself. */
	if (text[0] < 0x80U) {
		*code = text[0];
		return 1U;
	}

	/* The lead byte says how long the sequence is, and the smallest character that needs that length. */
	if ((text[0] & 0xe0U) == 0xc0U) {
		length = 2U;
		value = text[0] & 0x1fU;
		least = 0x80U;
	} else if ((text[0] & 0xf0U) == 0xe0U) {
		length = 3U;
		value = text[0] & 0x0fU;
		least = 0x800U;
	} else if ((text[0] & 0xf8U) == 0xf0U) {
		length = 4U;
		value = text[0] & 0x07U;
		least = 0x10000U;
	} else {
		return 0U;
	}

	/* The bytes that continue it; the NUL is none of them. */
	for (index = 1U; index < length; index++) {
		if ((text[index] & 0xc0U) != 0x80U)
			return 0U;
		value = (value << 6) | (text[index] & 0x3fU);
	}

	/* Overlong forms, surrogates and what is past the last character are none. */
	if (value < least || value > 0x10ffffU || (value >= 0xd800U && value <= 0xdfffU))
		return 0U;

	/* Succeeded: one character. */
	*code = value;
	return length;
}
