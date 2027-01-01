/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Intel HID events device (INT33D5, INTC1051, INTC1054, INTC1070,
 * INTC1076, INTC1077, INTC1078): the volume and home buttons of a 2-in-1,
 * the wireless key of a laptop and whether a 2-in-1 is folded into a tablet.
 *
 * A button's press and release are Notify values of their own, so the
 * handler emits the key at once.  The wireless key is one of the events the
 * firmware only announces: it sends Notify 0xC0 and waits, up to about a
 * second, for the operating system to ask which event it was (HDEM), holding
 * its other events meanwhile.  A Notify handler runs inside the interpreter
 * and may not evaluate AML, so it wakes this file's thread, which asks.
 * Firmware announces these events only after the operating system said that
 * it takes them (HDSM(1)), which this file says only when the thread that
 * answers is running and the device can be asked.  The controls are the
 * device's methods, or, for one it lacks, the function of its _DSM that does
 * the same job.
 *
 * The form is read only on a machine with a display sensor, a present
 * PNP0C60 device: without one the firmware's state reads as a tablet's on a
 * machine that cannot fold.  The state (VGBS) is the one source of the form;
 * the notifications 0xCC and 0xCD, which come whether or not it changed,
 * only ask the thread to read it again, as a resume does.  A change is posted
 * as a system event and kept for KERN_SYSTEM_GET_POWER.  A form that is not
 * known counts as a laptop's.
 *
 * Values referenced: Linux drivers/platform/x86/intel/hid.c (the GUID and
 * the function numbers of the _DSM, the notification values, the event
 * number of the wireless key and the bit of the state that says a laptop).
 */

#include <drivers/acpi/acpi.h>
#include <drivers/kapi/input-device.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/input-capability.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/system-event.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/waitq.h>
#include <uapi/errno.h>
#include <uapi/input.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INTEL_HID_STA_PRESENT		0x01U

/* The Notify values: an announced event, the buttons' presses and releases, and the form's changes. */
#define INTEL_HID_NOTIFY_HID_EVENT	0xC0U
#define INTEL_HID_NOTIFY_HOME_PRESS	0xC2U
#define INTEL_HID_NOTIFY_HOME_RELEASE	0xC3U
#define INTEL_HID_NOTIFY_VOL_UP_PRESS	0xC4U
#define INTEL_HID_NOTIFY_VOL_UP_RELEASE	0xC5U
#define INTEL_HID_NOTIFY_VOL_DN_PRESS	0xC6U
#define INTEL_HID_NOTIFY_VOL_DN_RELEASE	0xC7U
#define INTEL_HID_NOTIFY_ROTATE_PRESS	0xC8U
#define INTEL_HID_NOTIFY_ROTATE_RELEASE	0xC9U
#define INTEL_HID_NOTIFY_TABLET		0xCCU
#define INTEL_HID_NOTIFY_LAPTOP		0xCDU

/* The _DSM's functions that do the jobs of HDMM, HDSM, HDEM, BTNE and VGBS. */
#define INTEL_HID_DSM_HDMM		2U
#define INTEL_HID_DSM_HDSM		3U
#define INTEL_HID_DSM_HDEM		4U
#define INTEL_HID_DSM_BTNE		6U
#define INTEL_HID_DSM_VGBS		8U

/* The bit of the state (VGBS) that says the machine is a laptop, not folded. */
#define INTEL_HID_STATE_LAPTOP		0x40U

/* The display sensor's identifier, PNP0C60, as a string and as an EISA number. */
#define INTEL_HID_SENSOR_ID		"PNP0C60"
#define INTEL_HID_SENSOR_EISA_ID	0x600cd041U

/* The number HDEM gives for the wireless key. */
#define INTEL_HID_EVENT_WIRELESS	8U

/* The key of the wireless key (the radios on or off), which the public header does not name. */
#define INTEL_HID_KEY_WIRELESS		247U

/* The form of a 2-in-1: not known (which counts as a laptop's), a laptop, or folded into a tablet. */
enum intel_hid_form {
	INTEL_HID_FORM_UNKNOWN,
	INTEL_HID_FORM_LAPTOP,
	INTEL_HID_FORM_TABLET
};

static const char *const intel_hid_ids[] = {
	"INT33D5",
	"INTC1051",
	"INTC1054",
	"INTC1070",
	"INTC1076",
	"INTC1077",
	"INTC1078"
};

