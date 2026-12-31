/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The brightness keys of a display adapter's outputs (ACPI 6.5 appendix B).
 *
 * A laptop's firmware reports the panel's brightness keys as notifications
 * to an output device of the display adapter: 0x86 raises the brightness and
 * 0x87 lowers it.  This driver takes the notifications of every output -- a
 * device with its own _ADR under a device with _DOD or _DOS -- and publishes
 * one input device that presses KEY_BRIGHTNESSUP or KEY_BRIGHTNESSDOWN for
 * them; the desktop moves the light.  The other notifications of an output
 * (switching the output, cycling or zeroing the brightness, turning the
 * screen off) have no receiver and are only logged.  _DOS and _BCM are not
 * called: the notifications come without them, and the light itself is
 * /dev/backlight's.
 */

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/input-device.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/input-capability.h>
#include <uapi/errno.h>
#include <uapi/input.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The notifications of an output device that are a brightness key (ACPI 6.5 appendix B). */
#define VIDEO_NOTIFY_BRIGHTNESS_UP	0x86U
#define VIDEO_NOTIFY_BRIGHTNESS_DOWN	0x87U

/* The evdev codes of the two keys, which uapi/input.h does not name. */
#define VIDEO_KEY_BRIGHTNESSDOWN	224U
#define VIDEO_KEY_BRIGHTNESSUP		225U

/* The most outputs whose notifications are taken. */
#define VIDEO_OUTPUT_MAX		32U

/* What the one input device of the keys can report. */
static const struct input_capability video_capabilities[] = {
	{ EV_SYN, SYN_REPORT },
	{ EV_KEY, VIDEO_KEY_BRIGHTNESSDOWN },
	{ EV_KEY, VIDEO_KEY_BRIGHTNESSUP }
};

/*
 * The one input device that presses the keys, shared by every output.
 *
 * It is NULL until the first output is found and is set by the attachment
 * before any output's handler is installed, so the handler reads it without
 * a lock.  It lives as long as the system.
 */
static struct input_device *video_input;

/* How many outputs have their notifications taken; only the attachment at boot changes it. */
static unsigned video_output_count;

/* Set once an output beyond VIDEO_OUTPUT_MAX was logged, so that it is said once. */
static bool video_overflow_told;

static int video_visitor(struct drv_acpi_node *node, unsigned depth, void *argument);
static int video_is_output(struct drv_acpi_node *node);
static int video_input_register(void);
static void video_notify(struct drv_acpi_node *node, uint32_t value, void *argument);
static void video_tap_key(uint16_t code);

/*
 * Attaches to the outputs of the display adapters for their brightness keys.
 *
 * Returns 0, ENODEV when the namespace has no output, or the error of the
 * input device or of a handler.
 */
int
drv_acpi_video_attach(void)
{
	int walked;

	/* Visits every device; a negative report is the error that stopped the walk. */
	walked = drv_acpi_walk(NULL, video_visitor, NULL);
	if (walked < 0) {
		/* An input device without a single handler would never press a key. */
		if (video_output_count == 0U && video_input != NULL) {
			drv_input_device_unregister(video_input);
			video_input = NULL;
		}

		return -walked;
	}

	/* A machine without a display adapter's outputs has nothing to attach. */
	if (video_output_count == 0U)
		return ENODEV;

	/* Succeeded: the outputs' brightness notifications press the keys. */
	kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi-video: %u display outputs give the brightness keys\n", video_output_count);
	return 0;
}

/* Takes one node's notifications when it is a display output; a negative report is an error that ends the walk. */
static int
video_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	enum drv_acpi_type type;
	int output;
	int error;

	(void)depth;
	(void)argument;

	/* Only a device stands for an output. */
	type = drv_acpi_node_type(node);
	if (type != DRV_ACPI_TYPE_DEVICE)
		return 0;

	/* Goes on into the children of a device that is no output. */
	output = video_is_output(node);
	if (!output)
		return 0;

	/* Leaves an output beyond the most taken alone, and says so once. */
	if (video_output_count >= VIDEO_OUTPUT_MAX) {
		if (!video_overflow_told) {
			video_overflow_told = true;
			kern_logf("acpi: more than %u display outputs; the brightness keys of the rest are not taken\n", VIDEO_OUTPUT_MAX);
		}

		return 0;
	}

	/* Publishes the input device before the first handler can press its keys. */
	if (video_input == NULL) {
		error = video_input_register();
		if (error != 0)
			return -error;
	}

	/* Takes the output's notifications. */
	error = drv_acpi_notify_install(node, video_notify, NULL);
	if (error != 0)
		return -error;

	/* Succeeded: the output is counted and the walk goes on. */
	video_output_count++;
	return 0;
}

/* Tells whether a device is a display output: its own _ADR, under an adapter with _DOD or _DOS. */
static int
video_is_output(
	struct drv_acpi_node *node)
{
	struct drv_acpi_node *found;
	int error;

	/* An output carries an address of its own, not one found toward the root. */
	error = drv_acpi_lookup(node, "_ADR", &found);
	if (error != 0)
		return 0;

	/* Its parent is a display adapter when it enumerates its outputs. */
	error = drv_acpi_lookup(node, "^_DOD", &found);
	if (error == 0)
		return 1;

	/* Or when it takes the policy of the output switching. */
	error = drv_acpi_lookup(node, "^_DOS", &found);
	if (error == 0)
		return 1;

	/* A device with an address under anything else is no output. */
	return 0;
}

/* Registers the one input device of the brightness keys. */
static int
video_input_register(void)
{
	struct input_device_info info;
	int error;

	/* Describes a keyboard of the two keys, each pressed and released at once. */
	kern_memset(&info, 0, sizeof(info));
	info.name = "ACPI Video Keys";
	info.physical_path = "acpi/video";
	info.id.bustype = BUS_HOST;
	info.capabilities = video_capabilities;
	info.capability_count = sizeof(video_capabilities) / sizeof(video_capabilities[0]);
	info.flags = INPUT_DEVICE_KEY_MOMENTARY;

	/* Publishes it. */
	error = drv_input_device_register(&info, &video_input);
	if (error != 0)
		return error;

	/* Succeeded: video_input takes the keys. */
	return 0;
}

/* Presses the brightness key an output's notification stands for; it runs in the interpreter and evaluates nothing. */
static void
video_notify(
	struct drv_acpi_node *node,
	uint32_t value,
	void *argument)
{
	(void)node;
	(void)argument;

	/* The firmware repeats a notification while the key is held. */
	switch (value) {
	case VIDEO_NOTIFY_BRIGHTNESS_UP:
		video_tap_key(VIDEO_KEY_BRIGHTNESSUP);
		break;
	case VIDEO_NOTIFY_BRIGHTNESS_DOWN:
		video_tap_key(VIDEO_KEY_BRIGHTNESSDOWN);
		break;
	default:
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "acpi-video: notify 0x%x not used\n", (unsigned)value);
		break;
	}
}

/* Presses and releases one key, each in a report of its own. */
static void
video_tap_key(
	uint16_t code)
{
	drv_input_device_emit(video_input, EV_KEY, code, 1);
	drv_input_device_emit(video_input, EV_SYN, SYN_REPORT, 0);
	drv_input_device_emit(video_input, EV_KEY, code, 0);
	drv_input_device_emit(video_input, EV_SYN, SYN_REPORT, 0);
}
