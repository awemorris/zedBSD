/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keyboard as the UEFI loader's boot menu reads it.
 *
 * One call returns at most one key and never waits.  The extended console
 * input that the boot keys opened is used when there is one, because it says
 * which modifiers came with a key; otherwise the plain console input is
 * read, which knows no modifiers.  A read that fails is no key.  A control
 * character without a meaning of its own is read as Control with its letter,
 * so a firmware that sends no modifiers still edits the typed line; Tab is a
 * key of its own, and a Control-I typed with Ctrl comes with Ctrl's modifier.
 */

#include "menu-keys.h"

#include "bootloader/common/boot-override.h"

/*
 * The most events one call reads.
 *
 * A firmware that reports modifier keys alone may keep answering with an
 * event that is no key, so reading has to end without one.
 */
#define MENU_KEYS_READ_MAX	32U

/* The scan codes of the console input (UEFI Specification 2.10, Simple Text Input). */
#define MENU_SCAN_UP		0x01U
#define MENU_SCAN_DOWN		0x02U
#define MENU_SCAN_RIGHT		0x03U
#define MENU_SCAN_LEFT		0x04U
#define MENU_SCAN_HOME		0x05U
#define MENU_SCAN_END		0x06U
#define MENU_SCAN_DELETE	0x08U
#define MENU_SCAN_PAGE_UP	0x09U
#define MENU_SCAN_PAGE_DOWN	0x0aU
#define MENU_SCAN_ESCAPE	0x17U

/* The characters a key may give that have a meaning of their own. */
#define MENU_CHARACTER_BACKSPACE	0x08U
#define MENU_CHARACTER_TAB		0x09U
#define MENU_CHARACTER_LINE_FEED	0x0aU
#define MENU_CHARACTER_RETURN		0x0dU
#define MENU_CHARACTER_ESCAPE		0x1bU
#define MENU_CHARACTER_FIRST		0x20U
#define MENU_CHARACTER_LAST		0x7eU
#define MENU_CHARACTER_DELETE		0x7fU

/* The control characters a letter makes with Control, and what gives the small letter back. */
#define MENU_CHARACTER_CONTROL_FIRST	0x01U
#define MENU_CHARACTER_CONTROL_LAST	0x1aU
#define MENU_CHARACTER_CONTROL_TO_LETTER	0x60U

static int read_extended(struct zbl_uefi_boot_keys *boot_keys, struct zbl_menu_key *key);
static int read_plain(EFI_SIMPLE_TEXT_INPUT_PROTOCOL *plain, struct zbl_menu_key *key);
static enum zbl_menu_key_kind scan_kind(unsigned scan);
static enum zbl_menu_key_kind character_kind(unsigned character);
static void set_key(struct zbl_menu_key *key, const EFI_INPUT_KEY *typed, unsigned modifiers);
static void control_letter(struct zbl_menu_key *key, const EFI_INPUT_KEY *typed);

/*
 * Chooses the input the menu reads.
 *
 * The boot keys must have been opened first; the plain console input serves
 * a firmware that has no extended one.
 */
void
zbl_uefi_menu_keys_open(
	struct zbl_uefi_menu_keys *keys,
	struct zbl_uefi_boot_keys *boot_keys,
	EFI_SYSTEM_TABLE *system)
{
	/* Starts with no input. */
	keys->boot_keys = boot_keys;
	keys->plain = 0;

	/* A firmware without a system table has no console either. */
	if (system == 0)
		return;

	/* Keeps the console input to read when the extended one is missing. */
	keys->plain = system->ConIn;
}

/*
 * Reads one key typed, without waiting.
 *
 * Returns 1 with the key, or 0 with kind NONE when nothing was typed.
 */
int
zbl_uefi_menu_keys_read(
	struct zbl_uefi_menu_keys *keys,
	struct zbl_menu_key *key)
{
	int got;

	/* Starts with no key. */
	key->kind = ZBL_MENU_KEY_NONE;
	key->character = 0;
	key->modifiers = 0U;

	/* Reads the extended input, which also says the modifiers. */
	if (keys->boot_keys != 0 && keys->boot_keys->input != 0) {
		got = read_extended(keys->boot_keys, key);
		return got;
	}