/* The keys the input device may press. */
static const struct input_capability intel_hid_capabilities[] = {
	{ EV_SYN, SYN_REPORT },
	{ EV_KEY, KEY_VOLUMEUP },
	{ EV_KEY, KEY_VOLUMEDOWN },
	{ EV_KEY, KEY_LEFTMETA },
	{ EV_KEY, INTEL_HID_KEY_WIRELESS }
};

/*
 * The input device and the events device, set by the attach before the
 * thread starts and unchanged afterwards; intel_hid_node stays NULL on a
 * machine without the device or when its notifications could not be taken.
 */
static struct input_device *intel_hid_input;
static struct drv_acpi_node *intel_hid_node;

/* The _DSM's functions the device has, bit n for function n; read once by the attach. */
static uint64_t intel_hid_dsm_mask;

/*
 * Whether a Notify 0xC0 waits for the thread.  intel_hid_lock (with
 * interrupts off) protects it and the form's state below, and
 * intel_hid_waitq is where the thread waits for either.
 */
static struct spinlock intel_hid_lock;
static struct wait_queue intel_hid_waitq;
static bool intel_hid_event_waiting;

/*
 * The form: intel_hid_sensor says that the machine has a display sensor, set
 * once by the attach after the lock is made; only then is the form read.
 * intel_hid_form_stale asks the thread to read it, and intel_hid_form is what
 * it last read.
 */
static bool intel_hid_sensor;
static bool intel_hid_form_stale;
static enum intel_hid_form intel_hid_form;

static int intel_hid_visitor(struct drv_acpi_node *node, unsigned depth, void *argument);
static int intel_hid_matches(struct drv_acpi_node *node);
static void intel_hid_emit_key(uint16_t code, int32_t value);
static void intel_hid_notify(struct drv_acpi_node *node, uint32_t value, void *argument);
static void intel_hid_thread(void *argument);
static void intel_hid_step(void);
static void intel_hid_answer_event(void);
static void intel_hid_follow_form(void);
static int intel_hid_sensor_visitor(struct drv_acpi_node *node, unsigned depth, void *argument);
static bool intel_hid_is_sensor(struct drv_acpi_node *node);
static bool intel_hid_is_sensor_id(const struct drv_acpi_object *identifier);
static void intel_hid_read_form(void);
static void intel_hid_enable_events(struct drv_acpi_node *node);
static int intel_hid_dsm(struct drv_acpi_node *node, uint64_t function, const uint64_t *argument, struct drv_acpi_object **result);
static uint64_t intel_hid_dsm_functions(struct drv_acpi_node *node);
static bool intel_hid_has(struct drv_acpi_node *node, const char *method, unsigned function);
static int intel_hid_read(struct drv_acpi_node *node, const char *method, unsigned function, uint64_t *value);
static int intel_hid_write(struct drv_acpi_node *node, const char *method, unsigned function, uint64_t value);

/*
 * Attaches the Intel HID events device: its buttons, the events its
 * firmware announces and the form of a 2-in-1.  Reports ENODEV on a machine
 * without one.
 */
int
drv_acpi_intel_hid_attach(void)
{
	int walked;

	/* Looks for the events device; a negative report is the error that stopped the walk. */
	walked = drv_acpi_walk(NULL, intel_hid_visitor, NULL);
	if (walked < 0)
		return -walked;
	if (intel_hid_node == NULL)
		return ENODEV;

	/* The form, when a display sensor says the machine can change it. */
	intel_hid_follow_form();

	/* Succeeded: the device is followed. */
	return 0;
}

/*
 * Adds the machine's form to the power's state, when it is known: the
 * answer the thread read last, without evaluating AML.
 */
void
drv_acpi_intel_hid_form(
	struct system_power_info *info)
{
	unsigned long irq;
	enum intel_hid_form form;

	/* A machine without a sensor has no form, and may have no lock yet. */
	if (!intel_hid_sensor)
		return;

	irq = spin_lock_irqsave(&intel_hid_lock);

	form = intel_hid_form;

	spin_unlock_irqrestore(&intel_hid_lock, irq);

	/* A form that is not known says nothing. */
	if (form == INTEL_HID_FORM_UNKNOWN)
		return;

	info->known |= KERN_SYSTEM_POWER_HAS_FORM;
	if (form == INTEL_HID_FORM_TABLET)
		info->flags |= KERN_SYSTEM_POWER_FLAG_TABLET;
}

