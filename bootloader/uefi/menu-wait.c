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
 * stalls, so fifty stalls are a second whatever the keyboard does.  The first
 * screen's wait shows nothing of the time passing, and any key ends it but the
 * tap of Space that carries a boot key.
 */

#include "menu-wait.h"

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
		(void)wait->boot->Stall(ZBL_UEFI_WAIT_TURN_MS * 1000U);
	wait->turns++;

	/* Says when the turns made a second. */
	if (wait->turns % ZBL_UEFI_WAIT_TURNS_PER_SECOND == 0U)
		return ZBL_UEFI_WAIT_SECOND;

	/* Nothing happened. */
	return ZBL_UEFI_WAIT_NOTHING;
}

/*
 * Waits the milliseconds for a key.
 *
 * Any key read ends the wait, with or without a modifier; a modifier alone is
 * no key, as the keyboard does not give one.  Space with a modifier held is
 * read and waited past: it only carries the modifier as a boot key.  Without
 * another key the wait lasts the time, in whole turns of 20 ms.
 */
enum zbl_uefi_start_end
zbl_uefi_start_wait(
	struct zbl_uefi_wait *wait,
	unsigned milliseconds)
{
	struct zbl_menu_key key;
	enum zbl_uefi_wait_event event;
	unsigned whole;
	unsigned done;
	int tap;

	whole = milliseconds / ZBL_UEFI_WAIT_TURN_MS;
	done = 0U;
	wait->turns = 0U;

	/* Reads keys and stalls until the time is up or a key comes. */
	while (done < whole) {
		event = zbl_uefi_wait_turn(wait, &key);
		if (event == ZBL_UEFI_WAIT_KEY) {
			tap = zbl_uefi_menu_key_boot_tap(&key);
			if (tap)
				continue;
			return ZBL_UEFI_START_KEY;
		}
		done++;
	}

	/* The time ran out. */
	return ZBL_UEFI_START_TIME;
}
