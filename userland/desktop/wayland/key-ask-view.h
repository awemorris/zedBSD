/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's state as its two parts share it: what
 * key-ask-view.c keeps of the screen and the input, and what the drawing
 * gives back after a frame (where things went, and when they were first
 * seen).  Only those two files include this header.
 */

#ifndef KWL_KEY_ASK_VIEW_H
#define KWL_KEY_ASK_VIEW_H

#include "userland/desktop/wayland/backend/keiland-backend-security-key.h"
#include "userland/desktop/wayland/key-ask-layout.h"
#include "userland/desktop/wayland/key-ask-rules.h"
#include "userland/desktop/wayland/key-client-data.h"
#include "userland/desktop/wayland/lock-keypad.h"

#include <stddef.h>
#include <stdint.h>

/* The seconds left of a request when the card says so. */
#define KWL_KEY_VIEW_LATE_SECONDS	30U

/* The accounts a page of the list holds (the fifth row turns the page). */
#define KWL_KEY_VIEW_PAGE	4U

/*
 * The room of the texts the card keeps: the site (253 bytes), an origin, the
 * program's path, and a name of 64 characters and the mark of a cut one.
 */
#define KWL_KEY_VIEW_SITE	260U
#define KWL_KEY_VIEW_ORIGIN	(KWL_KEY_ORIGIN_SIZE + 4U)
#define KWL_KEY_VIEW_APP	(KWL_KEY_ASK_PROGRAM_SIZE + 4U)
#define KWL_KEY_VIEW_NAME	260U
#define KWL_KEY_VIEW_NAME_CHARACTERS	64U

/* One account's names, made fit to be drawn. */
struct kwl_key_view_account {
	char name[KWL_KEY_VIEW_NAME];
	char display_name[KWL_KEY_VIEW_NAME];
};

/* What a point or the keys' choice is on. */
enum key_view_item {
	/* Not known since the screen changed (the hover alone): the next frame lights what the pointer is on itself. */
	KEY_VIEW_UNKNOWN = -2,
	KEY_VIEW_NONE = -1,
	KEY_VIEW_FIELD = 0,
	/* The arrow beside the field. */
	KEY_VIEW_CONFIRM,
	/* Cancel or Close. */
	KEY_VIEW_CANCEL,
	/* The OK of a key registered already. */
	KEY_VIEW_OK,
	/* A row of the accounts: + the row, 0 to 4 (4: More accounts). */
	KEY_VIEW_ACCOUNT,
	/* A key of the keypad: + its index. */
	KEY_VIEW_KEYPAD = 16
};

/*
 * The dialog on screen.  state is enum kwl_key_state and notice enum
 * kwl_key_notice; the times are kwl_milliseconds' clock, 0 before the frame
 * that they count from was drawn.
 */
struct kwl_key_view {
	unsigned open;
	uint64_t opened_ms;
	uint64_t first_ms;
	unsigned state;
	unsigned notice;
	uint64_t state_ms;

	/* What the keys told of the state. */
	unsigned keys;
	unsigned retries;
	int wrong;

	/* The PIN was asked to be sent while too short. */
	unsigned too_short;

	/*
	 * While a PIN's field waits for the typing to pause: the latest input
	 * it did not take (0: it waits no more), when it began to wait, and
	 * whether anything was not taken.
	 */
	uint64_t typing_ms;
	uint64_t typing_since_ms;
	unsigned typing_dropped;

	/* The latest input while a PIN's field showed (0: none). */
	uint64_t pin_input_ms;

	/*
	 * What the card names, made fit to be drawn at the open: the site, its
	 * page's origin when the host is not the site ("" otherwise), whether
	 * the page is embedded and the embedding page ("" when it cannot be
	 * told), the program that asks (its Home name, or its path, "" when not
	 * known), whether the warning that it is not the browser shows, whether
	 * the key is to be registered, the account's name then, and whether the
	 * site asks for the key's model.
	 */
	char site[KWL_KEY_VIEW_SITE];
	char origin[KWL_KEY_VIEW_ORIGIN];
	unsigned framed;
	char top[KWL_KEY_VIEW_ORIGIN];
	char app[KWL_KEY_VIEW_APP];
	unsigned app_is_path;
	unsigned warn;
	unsigned create;
	char user[KWL_KEY_VIEW_NAME];
	unsigned model;

	/* The accounts the keys hold for the site, and the page shown. */
	struct kwl_key_view_account accounts[KL_BACKEND_SECURITY_KEY_ACCOUNTS_MAX];
	unsigned account_count;
	unsigned account_page;

	/* A name of the list changed since the last state (the list is another one then). */
	unsigned relisted;

	/*
	 * Whether a key was there (the touch, the PIN or the replugging of it
	 * was asked for): an empty port then asks for it again.  A key that is
	 * not registered forgets it, for another is asked for.
	 */
	unsigned had_key;

	/*
	 * When the card says that the request's time is nearly over (0: it is
	 * too short to say), and whether a frame has said it.
	 */
	uint64_t late_ms;
	unsigned late_drawn;

	/* The side the card was last laid out on (enum kwl_key_side). */
	enum kwl_key_side side;

	/*
	 * The screen changed (refit: no frame has drawn the new places yet),
	 * and when the first frame after it was drawn (0: none, or it was
	 * long enough ago not to matter): a press is taken only a moment later.
	 */
	unsigned refit;
	uint64_t settled_ms;

	/* The keys' choice, the item a press holds and the one under the pointer (enum key_view_item). */
	int focus;
	int pressed;
	int hover;

	/* A frame has drawn the accepting items as usable. */
	unsigned armed_drawn;

	/* The keypad and its keys as last laid out. */
	struct kwl_keypad keypad;
	struct kwl_keypad_key pad_keys[KWL_KEYPAD_KEYS];
	size_t pad_count;

	/* The last drawn frame's placement, which the input is read against. */
	struct kwl_key_ask_layout layout;
	unsigned laid_out;
};

const struct kwl_key_view *kwl_key_view_get(void);
unsigned kwl_key_view_rows(void);
int kwl_key_view_waiting(uint64_t now);
int kwl_key_view_armed(uint64_t now);
void kwl_key_view_place(const struct kwl_key_ask_layout *layout);
void kwl_key_view_drawn(uint64_t now);

#endif
