/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of hid.touch-log=1: a touch pad of two fingers reports
 * touches, and the kernel's log tells what became of each finger.
 */

#include <drivers/generic/hid-input.h>
#include <drivers/kapi/input-device.h>
#include <uapi/input.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One report of the pad: its ID, two fingers of five bytes, the Scan Time and the Contact Count. */
#define REPORT_SIZE	14U

/* The bits of a finger's first byte. */
#define CONFIDENT	0x01U
#define TIP		0x02U

/* The lines of the log kept for the checks, and the longest one. */
#define LINE_COUNT	4096U
#define LINE_SIZE	160U

/* A Finger collection: Confidence, Tip Switch, a Contact Identifier of three bits, X 0..1340 and Y 0..764. */
#define FINGER_DESCRIPTOR \
	0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x15, 0x00, 0x25, 0x01, 0x09, 0x47, 0x09, 0x42, 0x95, 0x02, \
	0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x25, 0x05, 0x09, 0x51, 0x81, 0x02, 0x75, 0x01, \
	0x95, 0x03, 0x81, 0x03, 0x05, 0x01, 0x15, 0x00, 0x26, 0x3c, 0x05, 0x75, 0x10, 0x55, 0x0e, 0x65, \
	0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0x5d, 0x04, 0x95, 0x01, 0x81, 0x02, 0x46, 0x7d, 0x02, 0x26, \
	0xfc, 0x02, 0x09, 0x31, 0x81, 0x02, 0xc0

/* A Precision Touchpad's input report: two fingers, the Scan Time and the Contact Count. */
static const uint8_t pad_descriptor[] = {
	0x05, 0x0d, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x03,
	FINGER_DESCRIPTOR,
	FINGER_DESCRIPTOR,
	0x05, 0x0d, 0x55, 0x0c, 0x66, 0x01, 0x10, 0x47, 0xff, 0xff, 0x00, 0x00, 0x27, 0xff, 0xff, 0x00,
	0x00, 0x75, 0x10, 0x95, 0x01, 0x09, 0x56, 0x81, 0x02, 0x09, 0x54, 0x25, 0x7f, 0x95, 0x01, 0x75,
	0x08, 0x81, 0x02, 0xc0
};

/* The boot parameters the fake loader handed over; NULL for none. */
static const char *boot_line;

/* The log's lines that start with "hid-touch: ", in order. */
static char lines[LINE_COUNT][LINE_SIZE];
static unsigned line_count;

/* The fingers the input layer was told of (its keys' events; a palm has none), and the failures so far. */
static unsigned event_count;
static unsigned failures;

/* The input layer's device the test hands out. */
static int fake_device;

void *kern_malloc(size_t size);
void *kern_calloc(size_t count, size_t size);
void kern_free(void *pointer);
void *kern_memcpy(void *destination, const void *source, size_t count);
void *kern_memset(void *destination, int value, size_t count);
size_t kern_strnlen(const char *text, size_t maximum);
int kern_snprintf(char *buffer, size_t capacity, const char *format, ...);
void kern_logf(const char *format, ...);
void kern_logf_debug(int log_class, const char *format, ...);
void *kern_boot_handoff(const char *name);
int kern_boot_parameters_token_present(const char *text, const char *token);

static struct hid_input *pad_create(const char *line);
static void pad_report(struct hid_input *pad, uint64_t milliseconds, unsigned count, unsigned first, unsigned y_first, unsigned second, unsigned y_second);
static void expect_line(unsigned index, const char *text);
static void expect_count(unsigned wanted, const char *what);
static void test_quiet(void);
static void test_palm_then_finger(void);
static void test_empty_and_uncounted(void);
static void test_limit(void);

