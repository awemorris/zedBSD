/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the keys the text console swaps.
 *
 * The console driver is included as it is built, so that the test reaches the
 * change of the swaps, and the kernel's keymap is linked from the input
 * driver.  Events are published as an input device would, and what the console
 * would hand its terminals is taken off its queue.
 *
 * The expected values are the keymap's: a character or a key code, with the
 * Shift, Ctrl and Alt bits of the modifiers held, and the release bit on a
 * release.
 */

/* The source first: the host's headers come after the kernel's types. */
#include CONSOLE_SOURCE

#include <stdio.h>
#include <string.h>

/* The key codes the console gives for the keys that are not characters. */
#define CTRL_KEY	0x174U
#define CAPS_KEY	0x171U
#define ALT_KEY		0x173U
#define SHIFT_KEY	0x170U
#define F2_KEY		0x163U

#define SHIFT		0x00010000U
#define CTRL		0x00020000U
#define ALT		0x00040000U
#define UP		0x00080000U

/* What the events of the cases are told apart by. */
enum event_form {
	BY_CODE,
	BY_SYMBOL,
};

static int failures;
static int checks;

/* The name of the case that is running. */
static const char *current_case;

/* The one input device of the test; only its address is used. */
static int device_storage;

/* The lock of the console, which this single thread never waits on. */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	(void)lock;
	(void)rank;
	(void)name;
}

/* Takes the lock. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0;
}

/* Lets the lock go. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)lock;
	(void)irq;
}

/* The queue of the dispatcher, which nobody waits on here. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

/* Wakes nobody. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

/* Publishes one report holding one event, or none for a bare report. */
static void
publish(
	unsigned flags,
	unsigned code,
	const char *symbol,
	int value)
{
	static struct input_report report;

	memset(&report, 0, sizeof(report));
	report.device = (struct input_device *)&device_storage;
	report.device_id = 1;
	report.flags = flags;
	if (symbol != NULL || code != KEY_RESERVED) {
		report.event_count = 1;
		report.events[0].event.type = EV_KEY;
		report.events[0].event.code = (uint16_t)code;
		report.events[0].event.value = value;
		if (symbol != NULL) {
			strncpy(report.events[0].symbol, symbol, sizeof(report.events[0].symbol) - 1U);
			if (value == 0)
				report.events[0].key_flags = KERN_KEY_EVENT_RELEASE;
			else if (value == 2)
				report.events[0].key_flags = KERN_KEY_EVENT_REPEAT;
			else
				report.events[0].key_flags = KERN_KEY_EVENT_PRESS;
		}
	}

	console_input_ownership_test_publish(&report);
}

/* Sends one key, named by its code or by its symbol. */
static void
key(
	enum event_form form,
	unsigned code,
	const char *symbol,
	int value)
{
	if (form == BY_CODE)
		publish(0, code, NULL, value);
	else
		publish(0, KEY_RESERVED, symbol, value);
}

/* Takes the next translated value and compares it. */
static void
expect(
	int line,
	uint32_t wanted)
{
	uint32_t got;
	int have;

	checks++;
	got = 0;
	have = console_input_ownership_test_pop(&got, NULL, NULL);
	if (!have) {
		printf("%s:%d: nothing, wanted 0x%x\n", current_case, line, wanted);
		failures++;
		return;
	}
	if (got != wanted) {
		printf("%s:%d: got 0x%x, wanted 0x%x\n", current_case, line, got, wanted);
		failures++;
	}
}

/* Checks that the console has nothing to hand over. */
static void
expect_none(
	int line)
{
	uint32_t got;
	int have;

	checks++;
	got = 0;
	have = console_input_ownership_test_pop(&got, NULL, NULL);
	if (have) {
		printf("%s:%d: got 0x%x, wanted nothing\n", current_case, line, got);
		failures++;
	}
}

/* Starts a case from a clean console. */
static void
begin(
	const char *name,
	uint32_t swaps)
{
	current_case = name;
	console_input_ownership_test_reset();
	console_key_swaps_set(swaps);
}

/* Nothing is swapped. */
static void
test_off(
	enum event_form form)
{
	begin("off: Caps Lock locks", 0);
	key(form, KEY_CAPSLOCK, "capslock", 1);
	expect(__LINE__, CAPS_KEY);
	key(form, KEY_CAPSLOCK, "capslock", 0);
	expect(__LINE__, CAPS_KEY | UP);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'C');

	begin("off: left Ctrl is Ctrl", 0);
	key(form, KEY_LEFTCTRL, "leftctrl", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c' | CTRL);

	begin("off: Alt is Alt, Super is no modifier", 0);
	key(form, KEY_LEFTALT, "leftalt", 1);
	expect(__LINE__, ALT_KEY | ALT);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY | ALT);
	key(form, KEY_F2, "f2", 0);
	expect(__LINE__, F2_KEY | ALT | UP);
	key(form, KEY_LEFTALT, "leftalt", 0);
	expect(__LINE__, ALT_KEY | UP);
	key(form, KEY_LEFTMETA, "leftmeta", 1);
	expect_none(__LINE__);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY);
}

