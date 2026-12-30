/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dialog that confirms who the person is and takes their new PIN
 * (confirm-ask.c, drawn by confirm-draw.c): a card of the lock screen's
 * look over everything the compositor draws, which has every input while it
 * shows, as the administrator's dialog has (admin-ask.c).
 *
 * Who does what:
 *   system.c          takes a program's change request, asks the session
 *                     manager (kl_backend_session_change), hands every
 *                     answer of it to kwl_confirm_ask_take, and tells the
 *                     program the end
 *   confirm-ask.c     shows the dialog, has the input, and sends what the
 *                     person typed or that they do not go on; it never
 *                     answers the program
 *   confirm-form.c    what each step shows and takes
 *   confirm-draw.c    draws it, over the parts confirm-ask.c lays out
 *
 * The dialog takes no press and no key for a moment after its first frame,
 * so that a click meant for what was there before is not an answer; keys
 * still held when it closes reach no program.  It is given up (the change
 * is cancelled) when nobody touches it for a minute, by Esc, by Cancel, by
 * the lock, by the power button and when the program's window goes; while
 * the manager checks or works the minute does not run.
 *
 * Nothing a program says is shown in it: the texts are the compositor's.
 * The hands of another machine that uses this one's screen over the network
 * do not reach it.
 */

#ifndef KWL_CONFIRM_ASK_H
#define KWL_CONFIRM_ASK_H

#include "confirm-form.h"
#include "lock-keypad.h"

#include "userland/desktop/paths.h"

#include <stdint.h>

struct kl_backend_change_answer;
struct kwl_client;
struct kwl_list;
struct kwl_object;
struct kwl_server;

/* The program whose change is the person's own, and how long after a press it is (milliseconds). */
#define KWL_CONFIRM_ASK_SETTINGS	KEILAND_BINDIR "/settings"
#define KWL_CONFIRM_ASK_FRESH_MS	10000U

/* What a place of the dialog is. */
enum kwl_confirm_part {
	/* The card itself, and a place outside it. */
	KWL_CONFIRM_PART_NONE,
	KWL_CONFIRM_PART_OUTSIDE,
	/* The field, and the arrow beside it. */
	KWL_CONFIRM_PART_FIELD,
	KWL_CONFIRM_PART_ENTER,
	/* A key of the keypad (index: its place in keys), a way to confirm (index: its KWL_CONFIRM_WAY_* bit), Cancel. */
	KWL_CONFIRM_PART_KEY,
	KWL_CONFIRM_PART_WAY,
	KWL_CONFIRM_PART_CANCEL
};

/* The most ways a card lists. */
#define KWL_CONFIRM_WAYS	3U

/*
 * The dialog's places for one screen and one step, in logical pixels of the
 * output (x, y, width, height), laid out by confirm-ask.c and drawn by
 * confirm-draw.c, so that a press is on what the person sees.  A place the
 * step does not have is empty.
 */
struct kwl_confirm_layout {
	int32_t card[4];
	int32_t title[4];
	int32_t line[4];
	int32_t person[4];
	int32_t field[4];
	int32_t enter[4];
	int32_t message[4];
	int32_t cancel[4];
	struct kwl_keypad_key keys[KWL_KEYPAD_KEYS];
	size_t key_count;
	int32_t ways[KWL_CONFIRM_WAYS][4];
	unsigned way_bits[KWL_CONFIRM_WAYS];
	size_t way_count;
};

/*
 * What confirm-draw.c draws: the form, the places, the keypad's face, the
 * part the pointer is on and the one pressed (index as in the part), and
 * how far the dialog has opened (0 to 1).
 */
struct kwl_confirm_view {
	const struct kwl_confirm_form *form;
	const struct kwl_keypad *keypad;
	struct kwl_confirm_layout layout;
	enum kwl_confirm_part hover;
	unsigned hover_index;
	enum kwl_confirm_part pressed;
	unsigned pressed_index;
	float opened;
};

/* The dialog (confirm-ask.c). */
int kwl_confirm_ask_available(struct kwl_server *server);
int kwl_confirm_ask_begin(struct kwl_server *server, struct kwl_object *surface, enum kwl_confirm_change change, enum kwl_confirm_have have);
void kwl_confirm_ask_take(struct kwl_server *server, const struct kl_backend_change_answer *answer);
void kwl_confirm_ask_close(struct kwl_server *server, const char *why);
int kwl_confirm_ask_showing(void);
int kwl_confirm_ask_holds(struct kwl_server *server);
int kwl_confirm_ask_button(struct kwl_server *server, uint32_t button, uint32_t state);
int kwl_confirm_ask_motion(struct kwl_server *server);
int kwl_confirm_ask_key(struct kwl_server *server, uint32_t key, uint32_t state);
void kwl_confirm_ask_tick(struct kwl_server *server);
void kwl_confirm_ask_refit(void);
void kwl_confirm_ask_gone(struct kwl_object *surface);
void kwl_confirm_ask_draw(struct kwl_server *server, struct kwl_list *command);
void kwl_confirm_ask_draw_head(struct kwl_server *server, struct kwl_list *command);

/* Its drawing (confirm-draw.c). */
void kwl_confirm_draw(struct kwl_server *server, struct kwl_list *command, const struct kwl_confirm_view *view);

#endif
