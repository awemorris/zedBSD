/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form that adds or changes a server (form.h): its title and Cancel.
 */

#include "userland/desktop/remotefiles/form.h"

#include <errno.h>
#include <stdlib.h>

/* The panel's parts: the inner margin, the title's height and the space after it. */
#define FORM_PAD		20
#define FORM_TITLE_HEIGHT	30
#define FORM_GAP		16

/* The title's text size, and the narrowest Cancel. */
#define FORM_TEXT_TITLE		20U
#define FORM_BUTTON_MIN		88

/* The widgets' ids, apart from those of the other parts of the window. */
#define FORM_ID_CANCEL		401U

/* What the form keeps between frames. */
struct rf_form {
	int editing;	/* a kept server is changed, not a new one made */
	int busy;	/* its Connect or Save is under way */
};

/*
 * Makes the form's state.
 */
int
rf_form_open(
	struct rf_form **form)
{
	struct rf_form *made;

	/* The state starts empty. */
	made = calloc(1U, sizeof(*made));
	*form = made;
	if (made == NULL)
		return ENOMEM;

	/* Succeeded. */
	return 0;
}

/*
 * Lets go of the form, wiping what was typed.
 */
void
rf_form_close(
	struct rf_form *form)
{
	/* Nothing was made. */
	if (form == NULL)
		return;

	/* The password goes first. */
	rf_form_wipe(form);
	free(form);
}

/*
 * Starts the form for a kept server, or for a new one.
 */
void
rf_form_show(
	struct rf_form *form,
	const struct rf_registration *entry)
{
	/* What was typed before goes. */
	rf_form_wipe(form);
	form->busy = 0;
	form->editing = 0;
	if (entry != NULL)
		form->editing = 1;
}

/*
 * Draws the form and tells whether it may go.
 */
int
rf_form_draw(
	struct rf_form *form,
	struct rf_draw *draw,
	const struct kl_rect *place,
	const struct kl_rect *window,
	struct rf_view_wish *wish)
{
	const struct kl_style *style;
	const char *title;
	struct kl_rect button;
	unsigned flags;
	int baseline;
	int pressed;
	int width;

	/* The form's own question and choices come with its fields. */
	(void)window;
	(void)wish;
	style = draw->style;

	/* The title says which of the two it is. */
	title = kl_tr("New Server");
	if (form->editing)
		title = kl_tr("Edit Server");
	baseline = kl_text_center(FORM_TEXT_TITLE, place->y + FORM_PAD, FORM_TITLE_HEIGHT);
	(void)kl_text_draw_fit(style->text, style->canvas, place->x + FORM_PAD, baseline, title, FORM_TEXT_TITLE, 1, place->width - 2 * FORM_PAD, style->theme->text);

	/* Cancel. */
	width = kl_button_width(style, kl_tr("Cancel"));
	if (width < FORM_BUTTON_MIN)
		width = FORM_BUTTON_MIN;
	button.x = place->x + FORM_PAD;
	button.y = place->y + FORM_PAD + FORM_TITLE_HEIGHT + FORM_GAP;
	button.width = width;
	button.height = style->theme->control_height;
	flags = 0U;
	if (form->busy)
		flags = KL_BUTTON_DISABLED;
	pressed = kl_button(draw->ui, style, FORM_ID_CANCEL, &button, kl_tr("Cancel"), flags);

	/* A cancelled form may go. */
	if (pressed && !form->busy)
		return 1;

	/* Succeeded: the form stays. */
	return 0;
}

/*
 * Tells whether the form may be left without losing what was typed.
 */
int
rf_form_leave(
	struct rf_form *form)
{
	/* The form has no fields to lose yet. */
	(void)form;
	return 1;
}

/*
 * Says that the form's Connect or Save is under way.
 */
void
rf_form_busy(
	struct rf_form *form,
	int busy)
{
	/* Its controls are off meanwhile. */
	form->busy = busy;
}

/*
 * Takes what made the form's Connect or Save fail.
 */
void
rf_form_failed(
	struct rf_form *form,
	const struct rf_client_result *result)
{
	/* The form is free for another try. */
	(void)result;
	form->busy = 0;
}

/*
 * Takes the shared folders a test listed.
 */
void
rf_form_shares(
	struct rf_form *form,
	const struct rf_client_share *shares,
	size_t count,
	int more)
{
	/* The form has no field for one yet. */
	(void)form;
	(void)shares;
	(void)count;
	(void)more;
}

/*
 * Tells whether a test with these fields listed the folders.
 */
int
rf_form_signed_in(
	const struct rf_form *form)
{
	/* No test is run by this form yet. */
	(void)form;
	return 0;
}

/*
 * Copies the password typed.
 */
int
rf_form_take_password(
	struct rf_form *form,
	char *password,
	size_t size)
{
	/* The form has no password field yet: it reads as empty. */
	(void)form;
	if (size > 0U)
		password[0] = '\0';
	return 0;
}

/*
 * Wipes the password typed.
 */
void
rf_form_wipe(
	struct rf_form *form)
{
	/* The form holds none yet. */
	(void)form;
}