	/* Reads the plain input, if the firmware has one. */
	if (keys->plain != 0 && keys->plain->ReadKeyStroke != 0) {
		got = read_plain(keys->plain, key);
		return got;
	}

	/* A firmware with neither never gives a key. */
	return 0;
}

/*
 * Whether a key read is Control-C: the letter with Control, as the extended
 * input reports it or as made from the control character.  Shift or Alt held
 * as well does not change it.
 */
int
zbl_uefi_menu_key_control_c(
	const struct zbl_menu_key *key)
{
	/* The letter in either case. */
	if (key->kind != ZBL_MENU_KEY_CHARACTER)
		return 0;
	if (key->character != 'c' && key->character != 'C')
		return 0;

	/* Without Control it is only the letter. */
	if ((key->modifiers & ZBL_BOOT_OVERRIDE_KMSG) == 0U)
		return 0;

	/* Reports Control-C. */
	return 1;
}

/*
 * Whether a key read is Space with Control, Shift or Alt held: a person taps
 * it to send the modifier as a boot key, to a firmware that reports modifiers
 * only with a key.
 */
int
zbl_uefi_menu_key_boot_tap(
	const struct zbl_menu_key *key)
{
	/* Only Space. */
	if (key->kind != ZBL_MENU_KEY_CHARACTER || key->character != ' ')
		return 0;

	/* Without a modifier it is only Space. */
	if (key->modifiers == 0U)
		return 0;

	/* Reports the tap. */
	return 1;
}

/* Reads the next key of the extended input, keeping the modifiers seen. */
static int
read_extended(
	struct zbl_uefi_boot_keys *boot_keys,
	struct zbl_menu_key *key)
{
	EFI_KEY_DATA data;
	EFI_STATUS status;
	unsigned modifiers;
	unsigned count;
	int failed;

	/* Passes over the events that are no key, a bounded number at most. */
	for (count = 0U; count < MENU_KEYS_READ_MAX; count++) {
		/* Clears the event, so a firmware that fills only part of it adds no stale bits. */
		data.Key.ScanCode = 0U;
		data.Key.UnicodeChar = 0U;
		data.KeyState.KeyShiftState = 0U;
		data.KeyState.KeyToggleState = 0U;

		/* Reads the next event, or learns that the queue is empty. */
		status = boot_keys->input->ReadKeyStrokeEx(boot_keys->input, &data);

		/* An empty queue still says which modifiers are held now. */
		if (status == EFI_NOT_READY) {
			modifiers = zbl_uefi_boot_keys_from_state(&data);
			boot_keys->held |= modifiers;
			break;
		}

		/* Any other error gives no key, and its data is not trusted. */
		failed = EFI_ERROR(status);
		if (failed)
			break;

		/* Gathers the modifiers the event came with, for the boot keys. */
		modifiers = zbl_uefi_boot_keys_from_state(&data);
		boot_keys->held |= modifiers;

		/* A modifier pressed alone is no key. */
		if (data.Key.ScanCode == 0U && data.Key.UnicodeChar == 0U)
			continue;

		/* Succeeded: the key is the event's. */
		set_key(key, &data.Key, modifiers);
		return 1;
	}

	/* Nothing was typed. */
	return 0;
}

/* Reads the next key of the plain console input. */
static int
read_plain(
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL *plain,
	struct zbl_menu_key *key)
{
	EFI_INPUT_KEY typed;
	EFI_STATUS status;
	unsigned count;
	int failed;

	/* Passes over the empty events, a bounded number at most. */
	for (count = 0U; count < MENU_KEYS_READ_MAX; count++) {
		/* Clears the key, so a firmware that fills only part of it adds nothing. */
		typed.ScanCode = 0U;
		typed.UnicodeChar = 0U;

		/* Reads the next key; an empty queue and an error both end the read. */
		status = plain->ReadKeyStroke(plain, &typed);
		failed = EFI_ERROR(status);
		if (failed)
			break;

		/* An event with neither a scan code nor a character is no key. */
		if (typed.ScanCode == 0U && typed.UnicodeChar == 0U)
			continue;

		/* Succeeded: the key was read, with no modifiers. */
		set_key(key, &typed, 0U);
		return 1;
	}