/* Left Ctrl and Caps Lock are swapped. */
static void
test_ctrl_caps(
	enum event_form form)
{
	begin("ctrl_caps: Caps Lock is Ctrl", KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_CAPSLOCK, "capslock", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c' | CTRL);
	key(form, KEY_C, "c", 0);
	expect(__LINE__, 'c' | CTRL | UP);
	key(form, KEY_CAPSLOCK, "capslock", 0);
	expect(__LINE__, CTRL_KEY | UP);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c');

	begin("ctrl_caps: left Ctrl locks, once a press", KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_LEFTCTRL, "leftctrl", 1);
	expect(__LINE__, CAPS_KEY);
	key(form, KEY_LEFTCTRL, "leftctrl", 2);
	expect(__LINE__, CAPS_KEY);
	key(form, KEY_LEFTCTRL, "leftctrl", 0);
	expect(__LINE__, CAPS_KEY | UP);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'C');
	key(form, KEY_C, "c", 0);
	expect(__LINE__, 'C' | UP);
	key(form, KEY_LEFTCTRL, "leftctrl", 1);
	expect(__LINE__, CAPS_KEY);
	key(form, KEY_LEFTCTRL, "leftctrl", 0);
	expect(__LINE__, CAPS_KEY | UP);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c');

	begin("ctrl_caps: right Ctrl stays Ctrl", KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_RIGHTCTRL, "rightctrl", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c' | CTRL);
}

/* Alt and Super are swapped on each side. */
static void
test_alt_super(
	enum event_form form)
{
	begin("alt_super: left Super is Alt", KERN_CONSOLE_SWAP_ALT_SUPER);
	key(form, KEY_LEFTMETA, "leftmeta", 1);
	expect(__LINE__, ALT_KEY | ALT);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY | ALT);
	key(form, KEY_F2, "f2", 0);
	expect(__LINE__, F2_KEY | ALT | UP);
	key(form, KEY_LEFTMETA, "leftmeta", 0);
	expect(__LINE__, ALT_KEY | UP);

	begin("alt_super: left Alt is no modifier", KERN_CONSOLE_SWAP_ALT_SUPER);
	key(form, KEY_LEFTALT, "leftalt", 1);
	expect_none(__LINE__);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY);

	begin("alt_super: right Super is Alt", KERN_CONSOLE_SWAP_ALT_SUPER);
	key(form, KEY_RIGHTMETA, "rightmeta", 1);
	expect(__LINE__, ALT_KEY | ALT);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY | ALT);

	begin("alt_super: right Alt is no modifier", KERN_CONSOLE_SWAP_ALT_SUPER);
	key(form, KEY_RIGHTALT, "rightalt", 1);
	expect_none(__LINE__);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY);

	begin("alt_super: Ctrl and Caps Lock are not touched", KERN_CONSOLE_SWAP_ALT_SUPER);
	key(form, KEY_LEFTCTRL, "leftctrl", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c' | CTRL);
}

/* The swaps change while keys are held. */
static void
test_change(
	enum event_form form)
{
	begin("change: Ctrl held while turned on", 0);
	key(form, KEY_LEFTCTRL, "leftctrl", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	console_key_swaps_set(KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_LEFTCTRL, "leftctrl", 0);
	expect(__LINE__, CTRL_KEY | UP);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c');

	begin("change: Caps Lock held while turned off", KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_CAPSLOCK, "capslock", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	console_key_swaps_set(0);
	key(form, KEY_CAPSLOCK, "capslock", 0);
	expect(__LINE__, CTRL_KEY | UP);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c');

	begin("change: Shift held stays", 0);
	key(form, KEY_LEFTSHIFT, "leftshift", 1);
	expect(__LINE__, SHIFT_KEY | SHIFT);
	console_key_swaps_set(KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'C' | SHIFT);

	begin("change: the lock stays", 0);
	key(form, KEY_CAPSLOCK, "capslock", 1);
	expect(__LINE__, CAPS_KEY);
	key(form, KEY_CAPSLOCK, "capslock", 0);
	expect(__LINE__, CAPS_KEY | UP);
	console_key_swaps_set(KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'C');

	begin("change: the same value keeps the held Ctrl", KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_CAPSLOCK, "capslock", 1);
	expect(__LINE__, CTRL_KEY | CTRL);
	console_key_swaps_set(KERN_CONSOLE_SWAP_CTRL_CAPS);
	key(form, KEY_C, "c", 1);
	expect(__LINE__, 'c' | CTRL);

	begin("change: Alt held while turned on", 0);
	key(form, KEY_LEFTALT, "leftalt", 1);
	expect(__LINE__, ALT_KEY | ALT);
	console_key_swaps_set(KERN_CONSOLE_SWAP_ALT_SUPER);
	key(form, KEY_F2, "f2", 1);
	expect(__LINE__, F2_KEY);
}

/* A key held when a device is read again is taken under its swapped role. */
static void
test_resync(
	void)
{
	begin("resync: Caps Lock held is Ctrl", KERN_CONSOLE_SWAP_CTRL_CAPS);
	publish(INPUT_REPORT_RESYNC_BEGIN, KEY_RESERVED, NULL, 0);
	publish(INPUT_REPORT_SNAPSHOT, KEY_CAPSLOCK, "capslock", 1);
	publish(INPUT_REPORT_RESYNC_END, KEY_RESERVED, NULL, 0);
	key(BY_SYMBOL, KEY_C, "c", 1);
	expect(__LINE__, 'c' | CTRL);
}

/* Runs the cases with events named by code and by symbol. */
int
main(
	void)
{
	static const enum event_form forms[] = { BY_CODE, BY_SYMBOL };
	unsigned index;

	for (index = 0; index < 2; index++) {
		test_off(forms[index]);
		test_ctrl_caps(forms[index]);
		test_alt_super(forms[index]);
		test_change(forms[index]);
	}
	test_resync();

	if (failures != 0) {
		printf("console-key-swaps-host-test: FAIL (%d of %d)\n", failures, checks);
		return 1;
	}
	printf("console-key-swaps-host-test: ok (%d checks)\n", checks);
	return 0;
}
