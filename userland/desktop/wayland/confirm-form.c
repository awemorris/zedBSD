/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The states of the dialog that confirms who the person is and takes their
 * new PIN (confirm-form.h).  Not written yet: the form stays closed.
 */

#include "confirm-form.h"

#include <string.h>

/*
 * Starts a form for a change, closed until the manager's first word; have
 * is the PIN the person has now.
 */
void
kwl_confirm_form_open(
	struct kwl_confirm_form *form,
	enum kwl_confirm_change change,
	enum kwl_confirm_have have)
{
	/* Nothing typed and nothing said. */
	memset(form, 0, sizeof(*form));
	form->change = change;
	form->have = have;
	form->message = "";
}

/*
 * Takes an ASK: the ways that can be used now and the one to show first.
 */
void
kwl_confirm_form_ask(
	struct kwl_confirm_form *form,
	unsigned ways,
	unsigned first)
{
	(void)form;
	(void)ways;
	(void)first;
}

/*
 * Takes an AGAIN: what was given is wrong (the manager's word for why), and
 * the ways that are left.
 */
void
kwl_confirm_form_again(
	struct kwl_confirm_form *form,
	const char *reason,
	unsigned ways,
	unsigned first)
{
	(void)form;
	(void)reason;
	(void)ways;
	(void)first;
}

/*
 * Takes a NEED: the new PIN is asked for, and a new password after it when
 * account is 1.
 */
void
kwl_confirm_form_need(
	struct kwl_confirm_form *form,
	int account)
{
	(void)form;
	(void)account;
}

/*
 * Erases every secret of the form and closes it.
 */
void
kwl_confirm_form_wipe(
	struct kwl_confirm_form *form)
{
	(void)form;
}

/*
 * Puts a character typed at the end of the field; one the field does not
 * take is left out.
 */
void
kwl_confirm_form_type(
	struct kwl_confirm_form *form,
	char character)
{
	(void)form;
	(void)character;
}

/*
 * Takes back the last character of the field.
 */
void
kwl_confirm_form_erase(
	struct kwl_confirm_form *form)
{
	(void)form;
}

/*
 * Enters what the field has (Enter, the keypad's OK, the arrow beside it).
 */
enum kwl_confirm_action
kwl_confirm_form_enter(
	struct kwl_confirm_form *form)
{
	(void)form;

	/* Nothing was typed. */
	return KWL_CONFIRM_STAY;
}

/*
 * Chooses another way to confirm (one KWL_CONFIRM_WAY_* bit).
 */
void
kwl_confirm_form_choose(
	struct kwl_confirm_form *form,
	unsigned way)
{
	(void)form;
	(void)way;
}

/*
 * Moves the keys' choice on (1, Tab) or back (-1, Shift+Tab).
 */
void
kwl_confirm_form_move(
	struct kwl_confirm_form *form,
	int step)
{
	(void)form;
	(void)step;
}

/*
 * Presses what the keys' choice is on (Enter): the field, a way or Cancel.
 */
enum kwl_confirm_action
kwl_confirm_form_press(
	struct kwl_confirm_form *form)
{
	(void)form;

	/* Nothing is there. */
	return KWL_CONFIRM_STAY;
}

/*
 * Erases what the caller has sent.
 */
void
kwl_confirm_form_sent(
	struct kwl_confirm_form *form)
{
	(void)form;
}

/*
 * Gives the texts of the form's step.
 */
void
kwl_confirm_form_texts(
	const struct kwl_confirm_form *form,
	struct kwl_confirm_texts *texts)
{
	(void)form;

	/* None. */
	texts->title = "";
	texts->line = "";
	texts->hint = "";
	texts->waiting = "";
}

/*
 * Gives the name of a way to confirm, a msgid.
 */
const char *
kwl_confirm_form_way_name(
	const struct kwl_confirm_form *form,
	unsigned way)
{
	(void)form;
	(void)way;

	/* None. */
	return "";
}

/*
 * Tells whether the step has a field (and its keypad).
 */
int
kwl_confirm_form_takes_text(
	const struct kwl_confirm_form *form)
{
	(void)form;

	/* It has none. */
	return 0;
}

/*
 * Tells whether the field takes digits alone, so that the keypad shows
 * them alone.
 */
int
kwl_confirm_form_digits(
	const struct kwl_confirm_form *form)
{
	(void)form;

	/* It has no field. */
	return 0;
}