/*
 * Has the form read again after a sleep, during which the machine may have
 * been folded or opened without its notification arriving.
 */
void
drv_acpi_intel_hid_resumed(void)
{
	unsigned long irq;

	/* Only a machine with a sensor has a form to read. */
	if (!intel_hid_sensor)
		return;

	/* The thread reads it; no AML runs here. */
	irq = spin_lock_irqsave(&intel_hid_lock);

	intel_hid_form_stale = true;
	waitq_wake_all(&intel_hid_waitq);

	spin_unlock_irqrestore(&intel_hid_lock, irq);
}

/* Attaches to the first events device found; a negative report is an error that ends the walk. */
static int
intel_hid_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct input_device_info info;
	struct thread *thread;
	char path[64];
	uint64_t sta;
	uint64_t hebc;
	bool answering;
	int matched;
	int error;

	(void)depth;
	(void)argument;

	/* Only the first device is taken. */
	if (intel_hid_node != NULL)
		return 0;

	/* Only a device of the identifiers. */
	matched = intel_hid_matches(node);
	if (!matched)
		return 0;

	/* A device that is not present is passed over (no _STA is present). */
	sta = INTEL_HID_STA_PRESENT;
	(void)drv_acpi_evaluate_integer(node, "_STA", &sta);
	if ((sta & INTEL_HID_STA_PRESENT) == 0U)
		return 0;

	/* The input device the keys are pressed on, before anything can press one. */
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

	/* What the thread and the handler share, before either runs. */
	spin_init(&intel_hid_lock, LOCK_RANK_DEVICE, "intel-hid");
	waitq_init(&intel_hid_waitq, "intel-hid");
	intel_hid_node = node;
	intel_hid_dsm_mask = intel_hid_dsm_functions(node);

	/* The thread that answers the announced events; without it the events are not taken. */
	answering = false;
	error = kthread_create(intel_hid_thread, NULL, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		kern_logf("acpi: the Intel HID events have no thread (error %d)\n", error);
	} else {
		thread_start(thread);
		answering = true;
	}

	/* The notifications from now on; without them nothing is followed. */
	error = drv_acpi_notify_install(node, intel_hid_notify, NULL);
	if (error != 0) {
		intel_hid_node = NULL;
		drv_input_device_unregister(intel_hid_input);
		intel_hid_input = NULL;
		return -error;
	}

	/* Turns on the 5-button array (volume and home), by BTNE or by the _DSM. */
	error = intel_hid_write(node, "BTNE", INTEL_HID_DSM_BTNE, 1U);
	if (error != 0)
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: the button array was not turned on (error %d)\n", error);

	/* The announced events, only once something answers them. */
	if (answering)
		intel_hid_enable_events(node);

	/* The log shows where the device is and what it says of its buttons. */
	hebc = 0ULL;
	(void)drv_acpi_evaluate_integer(node, "HEBC", &hebc);
	error = drv_acpi_node_path(node, path, sizeof(path));
	if (error != 0)
		(void)kern_snprintf(path, sizeof(path), "HIDD");
	kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: %s attached (hebc=0x%llx)\n", path, (unsigned long long)hebc);

	/* Goes on with the walk; the next device found is passed over. */
	return 0;
}

/* Tells whether a node's _HID is one of the events device's. */
static int
intel_hid_matches(
	struct drv_acpi_node *node)
{
	struct drv_acpi_object *hid;
	const char *text;
	size_t length;
	size_t i;
	int matched;
	int compared;
	int error;

	/* The hardware identifier; a node without one is something else. */
	hid = NULL;
	error = drv_acpi_evaluate(node, "_HID", NULL, 0U, &hid);
	if (error != 0 || hid == NULL)
		return 0;

	/* Compares a string identifier with each of the device's. */
	matched = 0;
	if (drv_acpi_object_type(hid) == DRV_ACPI_TYPE_STRING) {
		text = drv_acpi_object_string(hid, &length);
		if (text != NULL) {
			for (i = 0U; i < sizeof(intel_hid_ids) / sizeof(intel_hid_ids[0]); i++) {
				compared = kern_strcmp(text, intel_hid_ids[i]);
				if (compared == 0) {
					matched = 1;
					break;
				}
			}
		}
	}

	/* The identifier is no longer needed. */
	drv_acpi_object_release(hid);

