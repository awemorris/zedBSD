/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The window of the saved connections: the list of them on the left, the
 * fields of the chosen one (or of a new one) on the right, and the questions
 * before a connection is deleted or changes are left.  The view draws into a
 * canvas and says what the user chose; it knows no window, no thread and no
 * file, so a host test draws it into pictures.
 */

#ifndef RDP_HOSTS_VIEW_H
#define RDP_HOSTS_VIEW_H

#include "apps/terminal/common/rdp-hosts.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* The fields that cannot be used (bits of bad). */
#define HOSTS_BAD_NAME		1U
#define HOSTS_BAD_ADDRESS	2U
#define HOSTS_BAD_PORT		4U
#define HOSTS_BAD_USER		8U
#define HOSTS_BAD_DOMAIN	16U

/* The question being asked (asking). */
#define HOSTS_ASKING_NONE	0
#define HOSTS_ASKING_DELETE	1
#define HOSTS_ASKING_UNSAVED	2

/* What is done after the question about unsaved changes, besides showing a row (next). */
#define HOSTS_NEXT_NEW		(-1L)
#define HOSTS_NEXT_CLOSE	(-2L)

/*
 * What the user chose: nothing, connect with the fields, save them, delete
 * the chosen connection, or close the window.
 */
enum hosts_action {
	HOSTS_ACTION_NONE,
	HOSTS_ACTION_CONNECT,
	HOSTS_ACTION_SAVE,
	HOSTS_ACTION_DELETE,
	HOSTS_ACTION_CLOSE
};

/*
 * What the window of the saved connections shows, kept from one frame to the
 * next; its owner keeps it as long as the window.
 */
struct hosts_view {
	struct rdp_host_list list;		/* As in the file. */
	long selected;				/* The row shown, or -1 for a new connection. */
	struct kl_list rows;
	struct kl_field name;
	struct kl_field address;
	struct kl_field port;
	struct kl_field user;
	struct kl_field domain;
	struct kl_field password;
	unsigned bad;				/* The fields that cannot be used (HOSTS_BAD_*). */
	char message[256];			/* The red line under the fields, translated. */
	int asking;				/* The question shown (HOSTS_ASKING_*). */
	long next;				/* After the unsaved question: a row, HOSTS_NEXT_NEW or HOSTS_NEXT_CLOSE. */
	int locked;				/* The file cannot be written: Save and Delete are off. */
	int leaving;				/* Save was chosen in the unsaved question: next follows the save. */
	int closing;				/* The next frame says to close. */
	int redraw;				/* The frame drawn is already behind: draw again. */
	int moving;				/* Something still moves: draw again. */
	uint32_t focus_wanted;			/* The widget to give the keyboard at the next frame, or 0. */
	uint32_t focused;			/* The widget last brought into sight. */
	struct kl_scroll scroll;		/* The fields' card, when they do not all fit. */
};

/* Shows the first of the saved connections, or a new one when there is none.  Returns 0 or an errno value. */
int hosts_view_init(struct hosts_view *view, const struct rdp_host_list *list);

/* Erases the password and frees what the view holds. */
void hosts_view_release(struct hosts_view *view);

/* Draws one frame of the window (its own kl_ui frame) and returns what the user chose in it. */
enum hosts_action hosts_view_draw(struct hosts_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);

/*
 * Makes the connection the fields describe, splitting a user@host:port typed
 * as the address.  Returns 0, or EINVAL with bad and message set.  The caller
 * erases out, which holds the password.
 */
int hosts_view_entry(struct hosts_view *view, struct rdp_host_entry *out);

/* Tells whether the fields, but the password, differ from the connection shown. */
int hosts_view_changed(const struct hosts_view *view);

/* The window's close: asks first when there are changes; else the next frame says to close. */
void hosts_view_close(struct hosts_view *view);

/*
 * Takes the list as written after a save, with the saved connection's row,
 * and goes on to what was waiting for the save; returns HOSTS_ACTION_CLOSE
 * when that was closing the window.
 */
enum hosts_action hosts_view_saved(struct hosts_view *view, const struct rdp_host_list *list, long index);

/* Takes the list as written after the chosen connection was deleted. */
void hosts_view_deleted(struct hosts_view *view, const struct rdp_host_list *list);

/*
 * Shows a new connection, asking first when there are changes; does nothing
 * while a question is shown.
 */
void hosts_view_new(struct hosts_view *view);

/* Erases the password's field (a connection took the password). */
void hosts_view_wipe_password(struct hosts_view *view);

/*
 * Lists the window's glass panels, the list's and the card's, for a window of
 * width by height units, in units.  Returns how many were written.
 */
size_t hosts_view_panels(int width, int height, struct kl_glass_panel *panels, size_t capacity);

#endif
