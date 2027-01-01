/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the tables that name the boot parameters, the options of the
 * boot loader's menu and the classes of the kernel log.
 *
 * include/kern/boot-parameters.def and include/kern/klog-classes.def are
 * included here with this file's own rows and compared with lists written out
 * by hand from the specification of the parameters.  src/kern/boot.c and
 * src/kern/panic.c are linked as they are built, with --gc-sections, so that
 * every option of the menu can be handed to the parser the kernel runs.
 *
 * tests/boot-parameter-table-host-test.sh builds and runs this test.  The last
 * line is "boot-parameter-table-host-test: PASS" or
 * "boot-parameter-table-host-test: FAIL".
 */

#include <kern/boot.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How the menu offers an option. */
enum menu_kind {
	MENU_BUILTIN,
	MENU_NAMED
};

/* One row of the parameter table: a parameter and its name. */
struct parameter_row {
	enum kern_boot_parameter_key key;
	const char *name;
};

/* One option of the menu: the value it sets, and how it is offered. */
struct option_row {
	enum kern_boot_parameter_key key;
	const char *value;
	enum menu_kind kind;
	const char *text;
};

/* One name of kmsg.debug=, and whether the menu offers it. */
struct class_row {
	const char *name;
	int menu;
};

/* The parameter names the kernel knows, in the order of their constants. */
static const char *const expected_names[] = {
	"boot0", "boot1", "boot2", "boot3",
	"rootpart", "overlay-root", "overlay-data",
	"swap0", "swap1", "swap2", "swap3",
	"init", "kmsg", "kmsg.debug", "login", "display", "display.mode",
	"i915.start", "i915.debug", "i915.gen9",
	"xe.start", "xe.debug", "xe.native", "xe.mtl",
	"dc8200.zerocopy", "mac0", "cpuperf", "cpuperf.hwp",
	"watchdog", "watchdog.stop",
	"panic.action", "panic.wait", "panic.test",
	"file.limit", "logo", "uefi-runtime", "cpus", "amd64.nmi-test", "vf2.fb"
};

/* The rows of the parameter table, as the definition file has them. */
static const struct parameter_row parameter_rows[] = {
#define KERN_BOOT_PARAMETER(key, name) { KERN_BOOT_PARAMETER_##key, name },
#include <kern/boot-parameters.def>
};

/* The options of the menu, as the definition file has them. */
static const struct option_row option_rows[] = {
#define KERN_BOOT_OPTION(key, value, kind, text) { KERN_BOOT_PARAMETER_##key, value, MENU_##kind, text },
#include <kern/boot-parameters.def>
};

/* The options the menu has to offer: key, value and kind, in order. */
static const struct option_row expected_options[] = {
	{ KERN_BOOT_PARAMETER_KMSG, "console", MENU_BUILTIN, NULL },
	{ KERN_BOOT_PARAMETER_LOGIN, "console", MENU_BUILTIN, NULL },
	{ KERN_BOOT_PARAMETER_PANIC_ACTION, "halt", MENU_BUILTIN, NULL },
	{ KERN_BOOT_PARAMETER_KMSG_DEBUG, "", MENU_BUILTIN, NULL },
	{ KERN_BOOT_PARAMETER_I915_START, "manual", MENU_NAMED, NULL },
	{ KERN_BOOT_PARAMETER_CPUPERF, "off", MENU_NAMED, NULL }
};

/* The names of kmsg.debug=, as the definition file has them. */
static const struct class_row class_rows[] = {
#define KERN_LOG_CLASS_ROW(key, name, menu) { name, menu },
#define KERN_LOG_CLASS_GROUP(name, bits, menu) { name, menu },
#include <kern/klog-classes.def>
};

/* The names kmsg.debug= has to know, in order. */
static const char *const expected_classes[] = {
	"i915", "xe", "nvrtx", "amdrdna", "videocore", "powervr", "mali", "ghci", "venus",
	"boot", "hal", "ucsi", "platform", "storage", "usb", "net", "input", "acpi", "audio", "power", "gpu", "all", "off"
};

/* The names the menu has to offer for kmsg.debug=, in order. */
static const char *const expected_menu_classes[] = {
	"i915", "xe", "nvrtx", "amdrdna", "ghci", "venus", "storage", "usb", "net", "input", "acpi", "gpu", "all"
};

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

static void expect(int condition, const char *what);
static void test_parameter_table(void);
static void test_menu_options(void);
static void test_option_parses(const struct option_row *option);
static void test_log_classes(void);