	/* Succeeded: whether the node is the events device. */
	return matched;
}

/* Presses or releases a key on the input device, and closes the report. */
static void
intel_hid_emit_key(
	uint16_t code,
	int32_t value)
{
	/* Without an input device there is nowhere to press. */
	if (intel_hid_input == NULL)
		return;

	drv_input_device_emit(intel_hid_input, EV_KEY, code, value);
	drv_input_device_emit(intel_hid_input, EV_SYN, SYN_REPORT, 0);
}

/* Takes a Notify on the device, inside the interpreter: a button is pressed at once, anything to be read wakes the thread. */
static void
intel_hid_notify(
	struct drv_acpi_node *node,
	uint32_t value,
	void *argument)
{
	unsigned long irq;

	(void)node;
	(void)argument;

	/* What the value announces. */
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
	case INTEL_HID_NOTIFY_ROTATE_PRESS:
	case INTEL_HID_NOTIFY_ROTATE_RELEASE:
		/* The screen's rotation lock, which nothing takes. */
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: rotation lock 0x%x\n", (unsigned)value);
		break;
	case INTEL_HID_NOTIFY_HID_EVENT:
		/* The thread asks for the event: AML cannot be evaluated here. */
		irq = spin_lock_irqsave(&intel_hid_lock);

		intel_hid_event_waiting = true;
		waitq_wake_all(&intel_hid_waitq);

		spin_unlock_irqrestore(&intel_hid_lock, irq);
		break;
	case INTEL_HID_NOTIFY_TABLET:
	case INTEL_HID_NOTIFY_LAPTOP:
		/* Either only says to read the form again, on a machine that has one. */
		irq = spin_lock_irqsave(&intel_hid_lock);

		if (intel_hid_sensor) {
			intel_hid_form_stale = true;
			waitq_wake_all(&intel_hid_waitq);
		}

		spin_unlock_irqrestore(&intel_hid_lock, irq);
		break;
	default:
		break;
	}
}

/* Answers the announced events and reads the form, for as long as the kernel runs. */
static void
intel_hid_thread(
	void *argument)
{
	/* No argument. */
	(void)argument;

	/* One cycle at a time. */
	for (;;)
		intel_hid_step();
}

/* Performs one cycle of the thread: waits for work, then answers an announcement and reads the form as asked. */
static void
intel_hid_step(void)
{
	unsigned long irq;
	uint64_t observed;
	bool event;
	bool form;

	/* Waits until a Notify or a resume marks work. */
	irq = spin_lock_irqsave(&intel_hid_lock);

	while (!intel_hid_event_waiting && !intel_hid_form_stale) {
		observed = waitq_sequence(&intel_hid_waitq);
		(void)waitq_sleep(&intel_hid_waitq, &intel_hid_lock, observed, 0U, 0U);
	}

	/* The marks are taken before the work, so that what comes meanwhile is done too. */
	event = intel_hid_event_waiting;
	intel_hid_event_waiting = false;
	form = intel_hid_form_stale;
	intel_hid_form_stale = false;

	spin_unlock_irqrestore(&intel_hid_lock, irq);

	/* The answer first: the firmware waits for it. */
	if (event)
		intel_hid_answer_event();

	/* Then the form, as asked. */
	if (form)
		intel_hid_read_form();
}

/* Asks for the announced event, which is also the answer firmware waits for, and presses its key. */
static void
intel_hid_answer_event(void)
{
	uint64_t event;
	int error;

	/* The number of the event. */
	error = intel_hid_read(intel_hid_node, "HDEM", INTEL_HID_DSM_HDEM, &event);
	if (error != 0) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: the event could not be read (error %d)\n", error);
		return;
	}

	/* Only the wireless key has a use. */
	if (event != INTEL_HID_EVENT_WIRELESS) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: event 0x%llx\n", (unsigned long long)event);
		return;
	}

	/* The firmware tells of the key once, so it is pressed and released here. */
	intel_hid_emit_key(INTEL_HID_KEY_WIRELESS, 1);
	intel_hid_emit_key(INTEL_HID_KEY_WIRELESS, 0);
}