/* Runs the checks. */
int
main(
	void)
{
	/* Each part with a pad of its own. */
	test_quiet();
	test_palm_then_finger();
	test_empty_and_uncounted();
	test_limit();

	/* Tells the outcome. */
	if (failures != 0U) {
		printf("hid-touch-log: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every line was as expected. */
	printf("hid-touch-log: ok\n");
	return 0;
}

/* Without the parameter no line is written, whatever the fingers do. */
static void
test_quiet(
	void)
{
	struct hid_input *pad;

	/* A finger that is not confident, then one that is, with other parameters in the line. */
	pad = pad_create("kmsg=quiet hid.touch-log=0");
	pad_report(pad, 1000U, 1U, TIP, 20U, 0U, 0U);
	pad_report(pad, 1007U, 1U, TIP | CONFIDENT, 44U, 0U, 0U);
	expect_count(0U, "no line without the parameter");
	if (event_count == 0U) {
		printf("FAIL: the confident finger reached the input layer\n");
		failures++;
	}

	/* The pad goes. */
	drv_hid_input_unpublish(pad);
	drv_hid_input_destroy(pad);
}

/* Two resting fingers that the pad does not trust, which it trusts once they move, and their lift. */
static void
test_palm_then_finger(
	void)
{
	struct hid_input *pad;
	uint64_t now;

	/* Rests for 700 ms at the top edge, a report every 7 ms. */
	pad = pad_create("root=x hid.touch-log=1");
	for (now = 1000U; now < 1700U; now += 7U)
		pad_report(pad, now, 2U, TIP, 20U, TIP, 22U);

	/* No finger reached the programs, and each finger left a line when it came and every 200 ms. */
	if (event_count != 0U) {
		printf("FAIL: a finger the pad does not trust reached the input layer\n");
		failures++;
	}
	expect_count(8U, "two lines at first and two every 200 ms");
	expect_line(0U, "hid-touch: 1000 ms finger 0 dropped:not-confident tip=1 confidence=0 x=500 y=20 count=2\n");
	expect_line(1U, "hid-touch: 1000 ms finger 1 dropped:not-confident tip=1 confidence=0 x=700 y=22 count=2\n");
	expect_line(2U, "hid-touch: 1203 ms finger 0 dropped:not-confident tip=1 confidence=0 x=500 y=20 count=2\n");

	/* The pad trusts them; their motion writes nothing more. */
	line_count = 0U;
	for (now = 1700U; now < 2400U; now += 7U)
		pad_report(pad, now, 2U, TIP | CONFIDENT, 44U + (unsigned)(now - 1700U) / 7U, TIP | CONFIDENT, 46U);
	expect_count(2U, "one line for each finger taken");
	expect_line(0U, "hid-touch: 1700 ms finger 0 taken tip=1 confidence=1 x=500 y=44 count=2\n");

	/* They lift. */
	line_count = 0U;
	pad_report(pad, 2400U, 2U, CONFIDENT, 143U, CONFIDENT, 46U);
	expect_count(2U, "one line for each lift");
	expect_line(1U, "hid-touch: 2400 ms finger 1 dropped:no-tip tip=0 confidence=1 x=700 y=46 count=2\n");

	/* The same finger again after a pause is a new one. */
	line_count = 0U;
	pad_report(pad, 3000U, 1U, CONFIDENT, 143U, 0U, 0U);
	expect_count(1U, "a finger that was away has news");

	/* The pad goes. */
	drv_hid_input_unpublish(pad);
	drv_hid_input_destroy(pad);
}

/* Reports that count no finger, and a finger past the count that claims to touch. */
static void
test_empty_and_uncounted(
	void)
{
	struct hid_input *pad;
	uint64_t now;

	/* Empty reports for 300 ms. */
	pad = pad_create("hid.touch-log=1");
	for (now = 5000U; now < 5300U; now += 10U)
		pad_report(pad, now, 0U, 0U, 0U, 0U, 0U);
	expect_count(2U, "an empty report at first and one after 200 ms");
	expect_line(0U, "hid-touch: 5000 ms no finger counted count=0\n");
	expect_line(1U, "hid-touch: 5200 ms no finger counted count=0\n");

	/* One finger counted, and the second place touching. */
	line_count = 0U;
	pad_report(pad, 6000U, 1U, TIP | CONFIDENT, 100U, TIP | CONFIDENT, 110U);
	expect_count(2U, "the counted finger and the one past the count");
	expect_line(1U, "hid-touch: 6000 ms finger 1 dropped:uncounted tip=1 confidence=1 x=700 y=110 count=1\n");

	/* The pad goes. */
	drv_hid_input_unpublish(pad);
	drv_hid_input_destroy(pad);
}

/* A pad that changes its mind with every report stops at its last line. */
static void
test_limit(
	void)
{
	struct hid_input *pad;
	unsigned turn;
	unsigned flags;

	/* Far more changes than the log takes. */
	pad = pad_create("hid.touch-log=1");
	for (turn = 0U; turn < 2000U; turn++) {
		flags = TIP;
		if (turn % 2U == 0U)
			flags = TIP | CONFIDENT;
		pad_report(pad, 1000U + turn * 7U, 1U, flags, 300U, 0U, 0U);
	}

	/* 1499 lines of the finger, and the one that says so. */
	expect_count(1500U, "the lines stop at 1500");
	expect_line(1499U, "hid-touch: pad0: 1499 lines written; no more are\n");

	/* The pad goes. */
	drv_hid_input_unpublish(pad);
	drv_hid_input_destroy(pad);
}

/* Makes and publishes the pad under a line of boot parameters; the log and the events start empty. */
static struct hid_input *
pad_create(
	const char *line)
{
	struct hid_input_identity identity;
	struct hid_input *pad;
	int error;

	/* The devices the descriptor declares. */
	boot_line = line;
	pad = NULL;
	error = drv_hid_input_prepare(pad_descriptor, sizeof(pad_descriptor), &pad);
	if (error != 0) {
		printf("FAIL: prepare error=%d\n", error);
		exit(1);
	}

	/* The touch device alone, as HID over I2C publishes a pad. */
	memset(&identity, 0, sizeof(identity));
	identity.name = "pad";
	identity.physical_path = "pad0";
	identity.touch_name = "pad";
	identity.touch_physical_path = "pad0";
	identity.flags = HID_INPUT_TOUCH_ONLY;
	error = drv_hid_input_publish(pad, &identity);
	if (error != 0) {
		printf("FAIL: publish error=%d\n", error);
		exit(1);
	}

	/* Succeeded: what follows is the reports'. */
	line_count = 0U;
	event_count = 0U;
	return pad;
}

/* Hands the pad one report: the fingers 0 and 1, at x 500 and 700. */
static void
pad_report(
	struct hid_input *pad,
	uint64_t milliseconds,
	unsigned count,
	unsigned first,
	unsigned y_first,
	unsigned second,
	unsigned y_second)
{
	uint8_t report[REPORT_SIZE];
	unsigned scan;

	/* The report's ID and the first finger. */
	memset(report, 0, sizeof(report));
	report[0] = 3U;
	report[1] = (uint8_t)first;
	report[2] = (uint8_t)(500U & 0xffU);
	report[3] = (uint8_t)(500U >> 8);
	report[4] = (uint8_t)(y_first & 0xffU);
	report[5] = (uint8_t)(y_first >> 8);

	/* The second finger, whose identifier is 1. */
	report[6] = (uint8_t)(second | (1U << 2));
	report[7] = (uint8_t)(700U & 0xffU);
	report[8] = (uint8_t)(700U >> 8);
	report[9] = (uint8_t)(y_second & 0xffU);
	report[10] = (uint8_t)(y_second >> 8);

	/* The Scan Time in 100 us, and the Contact Count. */
	scan = (unsigned)(milliseconds * 10U) & 0xffffU;
	report[11] = (uint8_t)(scan & 0xffU);
	report[12] = (uint8_t)(scan >> 8);
	report[13] = (uint8_t)count;
	drv_hid_input_report(pad, report, sizeof(report), milliseconds);
}

/* Checks one line of the log. */
static void
expect_line(
	unsigned index,
	const char *text)
{
	/* The line must be there, and the same to its last byte. */
	if (index < line_count && strcmp(lines[index], text) == 0)
		return;

	/* Shows both. */
	failures++;
	printf("FAIL: line %u\n  wanted %s", index, text);
	if (index < line_count)
		printf("  found  %s", lines[index]);
}

/* Checks how many lines the log has. */
static void
expect_count(
	unsigned wanted,
	const char *what)
{
	/* As many as wanted. */
	if (line_count == wanted)
		return;

	/* Shows both. */
	failures++;
	printf("FAIL: %s: wanted %u lines, found %u\n", what, wanted, line_count);
}

/* Takes a diagnostic line: the touch log's are kept. */
void
kern_logf_debug(
	int log_class,
	const char *format,
	...)
{
	va_list arguments;
	char line[LINE_SIZE];

	/* The line's text. */
	(void)log_class;
	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);

	/* Keeps the touch log's own. */
	if (strncmp(line, "hid-touch: ", 11U) == 0 && line_count < LINE_COUNT) {
		memcpy(lines[line_count], line, sizeof(line));
		line_count++;
	}
}

/* Shows any other line: the test expects none. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	/* The line as it is. */
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
}

