/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel HID 5-button array driver (INT33D5 / INTC1051 / INTC1054 / INTC1070 /
 * INTC1076 / INTC1077 / INTC1078) for 2-in-1 tablet volume/home buttons.
 */

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/input-device.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/input-capability.h>
#include <uapi/errno.h>
#include <uapi/input.h>

#include <stddef.h>
#include <stdint.h>

#define INTEL_HID_STA_PRESENT		0x01U

#define INTEL_HID_NOTIFY_HID_EVENT	0xC0U
#define INTEL_HID_NOTIFY_VOL_UP_PRESS	0xC4U
#define INTEL_HID_NOTIFY_VOL_UP_RELEASE	0xC5U
#define INTEL_HID_NOTIFY_VOL_DN_PRESS	0xC6U
#define INTEL_HID_NOTIFY_VOL_DN_RELEASE	0xC7U
#define INTEL_HID_NOTIFY_HOME_PRESS	0xC8U
#define INTEL_HID_NOTIFY_HOME_RELEASE	0xC9U

static const char *const intel_hid_ids[] = {
	"INT33D5",
	"INTC1051",
	"INTC1054",
	"INTC1070",
	"INTC1076",
	"INTC1077",
	"INTC1078"
};

static const struct input_capability intel_hid_capabilities[] = {
	{ EV_SYN, SYN_REPORT },
	{ EV_KEY, KEY_VOLUMEUP },
	{ EV_KEY, KEY_VOLUMEDOWN },
	{ EV_KEY, KEY_LEFTMETA }
};

static struct input_device *intel_hid_input;
static struct drv_acpi_node *intel_hid_node;

static int
intel_hid_matches(
	struct drv_acpi_node *node)
{
	struct drv_acpi_object *hid;
	const char *text;
	size_t length;
	size_t i;
	int matched;
	int error;

	hid = NULL;
	error = drv_acpi_evaluate(node, "_HID", NULL, 0U, &hid);
	if (error != 0 || hid == NULL)
		return 0;

	matched = 0;
	if (drv_acpi_object_type(hid) == DRV_ACPI_TYPE_STRING) {
		text = drv_acpi_object_string(hid, &length);
		if (text != NULL) {
			for (i = 0U; i < sizeof(intel_hid_ids) / sizeof(intel_hid_ids[0]); i++) {
				if (kern_strcmp(text, intel_hid_ids[i]) == 0) {
					matched = 1;
					break;
				}
			}
		}
	}

	drv_acpi_object_release(hid);
	return matched;
}

static void
intel_hid_emit_key(
	uint16_t code,
	int32_t value)
{
	if (intel_hid_input == NULL)
		return;
	drv_input_device_emit(intel_hid_input, EV_KEY, code, value);
	drv_input_device_emit(intel_hid_input, EV_SYN, SYN_REPORT, 0);
}

static void
intel_hid_notify(
	struct drv_acpi_node *node,
	uint32_t value,
	void *argument)
{
	(void)node;
	(void)argument;

	switch (value) {
	case INTEL_HID_NOTIFY_VOL_UP_PRESS:
		intel_hid_emit_key(KEY_VOLUMEUP, 1);
		break;
	case INTEL_HID_NOTIFY_VOL_UP_RELEASE:
		intel_hid_emit_key(KEY_VOLUMEUP, 0);
		break;
	case INTEL_HID_NOTIFY_VOL_DN_PRESS:
		intel_hid_emit_key(KEY_VOLUMEDOWN, 1);
		break;
	case INTEL_HID_NOTIFY_VOL_DN_RELEASE:
		intel_hid_emit_key(KEY_VOLUMEDOWN, 0);
		break;
	case INTEL_HID_NOTIFY_HOME_PRESS:
		intel_hid_emit_key(KEY_LEFTMETA, 1);
		break;
	case INTEL_HID_NOTIFY_HOME_RELEASE:
		intel_hid_emit_key(KEY_LEFTMETA, 0);
		break;
	case INTEL_HID_NOTIFY_HID_EVENT:
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: notify 0xC0\n");
		break;
	default:
		break;
	}
}