/* Looks for a display sensor, and has the thread read the form when there is one. */
static void
intel_hid_follow_form(void)
{
	struct drv_acpi_node *sensor;
	unsigned long irq;

	/* Only a present sensor makes the firmware's state trustworthy. */
	sensor = NULL;
	(void)drv_acpi_walk(NULL, intel_hid_sensor_visitor, &sensor);
	if (sensor == NULL) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: no display sensor, the form is not read\n");
		return;
	}

	/* The first read, in the thread, which is the only reader. */
	irq = spin_lock_irqsave(&intel_hid_lock);

	intel_hid_sensor = true;
	intel_hid_form_stale = true;
	waitq_wake_all(&intel_hid_waitq);

	spin_unlock_irqrestore(&intel_hid_lock, irq);
}

/* Stops the walk at the first present display sensor, which it hands back. */
static int
intel_hid_sensor_visitor(
	struct drv_acpi_node *node,
	unsigned depth,
	void *argument)
{
	struct drv_acpi_node **sensor;
	uint64_t status;
	bool matched;

	(void)depth;

	/* Only a display sensor. */
	matched = intel_hid_is_sensor(node);
	if (!matched)
		return 0;

	/* _STA before any VGBS: some firmware decides there what the state says. */
	status = INTEL_HID_STA_PRESENT;
	(void)drv_acpi_evaluate_integer(node, "_STA", &status);
	if ((status & INTEL_HID_STA_PRESENT) == 0U)
		return 0;

	sensor = argument;
	*sensor = node;

	/* Stops the walk: one sensor is enough. */
	return -1;
}

/* Tells whether a node's _HID or _CID names a display sensor. */
static bool
intel_hid_is_sensor(
	struct drv_acpi_node *node)
{
	struct drv_acpi_object *identifier;
	struct drv_acpi_object *element;
	enum drv_acpi_type type;
	unsigned count;
	unsigned index;
	bool matched;
	int error;

	/* A _HID of the kind is enough. */
	identifier = NULL;
	error = drv_acpi_evaluate(node, "_HID", NULL, 0U, &identifier);
	if (error == 0) {
		matched = intel_hid_is_sensor_id(identifier);
		drv_acpi_object_release(identifier);
		if (matched)
			return true;
	}

	/* Then the compatible identifiers. */
	identifier = NULL;
	error = drv_acpi_evaluate(node, "_CID", NULL, 0U, &identifier);
	if (error != 0 || identifier == NULL)
		return false;

	/* A package names several; any of them may be the sensor's. */
	matched = false;
	type = drv_acpi_object_type(identifier);
	if (type == DRV_ACPI_TYPE_PACKAGE) {
		count = drv_acpi_object_package_count(identifier);
		for (index = 0U; index < count; index++) {
			element = drv_acpi_object_package_element(identifier, index);
			matched = intel_hid_is_sensor_id(element);
			if (matched)
				break;
		}
	} else {
		matched = intel_hid_is_sensor_id(identifier);
	}
	drv_acpi_object_release(identifier);

	/* Succeeded: whether the node is a display sensor. */
	return matched;
}

/* Tells whether an identifier, an EISA number or a string, is the display sensor's. */
static bool
intel_hid_is_sensor_id(
	const struct drv_acpi_object *identifier)
{
	enum drv_acpi_type type;
	const char *text;
	uint64_t value;
	size_t length;
	int compared;

	/* No object names nothing. */
	if (identifier == NULL)
		return false;

	/* The EISA form. */
	type = drv_acpi_object_type(identifier);
	if (type == DRV_ACPI_TYPE_INTEGER) {
		value = drv_acpi_object_integer(identifier);
		if (value == INTEL_HID_SENSOR_EISA_ID)
			return true;
		return false;
	}

	/* The string form. */
	if (type != DRV_ACPI_TYPE_STRING)
		return false;
	text = drv_acpi_object_string(identifier, &length);
	if (text == NULL)
		return false;
	compared = kern_strcmp(text, INTEL_HID_SENSOR_ID);
	if (compared == 0)
		return true;

	/* Succeeded: another identifier. */
	return false;
}