int
main(void)
{
	test_parameter_table();
	test_menu_options();
	test_log_classes();
	printf("%d checks, %d failed\n", checks, failures);
	printf("boot-parameter-table-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* Counts one check and reports it when it fails. */
static void
expect(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

/* The table: as many rows as constants, in their order, with their names. */
static void
test_parameter_table(void)
{
	size_t expected_count;
	size_t row_count;
	size_t index;
	char what[200];

	/* One row for each name, and one constant for each row. */
	expected_count = sizeof(expected_names) / sizeof(expected_names[0]);
	row_count = sizeof(parameter_rows) / sizeof(parameter_rows[0]);
	expect(row_count == expected_count, "the table has one row for each name");
	expect((size_t)KERN_BOOT_PARAMETER_COUNT == expected_count, "the constants count the names");

	/* Row by row, the constant is the row's number and the name is the listed one. */
	for (index = 0; index < row_count && index < expected_count; index++) {
		snprintf(what, sizeof(what), "row %zu is %s", index, expected_names[index]);
		expect((size_t)parameter_rows[index].key == index, what);
		expect(strcmp(parameter_rows[index].name, expected_names[index]) == 0, what);
	}
}

/* The menu: the listed options, each of which the parser takes. */
static void
test_menu_options(void)
{
	size_t expected_count;
	size_t option_count;
	size_t index;
	char what[200];

	expected_count = sizeof(expected_options) / sizeof(expected_options[0]);
	option_count = sizeof(option_rows) / sizeof(option_rows[0]);
	expect(option_count == expected_count, "the menu has the listed options");

	/* Checks each option against the list, then hands it to the parser. */
	for (index = 0; index < option_count && index < expected_count; index++) {
		snprintf(what, sizeof(what), "option %zu", index);
		expect(option_rows[index].key == expected_options[index].key, what);
		expect(strcmp(option_rows[index].value, expected_options[index].value) == 0, what);
		expect(option_rows[index].kind == expected_options[index].kind, what);
		expect(option_rows[index].text[0] != '\0', what);
		test_option_parses(&option_rows[index]);
	}
}

/*
 * Writes an option as name=value and expects the parser to keep that value.
 * The value of kmsg.debug= is chosen from the classes, so its row has none.
 */
static void
test_option_parses(
	const struct option_row *option)
{
	static struct kern_boot_parameters parameters;
	const char *value;
	const char *got;
	char line[200];
	char what[300];
	int error;

	value = option->value;
	if (option->key == KERN_BOOT_PARAMETER_KMSG_DEBUG)
		value = "i915";

	/* Parses the line the option would add. */
	snprintf(line, sizeof(line), "%s=%s", parameter_rows[option->key].name, value);
	error = kern_boot_parameters_parse(&parameters, line, strlen(line) + 1U);
	snprintf(what, sizeof(what), "\"%s\" is accepted (got %d)", line, error);
	expect(error == 0, what);

	/* The value the kernel reads back is the option's. */
	got = kern_boot_parameters_value(&parameters, option->key);
	snprintf(what, sizeof(what), "\"%s\" keeps its value", line);
	expect(got != NULL && strcmp(got, value) == 0, what);
}

/* The classes: every name of kmsg.debug= in order, and the menu's marks. */
static void
test_log_classes(void)
{
	size_t expected_count;
	size_t expected_menu_count;
	size_t row_count;
	size_t menu_count;
	size_t index;
	char what[200];

	expected_count = sizeof(expected_classes) / sizeof(expected_classes[0]);
	expected_menu_count = sizeof(expected_menu_classes) / sizeof(expected_menu_classes[0]);
	row_count = sizeof(class_rows) / sizeof(class_rows[0]);
	expect(row_count == expected_count, "the classes have the listed names");

	/* Checks each name, and collects the ones the menu offers. */
	menu_count = 0;
	for (index = 0; index < row_count && index < expected_count; index++) {
		snprintf(what, sizeof(what), "class name %zu is %s", index, expected_classes[index]);
		expect(strcmp(class_rows[index].name, expected_classes[index]) == 0, what);
		if (class_rows[index].menu == 0)
			continue;

		snprintf(what, sizeof(what), "menu class %zu is %s", menu_count, class_rows[index].name);
		expect(menu_count < expected_menu_count &&
		    strcmp(class_rows[index].name, expected_menu_classes[menu_count]) == 0, what);
		menu_count++;
	}

	expect(menu_count == expected_menu_count, "the menu offers the listed classes");
}