	/* Nothing was typed. */
	return 0;
}

/* Names the key a scan code stands for. */
static enum zbl_menu_key_kind
scan_kind(
	unsigned scan)
{
	enum zbl_menu_key_kind kind;

	/* The keys the menu uses have a name; all the others are just keys. */
	switch (scan) {
	case MENU_SCAN_UP:
		kind = ZBL_MENU_KEY_UP;
		break;
	case MENU_SCAN_DOWN:
		kind = ZBL_MENU_KEY_DOWN;
		break;
	case MENU_SCAN_RIGHT:
		kind = ZBL_MENU_KEY_RIGHT;
		break;
	case MENU_SCAN_LEFT:
		kind = ZBL_MENU_KEY_LEFT;
		break;
	case MENU_SCAN_HOME:
		kind = ZBL_MENU_KEY_HOME;
		break;
	case MENU_SCAN_END:
		kind = ZBL_MENU_KEY_END;
		break;
	case MENU_SCAN_DELETE:
		kind = ZBL_MENU_KEY_DELETE;
		break;
	case MENU_SCAN_PAGE_UP:
		kind = ZBL_MENU_KEY_PAGE_UP;
		break;
	case MENU_SCAN_PAGE_DOWN:
		kind = ZBL_MENU_KEY_PAGE_DOWN;
		break;
	case MENU_SCAN_ESCAPE:
		kind = ZBL_MENU_KEY_ESCAPE;
		break;
	default:
		kind = ZBL_MENU_KEY_OTHER;
		break;
	}

	/* Reports the name of the key. */
	return kind;
}

/* Names the key a character stands for. */
static enum zbl_menu_key_kind
character_kind(
	unsigned character)
{
	/* The keys that send a control character. */
	if (character == MENU_CHARACTER_RETURN || character == MENU_CHARACTER_LINE_FEED)
		return ZBL_MENU_KEY_ENTER;
	if (character == MENU_CHARACTER_BACKSPACE || character == MENU_CHARACTER_DELETE)
		return ZBL_MENU_KEY_BACKSPACE;
	if (character == MENU_CHARACTER_ESCAPE)
		return ZBL_MENU_KEY_ESCAPE;

	/* A character the menu can type. */
	if (character >= MENU_CHARACTER_FIRST && character <= MENU_CHARACTER_LAST)
		return ZBL_MENU_KEY_CHARACTER;

	/* Any other character is a key without a meaning here. */
	return ZBL_MENU_KEY_OTHER;
}

/* Fills the menu's key from the key the firmware read. */
static void
set_key(
	struct zbl_menu_key *key,
	const EFI_INPUT_KEY *typed,
	unsigned modifiers)
{
	/* A scan code names a key that sends no character. */
	if (typed->ScanCode != 0U) {
		key->kind = scan_kind(typed->ScanCode);
	} else {
		key->kind = character_kind(typed->UnicodeChar);
		if (key->kind == ZBL_MENU_KEY_CHARACTER)
			key->character = (char)typed->UnicodeChar;
	}

	/* The modifiers held with the key. */
	key->modifiers = modifiers;

	/* A control character with no meaning of its own is Control held with its letter. */
	control_letter(key, typed);
}

/*
 * Turns a control character the firmware sends for Control with a letter into
 * the letter with the Control modifier.
 */
static void
control_letter(
	struct zbl_menu_key *key,
	const EFI_INPUT_KEY *typed)
{
	/* Only a character without a meaning of its own; Return and Backspace have one. */
	if (typed->ScanCode != 0U || key->kind != ZBL_MENU_KEY_OTHER)
		return;
	if (typed->UnicodeChar < MENU_CHARACTER_CONTROL_FIRST || typed->UnicodeChar > MENU_CHARACTER_CONTROL_LAST)
		return;

	/* Tab sends the character of Control-I, but no Control is held with it. */
	if (typed->UnicodeChar == MENU_CHARACTER_TAB)
		return;

	/* The letter of the control character. */
	key->kind = ZBL_MENU_KEY_CHARACTER;
	key->character = (char)(typed->UnicodeChar + MENU_CHARACTER_CONTROL_TO_LETTER);
	key->modifiers |= ZBL_BOOT_OVERRIDE_KMSG;
}
