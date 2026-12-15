/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the boot keys' rewrite of a boot parameter record
 * (bootloader/common/boot-override.c, linked as it is built).  Ctrl replaces
 * kmsg=, drops logo= and adds panic.action=halt (before kmsg=) unless the
 * record has a panic.action= of its own; Shift replaces login=.  The expected records are
 * written out by hand from those rules, not taken from what the code answers.
 *
 * tests/boot-override-host-test.sh builds and runs it.  The last line is
 * "PASS" or "FAIL".
 */

#include "../bootloader/common/boot-override.h"

#include <stdio.h>
#include <string.h>

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

static void expect(int condition, const char *what);
static void expect_rewrite(const char *what, const char *before, unsigned keys, const char *after);
static void test_ctrl(void);
static void test_panic_action_kept(void);
static void test_other_keys(void);
static void test_limit(void);
static void test_idempotent(void);

int
main(void)
{
	test_ctrl();
	test_panic_action_kept();
	test_other_keys();
	test_limit();
	test_idempotent();
	printf("%d checks, %d failed\n", checks, failures);
	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports a failure. */
static void
expect(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Rewrites a record made from before and compares its text, length and tail. */
static void
expect_rewrite(const char *what, const char *before, unsigned keys, const char *after)
{
	struct kern_boot_parameter_record record;
	size_t index;
	int status;

	memset(&record, 0xa5, sizeof(record));
	memset(record.text, 0, sizeof(record.text));
	strcpy(record.text, before);
	record.length = (uint16_t)strlen(before);
	status = zbl_boot_override_apply(&record, keys);
	expect(status == 0, what);
	if (strcmp(record.text, after) != 0) {
		printf("  %s: got \"%s\" wanted \"%s\"\n", what, record.text, after);
		expect(0, what);
	}
	expect(record.length == strlen(after), what);
	for (index = strlen(after); index < sizeof(record.text); index++) {
		if (record.text[index] != '\0') {
			expect(0, "no stale text behind the terminator");
			return;
		}
	}
}

/* Ctrl alone: kmsg= and logo= go, kmsg=console and panic.action=halt come. */
static void
test_ctrl(void)
{
	expect_rewrite("Ctrl on an empty record", "", ZBL_BOOT_OVERRIDE_KMSG,
	    "panic.action=halt kmsg=console");
	expect_rewrite("Ctrl on a record of other names",
	    "rootpart=PARTLABEL=root login=graphical", ZBL_BOOT_OVERRIDE_KMSG,
	    "rootpart=PARTLABEL=root login=graphical panic.action=halt kmsg=console");
	expect_rewrite("Ctrl replaces kmsg= and drops logo=",
	    "kmsg=quiet logo=on swap=a", ZBL_BOOT_OVERRIDE_KMSG,
	    "swap=a panic.action=halt kmsg=console");
	expect_rewrite("Ctrl with panic.wait= only",
	    "panic.wait=3", ZBL_BOOT_OVERRIDE_KMSG,
	    "panic.wait=3 panic.action=halt kmsg=console");
	expect_rewrite("a value that looks like the name does not count",
	    "rootpart=PARTLABEL=panic.action=reboot", ZBL_BOOT_OVERRIDE_KMSG,
	    "rootpart=PARTLABEL=panic.action=reboot panic.action=halt kmsg=console");
	expect_rewrite("a longer name does not count",
	    "panic.actions=x", ZBL_BOOT_OVERRIDE_KMSG,
	    "panic.actions=x panic.action=halt kmsg=console");
}

/* A panic.action= of the record is kept, with either value, and not doubled. */
static void
test_panic_action_kept(void)
{
	expect_rewrite("Ctrl keeps panic.action=reboot",
	    "panic.action=reboot kmsg=quiet", ZBL_BOOT_OVERRIDE_KMSG,
	    "panic.action=reboot kmsg=console");
	expect_rewrite("Ctrl keeps panic.action=halt",
	    "a=b panic.action=halt", ZBL_BOOT_OVERRIDE_KMSG,
	    "a=b panic.action=halt kmsg=console");
}

/* Shift and no key do not touch panic.action=; Alt is not a rewrite. */
static void
test_other_keys(void)
{
	expect_rewrite("Shift alone", "login=graphical a=b", ZBL_BOOT_OVERRIDE_LOGIN,
	    "a=b login=console");
	expect_rewrite("no key", "kmsg=quiet logo=on", 0U, "kmsg=quiet logo=on");
	expect_rewrite("Alt alone", "kmsg=quiet", ZBL_BOOT_OVERRIDE_ALT, "kmsg=quiet");
	expect_rewrite("Ctrl and Shift", "login=graphical logo=on", ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_LOGIN,
	    "panic.action=halt kmsg=console login=console");
	expect_rewrite("Ctrl and Alt", "x=y", ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_ALT,
	    "x=y panic.action=halt kmsg=console");
}

/* A token that would pass 3071 bytes is left out; the earlier one stays. */
static void
test_limit(void)
{
	struct kern_boot_parameter_record record;
	size_t length;
	int status;

	/* Room for " panic.action=halt" (18 bytes) but then not for " kmsg=console". */
	memset(&record, 0, sizeof(record));
	length = 3071U - 18U;
	memset(record.text, 'a', length);
	record.text[0] = 'x';
	record.text[1] = '=';
	record.length = (uint16_t)length;
	status = zbl_boot_override_apply(&record, ZBL_BOOT_OVERRIDE_KMSG);
	expect(status == 0, "limit: status");
	expect(record.length == 3071U, "limit: panic.action=halt fits, kmsg=console does not");
	expect(strcmp(record.text + length, " panic.action=halt") == 0, "limit: the text");
}

/* The same keys applied twice give the same record. */
static void
test_idempotent(void)
{
	expect_rewrite("Ctrl twice",
	    "swap=a panic.action=halt kmsg=console", ZBL_BOOT_OVERRIDE_KMSG,
	    "swap=a panic.action=halt kmsg=console");
}