static void
intel_hid_enable_buttons(
	struct drv_acpi_node *node)
{
	/* UUID eeec56b3-4442-408f-a792-4edd4d758054 in ACPI little-endian GUID order. */
	static const uint8_t dsm_uuid[16] = {
		0xb3, 0x56, 0xec, 0xee, 0x42, 0x44, 0x8f, 0x40,
		0xa7, 0x92, 0x4e, 0xdd, 0x4d, 0x75, 0x80, 0x54
	};
	struct drv_acpi_object *arg;
	struct drv_acpi_object *res;
	struct drv_acpi_object *dsm_args[4];
	struct drv_acpi_object *pkg;
	int error;

	arg = drv_acpi_object_integer_new(1ULL);
	if (arg != NULL) {
		res = NULL;
		error = drv_acpi_evaluate(node, "BTNE", &arg, 1U, &res);
		drv_acpi_object_release(arg);
		if (res != NULL)
			drv_acpi_object_release(res);
		if (error == 0)
			return;
	}

	/* Fallback: _DSM(uuid, rev=1, func=3 (BTNE), [1]). */
	dsm_args[0] = drv_acpi_object_buffer_new(dsm_uuid, sizeof(dsm_uuid));
	dsm_args[1] = drv_acpi_object_integer_new(1ULL);
	dsm_args[2] = drv_acpi_object_integer_new(3ULL);
	pkg = drv_acpi_object_package_new(1U);
	arg = drv_acpi_object_integer_new(1ULL);
	if (pkg != NULL && arg != NULL) {
		(void)drv_acpi_object_package_set(pkg, 0U, arg);
		arg = NULL;
	}
	dsm_args[3] = pkg;

	if (dsm_args[0] != NULL && dsm_args[1] != NULL && dsm_args[2] != NULL && dsm_args[3] != NULL) {
		res = NULL;
		(void)drv_acpi_evaluate(node, "_DSM", dsm_args, 4U, &res);
		if (res != NULL)
			drv_acpi_object_release(res);
	}

	for (unsigned i = 0U; i < 4U; i++) {
		if (dsm_args[i] != NULL)
			drv_acpi_object_release(dsm_args[i]);
	}
	if (arg != NULL)
		drv_acpi_object_release(arg);
}

/* Attaches to the first button device found; a negative report is an error that ends the walk. */
static int
intel_hid_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct input_device_info info;
	char path[64];
	uint64_t sta;
	uint64_t hebc;
	int error;

	(void)depth;
	(void)argument;

	if (intel_hid_node != NULL)
		return 0;

	if (!intel_hid_matches(node))
		return 0;

	sta = INTEL_HID_STA_PRESENT;
	(void)drv_acpi_evaluate_integer(node, "_STA", &sta);
	if ((sta & INTEL_HID_STA_PRESENT) == 0U)
		return 0;

	kern_memset(&info, 0, sizeof(info));
	info.name = "Intel HID events";
	info.physical_path = "acpi/intel-hid";
	info.id.bustype = BUS_HOST;
	info.capabilities = intel_hid_capabilities;
	info.capability_count = sizeof(intel_hid_capabilities) / sizeof(intel_hid_capabilities[0]);
	info.flags = INPUT_DEVICE_KEY_MOMENTARY;

	error = drv_input_device_register(&info, &intel_hid_input);
	if (error != 0)
		return -error;

	error = drv_acpi_notify_install(node, intel_hid_notify, NULL);
	if (error != 0) {
		drv_input_device_unregister(intel_hid_input);
		intel_hid_input = NULL;
		return -error;
	}

	intel_hid_node = node;
	hebc = 0ULL;
	(void)drv_acpi_evaluate_integer(node, "HEBC", &hebc);
	intel_hid_enable_buttons(node);

	if (drv_acpi_node_path(node, path, sizeof(path)) != 0)
		(void)kern_snprintf(path, sizeof(path), "HIDD");
	kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: %s attached (hebc=0x%llx)\n", path, (unsigned long long)hebc);
	return 0;
}

int
drv_acpi_intel_hid_attach(void)
{
	int walked;

	/* Looks for the button device; a negative report is the error that stopped the walk. */
	walked = drv_acpi_walk(NULL, intel_hid_visitor, NULL);
	if (walked < 0)
		return -walked;
	if (intel_hid_node == NULL)
		return ENODEV;
	return 0;
}