/* Gives the fake loader's line. */
void *
kern_boot_handoff(
	const char *name)
{
	/* Only the command line is handed over. */
	if (strcmp(name, "boot.command-line") != 0)
		return NULL;

	/* Succeeded: the line, or none. */
	return (void *)(uintptr_t)boot_line;
}

/* Tells whether a whole token is in a line. */
int
kern_boot_parameters_token_present(
	const char *text,
	const char *token)
{
	const char *found;
	size_t length;

	/* The token between two spaces or the line's ends. */
	length = strlen(token);
	found = strstr(text, token);
	while (found != NULL) {
		if ((found == text || found[-1] == ' ') &&
		    (found[length] == '\0' || found[length] == ' '))
			return 1;
		found = strstr(found + 1, token);
	}

	/* It is not there. */
	return 0;
}

/* Registers a device with the fake input layer. */
int
drv_input_device_register(
	const struct input_device_info *info,
	struct input_device **result)
{
	/* One device serves every pad. */
	(void)info;
	*result = (struct input_device *)(void *)&fake_device;
	return 0;
}

/* Takes a device away. */
void
drv_input_device_unregister(
	struct input_device *device)
{
	/* Nothing is kept of it. */
	(void)device;
}

/* Gives a device's number. */
unsigned
drv_input_device_number(
	const struct input_device *device)
{
	/* The only one. */
	(void)device;
	return 0U;
}

