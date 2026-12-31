/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's waits for a key.
 *
 * A wait is turns of 20 ms: each reads one key and, when there is none,
 * stalls, so fifty stalls are a second whatever is typed.  The first screen's
 * wait shows the time passing as a row of dots, one more every ten turns,
 * with the cursor after the last; a screen that cannot show it only loses the
 * dots and the wait is as long.
 */

#include "menu-wait.h"

/* The turns between two dots of the first screen. */
#define DOT_TURNS	10U

static void dots_draw(struct zbl_uefi_text_view *view, unsigned row, unsigned dots);

/* Starts a wait that reads keys from the given keyboard. */
void
zbl_uefi_wait_open(
	struct zbl_uefi_wait *wait,
	EFI_BOOT_SERVICES *boot,
	struct zbl_uefi_menu_keys *keys)
{
	wait->boot = boot;
	wait->keys = keys;
	wait->turns = 0U;
}

/*
 * Runs one turn of a wait.
 *
 * A key read ends the turn at once.  Without one the turn stalls 20 ms, and
 * every fiftieth stall reports that a second has passed.
 */
enum zbl_uefi_wait_event
zbl_uefi_wait_turn(
	struct zbl_uefi_wait *wait,
	struct zbl_menu_key *key)
{
	int got;

	/* A key is given without waiting. */
	got = zbl_uefi_menu_keys_read(wait->keys, key);
	if (got)
		return ZBL_UEFI_WAIT_KEY;

	/* Without one, the turn takes its time. */
	if (wait->boot->Stall != 0)
		(void)wait->boot->Stall(ZBL_UEFI_WAIT_TURN_MICROSECONDS);
	wait->turns++;

	/* Says when the turns made a second. */
	if (wait->turns % ZBL_UEFI_WAIT_TURNS_PER_SECOND == 0U)
		return ZBL_UEFI_WAIT_SECOND;

	/* Nothing happened. */
	return ZBL_UEFI_WAIT_NOTHING;
}

/*
 * Says how many dots the wait shows on a row of the columns: one from its
 * start and one more every ten turns, up to one column short of the row.
 */
unsigned
zbl_uefi_start_dots(
	const struct zbl_uefi_wait *wait,
	unsigned columns)
{
	unsigned dots;

	/* A row too narrow for a dot and the cursor shows none. */
	if (columns <= 1U)
		return 0U;

	dots = 1U + wait->turns / DOT_TURNS;
	if (dots > columns - 1U)
		dots = columns - 1U;

	/* Reports the dots. */
	return dots;
}

/*
 * Waits the seconds, showing a dot more on the row every 0.2 seconds and the
 * cursor after them, up to one column short of the row's end; the wait goes on
 * once the row is full.
 *
 * Return ends the wait at once, with or without a modifier, and so does
 * Control-C.  Every other key is read and counts for nothing; it does not make
 * the wait longer or shorter.  Returns whether the time ran out, the start was
 * asked for now or the command line was asked for.
 */
enum zbl_uefi_start_end
zbl_uefi_start_wait(
	struct zbl_uefi_wait *wait,
	struct zbl_uefi_text_view *view,
	unsigned row,
	unsigned seconds)
{
	struct zbl_menu_key key;
	enum zbl_uefi_wait_event event;
	unsigned whole;
	unsigned done;
	unsigned dots;
	unsigned next;
	int interrupted;

	whole = seconds * ZBL_UEFI_WAIT_TURNS_PER_SECOND;
	done = 0U;
	wait->turns = 0U;

	/* Shows the first dot; a screen without a view shows none. */
	dots = 0U;
	if (view != 0 && whole != 0U)
		dots = zbl_uefi_start_dots(wait, view->layout.columns);
	if (dots != 0U)
		dots_draw(view, row, dots);

	/* Reads keys and stalls until the time is up, Return or Control-C. */
	while (done < whole) {
		event = zbl_uefi_wait_turn(wait, &key);
		if (event == ZBL_UEFI_WAIT_KEY) {
			interrupted = zbl_uefi_menu_key_control_c(&key);
			if (interrupted)
				return ZBL_UEFI_START_COMMAND_LINE;
			if (key.kind == ZBL_MENU_KEY_ENTER)
				return ZBL_UEFI_START_NOW;
			continue;
		}

		/* One more dot, while the row has room and the time is not up. */
		done++;
		if (done < whole && dots != 0U) {
			next = zbl_uefi_start_dots(wait, view->layout.columns);
			if (next != dots) {
				dots = next;
				dots_draw(view, row, dots);
			}
		}
	}

	/* The time ran out. */
	return ZBL_UEFI_START_TIME;
}

/* Draws the row of the dots, with the cursor in the column after the last. */
static void
dots_draw(
	struct zbl_uefi_text_view *view,
	unsigned row,
	unsigned dots)
{
	char text[ZBL_TEXT_COLUMNS];
	unsigned index;

	/* At most one column short of the widest row. */
	for (index = 0U; index < dots && index < sizeof(text); index++)
		text[index] = '.';
	zbl_uefi_text_view_row(view, row, text, index, (int)index, ZBL_TEXT_NO_MARK);
}