/* Reads the form from the firmware's state, keeps it, and posts a change between laptop and tablet. */
static void
intel_hid_read_form(void)
{
	enum intel_hid_form previous;
	enum intel_hid_form form;
	unsigned long irq;
	uint64_t state;
	bool was_tablet;
	bool is_tablet;
	int error;

	/* The state; one that cannot be read leaves the form unknown. */
	form = INTEL_HID_FORM_UNKNOWN;
	error = intel_hid_read(intel_hid_node, "VGBS", INTEL_HID_DSM_VGBS, &state);
	if (error != 0) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: the form could not be read (error %d)\n", error);
	} else if ((state & INTEL_HID_STATE_LAPTOP) != 0U) {
		form = INTEL_HID_FORM_LAPTOP;
	} else {
		form = INTEL_HID_FORM_TABLET;
	}

	irq = spin_lock_irqsave(&intel_hid_lock);

	previous = intel_hid_form;
	intel_hid_form = form;

	spin_unlock_irqrestore(&intel_hid_lock, irq);

	/* A form not known counts as a laptop's, so only the tablet's coming and going is a change. */
	was_tablet = false;
	if (previous == INTEL_HID_FORM_TABLET)
		was_tablet = true;
	is_tablet = false;
	if (form == INTEL_HID_FORM_TABLET)
		is_tablet = true;
	if (was_tablet == is_tablet)
		return;

	kern_system_event_post(KERN_SYSTEM_EVENT_FORM, KERN_SYSTEM_EVENT_CHANGE, is_tablet, "tablet-form", "");
}

/* Tells firmware to announce its events, when each can be answered. */
static void
intel_hid_enable_events(
	struct drv_acpi_node *node)
{
	uint64_t mode;
	bool askable;
	int error;

	/* An event that cannot be asked for would leave firmware waiting for the answer. */
	askable = intel_hid_has(node, "HDEM", INTEL_HID_DSM_HDEM);
	if (!askable) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: no HDEM, the events are left off\n");
		return;
	}

	/* Only the ordinary mode, zero, is taken. */
	error = intel_hid_read(node, "HDMM", INTEL_HID_DSM_HDMM, &mode);
	if (error != 0) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: no mode (error %d), the events are left off\n", error);
		return;
	}
	if (mode != 0U) {
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: mode 0x%llx, the events are left off\n", (unsigned long long)mode);
		return;
	}

	/*
	 * From here firmware announces its events with Notify 0xC0.  The
	 * system sleeps only to idle, which runs no _WAK, and the thread goes
	 * on answering across it.  A sleep that runs _WAK must say HDSM(0)
	 * first: some firmware's _WAK announces a wireless key nobody
	 * pressed while the events are on.
	 */
	error = intel_hid_write(node, "HDSM", INTEL_HID_DSM_HDSM, 1U);
	if (error != 0)
		kern_logf_debug(KERN_LOG_CLASS_ACPI, "intel-hid: the events were not turned on (error %d)\n", error);
}

/*
 * Evaluates one function of the device's _DSM (revision 1); argument, when
 * there is one, is the only element of the package the function takes.
 */
static int
intel_hid_dsm(
	struct drv_acpi_node *node,
	uint64_t function,
	const uint64_t *argument,
	struct drv_acpi_object **result)
{
	/* The GUID eeec56b3-4442-408f-a792-4edd4d758054, in ACPI's little-endian order. */
	static const uint8_t dsm_guid[16] = {
		0xb3, 0x56, 0xec, 0xee, 0x42, 0x44, 0x8f, 0x40,
		0xa7, 0x92, 0x4e, 0xdd, 0x4d, 0x75, 0x80, 0x54
	};
	struct drv_acpi_object *arguments[4];
	struct drv_acpi_object *element;
	unsigned count;
	unsigned index;
	int error;

	/* A function that takes nothing gets an empty package. */
	*result = NULL;
	count = 0U;
	if (argument != NULL)
		count = 1U;

	/* The GUID, the revision, the function and its package. */
	arguments[0] = drv_acpi_object_buffer_new(dsm_guid, sizeof(dsm_guid));
	arguments[1] = drv_acpi_object_integer_new(1ULL);
	arguments[2] = drv_acpi_object_integer_new(function);
	arguments[3] = drv_acpi_object_package_new(count);

	/* Any of them missing fails the call. */
	error = 0;
	for (index = 0U; index < 4U; index++) {
		if (arguments[index] == NULL)
			error = ENOMEM;
	}

	/* The package takes its own reference to its element. */
	element = NULL;
	if (error == 0 && argument != NULL) {
		element = drv_acpi_object_integer_new(*argument);
		if (element == NULL) {
			error = ENOMEM;
		} else {
			error = drv_acpi_object_package_set(arguments[3], 0U, element);
		}
	}

	/* The function. */
	if (error == 0)
		error = drv_acpi_evaluate(node, "_DSM", arguments, 4U, result);