/* Counts the events that tell of a finger on the pad. */
void
drv_input_device_emit_at(
	struct input_device *device,
	uint16_t type,
	uint16_t code,
	int32_t value,
	uint64_t milliseconds)
{
	/* The test asks only whether any came. */
	(void)device;
	(void)code;
	(void)value;
	(void)milliseconds;
	if (type == EV_KEY)
		event_count++;
}

/* Gives memory as the kernel's allocator does. */
void *
kern_malloc(
	size_t size)
{
	void *memory;

	/* The host's memory. */
	memory = malloc(size);
	return memory;
}

/* Gives zeroed memory. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *memory;

	/* The host's memory. */
	memory = calloc(count, size);
	return memory;
}

/* Gives memory back. */
void
kern_free(
	void *pointer)
{
	/* The host's memory. */
	free(pointer);
}

/* Copies bytes. */
void *
kern_memcpy(
	void *destination,
	const void *source,
	size_t count)
{
	/* The host's copy. */
	memcpy(destination, source, count);
	return destination;
}

/* Fills bytes. */
void *
kern_memset(
	void *destination,
	int value,
	size_t count)
{
	/* The host's fill. */
	memset(destination, value, count);
	return destination;
}

/* Measures a text up to a bound. */
size_t
kern_strnlen(
	const char *text,
	size_t maximum)
{
	size_t length;

	/* The host's measure. */
	length = strnlen(text, maximum);
	return length;
}

/* Formats a text. */
int
kern_snprintf(
	char *buffer,
	size_t capacity,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	/* The host's format. */
	va_start(arguments, format);
	length = vsnprintf(buffer, capacity, format, arguments);
	va_end(arguments);

	/* Succeeded: the length the whole text needs. */
	return length;
}