	/* The arguments are no longer needed. */
	drv_acpi_object_release(element);
	for (index = 0U; index < 4U; index++)
		drv_acpi_object_release(arguments[index]);

	/* Reports a failed call. */
	if (error != 0)
		return error;

	/* Succeeded: the caller holds the result, if any. */
	return 0;
}

/* Reads which functions the _DSM has (its function 0), none for a device without one. */
static uint64_t
intel_hid_dsm_functions(
	struct drv_acpi_node *node)
{
	struct drv_acpi_node *method;
	struct drv_acpi_object *result;
	enum drv_acpi_type type;
	const uint8_t *bytes;
	uint64_t functions;
	size_t length;
	size_t index;
	int error;

	/* A device without a _DSM has no functions. */
	error = drv_acpi_lookup(node, "_DSM", &method);
	if (error != 0)
		return 0U;

	/* Function 0 answers a bit for each function. */
	error = intel_hid_dsm(node, 0U, NULL, &result);
	if (error != 0 || result == NULL)
		return 0U;

	/* A buffer holds the bits low byte first; some firmware answers an integer. */
	functions = 0U;
	type = drv_acpi_object_type(result);
	if (type == DRV_ACPI_TYPE_BUFFER) {
		bytes = drv_acpi_object_buffer(result, &length);
		for (index = 0U; index < length && index < 8U; index++)
			functions |= (uint64_t)bytes[index] << (index * 8U);
	} else if (type == DRV_ACPI_TYPE_INTEGER) {
		functions = drv_acpi_object_integer(result);
	}

	/* The answer is no longer needed. */
	drv_acpi_object_release(result);

	/* Succeeded: the functions the device has. */
	return functions;
}

/* Tells whether a control can be reached, by its method or by the _DSM's function of the same job. */
static bool
intel_hid_has(
	struct drv_acpi_node *node,
	const char *method,
	unsigned function)
{
	struct drv_acpi_node *found;
	int error;

	/* The device's own method. */
	error = drv_acpi_lookup(node, method, &found);
	if (error == 0)
		return true;

	/* The _DSM's function. */
	if ((intel_hid_dsm_mask & (1ULL << function)) != 0U)
		return true;

	/* Succeeded: the device has neither. */
	return false;
}

/* Reads an integer control by its method, or by the _DSM's function of the same job. */
static int
intel_hid_read(
	struct drv_acpi_node *node,
	const char *method,
	unsigned function,
	uint64_t *value)
{
	struct drv_acpi_object *result;
	enum drv_acpi_type type;
	int error;

	/* The device's own method. */
	error = drv_acpi_evaluate_integer(node, method, value);
	if (error == 0)
		return 0;

	/* A _DSM without the function answers nothing of use. */
	if ((intel_hid_dsm_mask & (1ULL << function)) == 0U)
		return error;

	/* The function of the same job. */
	error = intel_hid_dsm(node, function, NULL, &result);
	if (error != 0)
		return error;
	if (result == NULL)
		return EINVAL;

	/* Only an integer is a value. */
	type = drv_acpi_object_type(result);
	if (type != DRV_ACPI_TYPE_INTEGER) {
		drv_acpi_object_release(result);
		return EINVAL;
	}
	*value = drv_acpi_object_integer(result);
	drv_acpi_object_release(result);

	/* Succeeded: value holds the control's answer. */
	return 0;
}

/* Calls a control that takes one integer, by its method or by the _DSM's function of the same job. */
static int
intel_hid_write(
	struct drv_acpi_node *node,
	const char *method,
	unsigned function,
	uint64_t value)
{
	struct drv_acpi_object *argument;
	struct drv_acpi_object *result;
	int error;

	/* The device's own method. */
	argument = drv_acpi_object_integer_new(value);
	if (argument == NULL)
		return ENOMEM;
	result = NULL;
	error = drv_acpi_evaluate(node, method, &argument, 1U, &result);
	drv_acpi_object_release(argument);
	drv_acpi_object_release(result);
	if (error == 0)
		return 0;

	/* A _DSM without the function takes nothing. */
	if ((intel_hid_dsm_mask & (1ULL << function)) == 0U)
		return error;

	/* The function of the same job. */
	error = intel_hid_dsm(node, function, &value, &result);
	drv_acpi_object_release(result);
	if (error != 0)
		return error;

	/* Succeeded: the firmware took the value. */
	return 0;
}
