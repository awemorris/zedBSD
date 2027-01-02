/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system control device.
 *
 * The device answers ioctls that describe the boot devices, memory, the
 * process table, and which processes use a file or a mount; it forwards the
 * swap controls to the swap layer, lets init halt or reboot the machine, and
 * lets root give the screen back to the text console.
 *
 * During the thermal emergency the machine's power goes off whatever init
 * asks: a halt or a reboot is taken as a power-off, and a system sleep is
 * refused.  A system sleep is also refused once init ended, as the kernel
 * then writes the volumes out.
 *
 * An open that subscribes to classes of the system's events
 * (KERN_SYSTEM_EVENT_SUBSCRIBE) reads them and polls for them
 * (system-event.c); its subscriber is made at its first subscription, so
 * an open that only asks ioctls costs nothing more.
 */

#include "kern/vm-object.h"
#include "kern/system-device.h"
#include "kern/init.h"
#include "kern/sleep.h"
#include "kern/system-swap-device.h"
#include "kern/cdev.h"
#include "kern/kernel.h"
#include "kern/kmem.h"
#include "kern/platform.h"
#include "kern/klog.h"
#include "kern/text-display.h"
#include "kern/partition.h"
#include "kern/posix-mq.h"
#include "kern/swap.h"
#include "kern/uaccess.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-commit.h"
#include "kern/resource.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/filedesc.h"
#include "kern/namei.h"
#include "kern/net/socket.h"
#include "kern/vmspace.h"
#include "kern/mount.h"
#include "kern/poll.h"
#include "kern/sysctl.h"
#include "kern/tty.h"
#include <uapi/system.h>
#include <uapi/process.h>
#include <kern/clock.h>
#include <kern/irq.h>
#include <uapi/mountinfo.h>
#include <uapi/errno.h>
#include <kern/system-swap-device.h>
#include <kern/swap-control.h>
#include <kern/swap.h>
#include <kern/uaccess.h>
#include "kern/pmem.h"
#include <kern/kcrt.h>
#include <kern/lock.h>
#include <kern/shutdown-limit.h>
#include <kern/system-event.h>
#include <kern/thermal.h>
#include <kern/disk.h>
#include <uapi/fcntl.h>
#include <uapi/poll.h>

/*
 * How many ticks KERN_SYSTEM_CONSOLE_LOG waits for a record that is still
 * being drawn before it returns.
 */
#define SYSTEM_CONSOLE_LOG_WAITS 100U

static int system_ioctl(struct file *file, unsigned long request, uintptr_t argument);
static int system_close(struct file *file);
static ssize_t system_read(struct file *file, void *buffer, size_t size);
static int system_poll(struct file *file, short requested, short *returned);
static int system_event_subscribe(struct file *file, uintptr_t argument);
static int system_get_power(uintptr_t argument);
static int system_get_info(uintptr_t argument);
static int system_get_mounts(uintptr_t argument);
static int system_get_device(uintptr_t argument);
static int system_get_pci_device(uintptr_t argument);
static int system_get_usb_device(uintptr_t argument);
static int system_get_block(uintptr_t argument);
static int system_get_vmstat(uintptr_t argument);
static int system_get_commit(uintptr_t argument);
static int system_get_interrupt(uintptr_t argument);
static int system_get_mqueue(uintptr_t argument);
static void system_drop_caches(void);
static int system_show_console(void);
static int system_console_log(uintptr_t argument);
static int system_stop(unsigned long request);
static int system_get_resources(uintptr_t argument);
static int system_get_process(uintptr_t argument);
static int system_get_process_arguments(uintptr_t argument);
static int system_get_process_memory(uintptr_t argument);
static int process_same_user(struct process *process);
static int system_get_file_usage(uintptr_t argument);
int system_get_process_file(uintptr_t argument);
int system_get_process_lock(uintptr_t argument);
static int system_swap_ioctl(unsigned long request, uintptr_t argument);
static int system_sleep(uintptr_t argument);
static int sleep_request_empty(const struct system_sleep_request *request);
static void sleep_devices(struct kern_sleep_outcome *outcome);
static unsigned system_process_file_usage(struct process *process, const struct path *target, unsigned query_flags);
static int system_file_matches(struct file *candidate, const struct path *target, unsigned query_flags, unsigned *socket_match);
static int system_path_matches(const struct path *candidate, const struct path *target, unsigned query_flags);
static int words_are_zero(const uint32_t *words, size_t count);
static int bounded_string_valid(const char *text, size_t capacity);
static int control_valid(const struct system_swap_control *control);
static int query_valid(const struct system_swap_source_info *query);
static int map_source_state(uint32_t state, uint32_t *mapped);
static int control_ioctl(unsigned long request, uintptr_t argument, int superuser);
static int get_source_ioctl(uintptr_t argument);
static int system_firmware_variable(unsigned long request, uintptr_t argument);
static int firmware_variable_read(uintptr_t argument, struct system_firmware_variable *variable);
static int firmware_variable_walk(uintptr_t argument, struct system_firmware_variable *variable);
static int firmware_variable_store(const struct system_firmware_variable *variable);
static int firmware_variable_load(uintptr_t argument, struct system_firmware_variable *variable);

/*
 * The PCI core describes its functions.  A platform without PCI does not
 * link it, and then there are none to describe.
 */
extern int drv_pci_system_describe(uint32_t index, struct system_pci_device_info *info) __attribute__((weak));

/* The USB core describes its devices; without USB there are none. */
extern int drv_usb_system_describe(uint32_t index, struct system_usb_device_info *info) __attribute__((weak));

/*
 * The ACPI power devices (lid, AC adapter, battery) describe the power's
 * state; a platform without ACPI does not link them, and then the state is
 * unknown.
 */
extern void drv_acpi_power_get(struct system_power_info *info) __attribute__((weak));

/*
 * The devices' suspend and resume (pci-power.c).  They are
 * weak because only the platforms with PCI power management build them;
 * a null test makes KERN_SYSTEM_SLEEP answer EOPNOTSUPP on the others.
 */
struct drv_pci_device;
extern int drv_pci_suspend_all(struct drv_pci_device **failed) __attribute__((weak));
extern int drv_pci_resume_all(void) __attribute__((weak));
extern void drv_pci_device_name(struct drv_pci_device *device, char *text, size_t size) __attribute__((weak));

/*
 * The firmware's variable store (the UEFI driver of the PC platform).  A
 * platform without one does not link it, and then a null test makes the
 * firmware variable requests answer EOPNOTSUPP.
 */
extern int drv_firmware_variable_get(const char *space, const char *name, uint32_t *attributes, void *value, size_t *size) __attribute__((weak));
extern int drv_firmware_variable_set(const char *space, const char *name, uint32_t attributes, const void *value, size_t size) __attribute__((weak));
extern int drv_firmware_variable_next(char *space, size_t space_size, char *name, size_t name_size) __attribute__((weak));

/*
 * Whether a sleep is under way: set by the KERN_SYSTEM_SLEEP that runs and
 * cleared when it returns, so that a second one is refused with EBUSY.  The
 * end of init reads it through system_sleep_active() and waits for it.
 */
static volatile unsigned system_sleeping;

/* Operations published by the system control device. */
static const struct cdev_ops system_ops = {
	.close = system_close,
	.read = system_read,
	.ioctl = system_ioctl,
	.poll = system_poll
};

/*
 * Serializes the making of an open's subscriber at its first subscription,
 * so that two threads subscribing one open make one.  Made when the device
 * is registered and kept for the kernel's life.
 */
static struct mutex subscriber_lock;

_Static_assert(sizeof(((struct kern_swap_control_source_info *)0)->uuid) == KERN_SYSTEM_SWAP_UUID_SIZE, "kernel and UAPI swap UUID sizes differ");
_Static_assert(sizeof(((struct kern_swap_control_source_info *)0)->label) == KERN_SYSTEM_SWAP_LABEL_SIZE, "kernel and UAPI swap label sizes differ");
_Static_assert(sizeof(((struct kern_swap_control_source_info *)0)->source) == KERN_SYSTEM_SWAP_SOURCE_MAX, "kernel and UAPI swap source-string sizes differ");

/*
 * Registers the system control device.
 */
int
system_device_register(
	void)
{
	int error;

	/* The lock of the subscribers' making. */
	error = mutex_init(&subscriber_lock, LOCK_RANK_DEVICE, "system subscribe");
	if (error != 0)
		return error;

	/* Reports why the registration failed. */
	error = cdev_register("system", 0x00010002U, &system_ops, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether a system sleep is under way.
 */
bool
system_sleep_active(
	void)
{
	unsigned sleeping;

	/* Reads the mark in one order with the mark of init's end. */
	sleeping = __atomic_load_n(&system_sleeping, __ATOMIC_SEQ_CST);
	if (sleeping != 0U)
		return true;

	/* Succeeded: no sleep is under way. */
	return false;
}

/*
 * Reads, writes or walks the firmware's variables for root.
 */
static int
system_firmware_variable(
	unsigned long request,
	uintptr_t argument)
{
	struct system_firmware_variable variable;
	struct ucred *credential;
	int superuser;
	int error;

	/* Refuses a caller that is not root. */
	credential = cred_current_ref();
	superuser = cred_is_superuser(credential);
	cred_release(credential);
	if (!superuser)
		return EPERM;

	/* Answers that this platform's firmware has no variables the kernel reaches. */
	if (drv_firmware_variable_get == NULL ||
	    drv_firmware_variable_set == NULL ||
	    drv_firmware_variable_next == NULL)
		return EOPNOTSUPP;

	/* Reads and checks the request. */
	error = firmware_variable_read(argument, &variable);
	if (error != 0)
		return error;

	/* Carries out the request. */
	switch (request) {
	case KERN_SYSTEM_FIRMWARE_VARIABLE_NEXT:
		error = firmware_variable_walk(argument, &variable);
		break;
	case KERN_SYSTEM_FIRMWARE_VARIABLE_SET:
		error = firmware_variable_store(&variable);
		break;
	default:
		error = firmware_variable_load(argument, &variable);
		break;
	}

	/* Reports why the request failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads a firmware variable request and checks its version, strings and size. */
static int
firmware_variable_read(
	uintptr_t argument,
	struct system_firmware_variable *variable)
{
	const void *terminator;
	int error;

	/* Reads the request. */
	error = copyin(argument, variable, sizeof(*variable));
	if (error != 0)
		return error;

	/* Refuses another version, or a reserved field that is not zero. */
	if (variable->version != KERN_SYSTEM_FIRMWARE_VARIABLE_VERSION ||
	    variable->reserved != 0)
		return EINVAL;

	/* Refuses a space that does not end inside its field; a walk may start from an empty one. */
	terminator = kern_memchr(variable->space, '\0', sizeof(variable->space));
	if (terminator == NULL)
		return EINVAL;

	/* Refuses a name that does not end inside its field. */
	terminator = kern_memchr(variable->name, '\0', sizeof(variable->name));
	if (terminator == NULL)
		return EINVAL;

	/* Refuses a value larger than the kernel copies. */
	if (variable->value_size > KERN_SYSTEM_FIRMWARE_VARIABLE_VALUE_MAX)
		return E2BIG;

	/* Succeeded: the request can be passed to the firmware. */
	return 0;
}

/* Replaces the request's space and name with the next variable's. */
static int
firmware_variable_walk(
	uintptr_t argument,
	struct system_firmware_variable *variable)
{
	int error;

	/* Asks the firmware for the variable after the one named. */
	error = drv_firmware_variable_next(variable->space,
					   sizeof(variable->space),
					   variable->name,
					   sizeof(variable->name));
	if (error != 0)
		return error;

	/* Gives the caller the next space and name. */
	error = copyout(variable, argument, sizeof(*variable));
	if (error != 0)
		return error;

	/* Succeeded: the caller holds the next name. */
	return 0;
}

/*
 * Writes the caller's value, or deletes the variable when the size is zero.
 *
 * The value moves through a kernel copy, since the firmware cannot reach
 * user memory.
 */
static int
firmware_variable_store(
	const struct system_firmware_variable *variable)
{
	void *value;
	int error;

	/* Deletes the variable; a deletion carries no value. */
	if (variable->value_size == 0) {
		error = drv_firmware_variable_set(variable->space, variable->name, variable->attributes, NULL, 0);
		if (error != 0)
			return error;

		/* Succeeded: the firmware deleted the variable. */
		return 0;
	}

	/* Allocates the kernel's copy of the value. */
	value = kern_malloc(variable->value_size);
	if (value == NULL)
		return ENOMEM;

	/* Copies the caller's value. */
	error = copyin(variable->value, value, variable->value_size);
	if (error != 0) {
		kern_free(value);
		return error;
	}

	/* Writes the value to the firmware and lets the copy go. */
	error = drv_firmware_variable_set(variable->space, variable->name, variable->attributes, value, variable->value_size);
	kern_free(value);
	if (error != 0)
		return error;

	/* Succeeded: the firmware stored the variable. */
	return 0;
}

/*
 * Reads a variable into the caller's buffer and reports its size and
 * attributes; a variable larger than the buffer gives ERANGE with the size
 * it needs.
 */
static int
firmware_variable_load(
	uintptr_t argument,
	struct system_firmware_variable *variable)
{
	uint32_t attributes;
	size_t size;
	void *value;
	int error;

	/* Allocates the kernel's copy of the value; a size query needs none. */
	value = NULL;
	if (variable->value_size != 0) {
		value = kern_malloc(variable->value_size);
		if (value == NULL)
			return ENOMEM;
	}

	/* Reads the variable from the firmware. */
	size = variable->value_size;
	attributes = 0;
	error = drv_firmware_variable_get(variable->space, variable->name, &attributes, value, &size);

	/* Gives the caller the value it read. */
	if (error == 0 && size != 0)
		error = copyout(value, variable->value, size);
	kern_free(value);

	/* Tells the caller the size a larger variable needs. */
	if (error == ERANGE) {
		variable->value_size = (uint32_t)size;
		(void)copyout(variable, argument, sizeof(*variable));
		return ERANGE;
	}

	/* Reports why the variable could not be read. */
	if (error != 0)
		return error;

	/* Reports the value's size and attributes. */
	variable->value_size = (uint32_t)size;
	variable->attributes = attributes;
	error = copyout(variable, argument, sizeof(*variable));
	if (error != 0)
		return error;

	/* Succeeded: the caller holds the variable. */
	return 0;
}

/* Lets an open's subscriber go with the open. */
static int
system_close(
	struct file *file)
{
	/* An open that never subscribed has none. */
	kern_system_event_close(file->f_data);
	file->f_data = NULL;

	/* Succeeded: nothing of the open is left. */
	return 0;
}

/* Reads whole event records of the classes the open subscribed to. */
static ssize_t
system_read(
	struct file *file,
	void *buffer,
	size_t size)
{
	ssize_t taken;
	int nonblock;
	int flags;

	/* An open that did not subscribe, or a buffer too small for one record. */
	if (file->f_data == NULL)
		return -EINVAL;
	if (size < sizeof(struct system_event))
		return -EINVAL;

	/* Whether the open waits for a record. */
	flags = file_status_flags_get(file);
	nonblock = 0;
	if ((flags & O_NONBLOCK) != 0)
		nonblock = 1;

	/* The records. */
	taken = kern_system_event_read(file->f_data, buffer, size / sizeof(struct system_event), nonblock);
	if (taken < 0)
		return taken;

	/* Succeeded: the bytes of the records taken. */
	return taken * (ssize_t)sizeof(struct system_event);
}

/* Says whether an open has event records to read. */
static int
system_poll(
	struct file *file,
	short requested,
	short *returned)
{
	int readable;

	/* Refuses a poll with nowhere to answer. */
	if (returned == NULL)
		return EINVAL;

	/* An open that did not subscribe has nothing to read (its poll follows every change: it may subscribe meanwhile). */
	*returned = 0;
	if (file->f_data == NULL)
		return 0;

	/* Readable while a record waits; the subscriber's records wake the poll. */
	poll_wait_object(file->f_data);
	readable = kern_system_event_readable(file->f_data);
	if (readable)
		*returned = (short)(requested & (POLLIN | POLLRDNORM));

	/* Succeeded: the answer is in *returned. */
	return 0;
}

/* Sets the classes of events an open reads, making its subscriber the first time. */
static int
system_event_subscribe(
	struct file *file,
	uintptr_t argument)
{
	struct system_event_subscription subscription;
	struct kern_system_subscriber *subscriber;
	int reserved_zero;
	int error;

	/* The request, with its reserved words zero. */
	error = copyin(argument, &subscription, sizeof(subscription));
	if (error != 0)
		return error;
	reserved_zero = words_are_zero(subscription.reserved, sizeof(subscription.reserved) / sizeof(subscription.reserved[0]));
	if (!reserved_zero)
		return EINVAL;

	/* The open's subscriber, made once. */
	mutex_lock(&subscriber_lock);

	error = 0;
	if (file->f_data == NULL) {
		error = kern_system_event_open(&subscriber);
		if (error == 0)
			file->f_data = subscriber;
	}

	mutex_unlock(&subscriber_lock);

	/* No subscriber could be made. */
	if (error != 0)
		return error;

	/* The classes. */
	error = kern_system_event_subscribe(file->f_data, subscription.classes);
	if (error != 0)
		return error;

	/* Succeeded: the open reads those classes from now on. */
	return 0;
}

/* Copies out the power's present state (unknown without the ACPI power devices) and whether the machine can sleep to idle. */
static int
system_get_power(
	uintptr_t argument)
{
	struct system_power_info info;
	int supported;
	int error;

	/* Unknown unless the ACPI power devices say. */
	kern_memset(&info, 0, sizeof(info));
	if (drv_acpi_power_get != NULL)
		drv_acpi_power_get(&info);

	/* Whether the machine can sleep to idle: KERN_SYSTEM_SLEEP would not refuse S0IDLE. */
	supported = kern_sleep_supported();
	if (supported)
		info.flags |= KERN_SYSTEM_POWER_FLAG_CAN_SLEEP;

	/* Copies it out. */
	error = copyout(&info, argument, sizeof(info));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the state. */
	return 0;
}

/*
 * Sleeps to idle (KERN_SYSTEM_SLEEP_S0IDLE) or suspends every device and
 * resumes it again (KERN_SYSTEM_SLEEP_DEVICES), and reports the outcome.
 * Only root may ask; the ioctl fails only when no attempt was made.
 */
static int
system_sleep(
	uintptr_t argument)
{
	struct system_sleep_request request;
	struct kern_sleep_outcome outcome;
	struct ucred *credential;
	unsigned busy;
	bool ended;
	int superuser;
	int empty;
	int supported;
	int error;
#if CONFIG_KERN_THERMAL
	bool emergency;
#endif

	/* Refuses a caller that is not root. */
	credential = cred_current_ref();
	superuser = cred_is_superuser(credential);
	cred_release(credential);
	if (!superuser)
		return EPERM;

	/* Reads the request. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Refuses an unknown mode. */
	if (request.mode != KERN_SYSTEM_SLEEP_DEVICES && request.mode != KERN_SYSTEM_SLEEP_S0IDLE)
		return EINVAL;

	/* Refuses an output field that is not zero on input. */
	empty = sleep_request_empty(&request);
	if (!empty)
		return EINVAL;

	/* Refuses a platform that cannot sleep in the mode, before anything is touched. */
	supported = 0;
	if (request.mode == KERN_SYSTEM_SLEEP_DEVICES && drv_pci_suspend_all != NULL && drv_pci_resume_all != NULL)
		supported = 1;
	if (request.mode == KERN_SYSTEM_SLEEP_S0IDLE)
		supported = kern_sleep_supported();
	if (!supported)
		return EOPNOTSUPP;

#if CONFIG_KERN_THERMAL
	/* Refuses a sleep once the thermal emergency began: the power is about to go. */
	emergency = kern_thermal_emergency_active();
	if (emergency)
		return EBUSY;
#endif

	/*
	 * Refuses a sleep while another is under way.  This marks the sleep
	 * before the end of init is looked at below, and kern_init_ended()
	 * marks the end before it looks for a sleep; all four accesses are
	 * sequentially consistent, so the two cannot both miss each other.
	 */
	busy = __atomic_exchange_n(&system_sleeping, 1U, __ATOMIC_SEQ_CST);
	if (busy != 0)
		return EBUSY;

	/* Refuses a sleep once init ended: the volumes are about to be written out. */
	ended = kern_init_has_ended();
	if (ended) {
		__atomic_store_n(&system_sleeping, 0U, __ATOMIC_RELEASE);
		return EBUSY;
	}

	/* The attempt in the mode asked for. */
	if (request.mode == KERN_SYSTEM_SLEEP_S0IDLE) {
		kern_sleep_s0idle(&outcome);
	} else {
		sleep_devices(&outcome);
	}

	/* Another sleep may run from now on. */
	__atomic_store_n(&system_sleeping, 0U, __ATOMIC_RELEASE);

	/* The outcome (the reasons have the same numbers as KERN_SYSTEM_WAKE_*). */
	request.result = outcome.result;
	request.resume_result = outcome.resume_result;
	request.wake = outcome.wake;
	kern_memcpy(request.device, outcome.device, sizeof(request.device));

	/* Copies the outcome out. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the outcome. */
	return 0;
}

/* Tells whether every field of a sleep request but the mode is zero, as it must be on input. */
static int
sleep_request_empty(
	const struct system_sleep_request *request)
{
	unsigned index;

	/* The numbers. */
	if (request->result != 0 || request->resume_result != 0 || request->wake != 0U)
		return 0;

	/* The device's name. */
	for (index = 0; index < sizeof(request->device); index++) {
		if (request->device[index] != '\0')
			return 0;
	}

	/* Succeeded: only the mode is set. */
	return 1;
}

/*
 * Suspends every device and resumes it again at once
 * (KERN_SYSTEM_SLEEP_DEVICES), the test of the devices' suspend and
 * resume; the wake is always none.
 */
static void
sleep_devices(
	struct kern_sleep_outcome *outcome)
{
	struct drv_pci_device *failed;

	/* Nothing yet. */
	kern_memset(outcome, 0, sizeof(*outcome));
	outcome->wake = KERN_SLEEP_WAKE_NONE;

	/* Suspends the devices; a refusal names the device. */
	kern_logf_debug(KERN_LOG_CLASS_POWER, "system: sleep (devices): suspending\n");
	failed = NULL;
	outcome->result = drv_pci_suspend_all(&failed);
	if (outcome->result != 0 &&
	    failed != NULL &&
	    drv_pci_device_name != NULL)
		drv_pci_device_name(failed, outcome->device, sizeof(outcome->device));

	/* Resumes them again when the suspend went through. */
	if (outcome->result == 0)
		outcome->resume_result = drv_pci_resume_all();

	/* Logs the outcome, which the caller also gets; only a failure reaches the console. */
	if (outcome->result != 0 || outcome->resume_result != 0) {
		kern_logf("system: sleep (devices): result %d device \"%s\" resume %d\n", outcome->result, outcome->device, outcome->resume_result);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_POWER, "system: sleep (devices): result %d device \"%s\" resume %d\n", outcome->result, outcome->device, outcome->resume_result);
	}
}

/*
 * Dispatches one swap ioctl of the system device.
 */
int
system_swap_device_ioctl(
	unsigned long request,
	uintptr_t argument,
	int superuser)
{
	int error;

	/* Routes the request to its handler. */
	switch (request) {
	case KERN_SYSTEM_SWAP_ADD:
	case KERN_SYSTEM_SWAP_REMOVE:
		error = control_ioctl(request, argument, superuser);
		break;
	case KERN_SYSTEM_GET_SWAP_SOURCE:
		error = get_source_ioctl(argument);
		break;
	default:
		error = EOPNOTSUPP;
		break;
	}

	/* Reports why the handler failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Dispatches a system device ioctl to its handler. */
static int
system_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	int error;

	/* Routes the request. */
	switch (request) {
	case KERN_SYSTEM_EVENT_SUBSCRIBE:
		error = system_event_subscribe(file, argument);
		break;
	case KERN_SYSTEM_GET_POWER:
		error = system_get_power(argument);
		break;
	case KERN_SYSTEM_SLEEP:
		error = system_sleep(argument);
		break;
	case KERN_SYSTEM_GET_MOUNTS:
		error = system_get_mounts(argument);
		break;
	case KERN_SYSTEM_GET_INFO:
		error = system_get_info(argument);
		break;
	case KERN_SYSTEM_GET_DEVICE:
		error = system_get_device(argument);
		break;
	case KERN_SYSTEM_GET_PCI_DEVICE:
		error = system_get_pci_device(argument);
		break;
	case KERN_SYSTEM_GET_USB_DEVICE:
		error = system_get_usb_device(argument);
		break;
	case KERN_SYSTEM_GET_BLOCK:
		error = system_get_block(argument);
		break;
	case KERN_SYSTEM_GET_VMSTAT:
		error = system_get_vmstat(argument);
		break;
	case KERN_SYSTEM_GET_COMMIT:
		error = system_get_commit(argument);
		break;
	case KERN_SYSTEM_GET_INTERRUPT:
		error = system_get_interrupt(argument);
		break;
	case KERN_SYSTEM_GET_MQUEUE:
		error = system_get_mqueue(argument);
		break;
	case KERN_SYSTEM_GET_RESOURCES:
		error = system_get_resources(argument);
		break;
	case KERN_SYSTEM_DROP_CACHES:
		system_drop_caches();
		error = 0;
		break;
	case KERN_SYSTEM_SHOW_CONSOLE:
		error = system_show_console();
		break;
	case KERN_SYSTEM_CONSOLE_LOG:
		error = system_console_log(argument);
		break;
	case KERN_SYSTEM_GET_PROCESS:
		error = system_get_process(argument);
		break;
	case KERN_SYSTEM_GET_PROCESS_ARGUMENTS:
		error = system_get_process_arguments(argument);
		break;
	case KERN_SYSTEM_GET_PROCESS_MEMORY:
		error = system_get_process_memory(argument);
		break;
	case KERN_SYSTEM_GET_FILE_USAGE:
		error = system_get_file_usage(argument);
		break;
	case KERN_SYSTEM_GET_PROCESS_FILE:
		error = system_get_process_file(argument);
		break;
	case KERN_SYSTEM_GET_PROCESS_LOCK:
		error = system_get_process_lock(argument);
		break;
	case KERN_SYSTEM_SWAP_ADD:
	case KERN_SYSTEM_SWAP_REMOVE:
	case KERN_SYSTEM_GET_SWAP_SOURCE:
		error = system_swap_ioctl(request, argument);
		break;
	case KERN_SYSTEM_FIRMWARE_VARIABLE_GET:
	case KERN_SYSTEM_FIRMWARE_VARIABLE_SET:
	case KERN_SYSTEM_FIRMWARE_VARIABLE_NEXT:
		error = system_firmware_variable(request, argument);
		break;
	case KERN_SYSTEM_HALT:
	case KERN_SYSTEM_POWEROFF:
	case KERN_SYSTEM_REBOOT:
		error = system_stop(request);
		break;
	default:
		/* A request this device does not define is not one it can answer. */
		error = ENOTTY;
		break;
	}

	/* Reports why the handler failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Copies a bounded mount snapshot or its required capacity to the caller. */
static int
system_get_mounts(
	uintptr_t argument)
{
	struct kern_mount_query header;
	struct kern_mount_query *output;
	size_t bytes;
	size_t copy_bytes;
	unsigned count;
	unsigned i;
	int error;
	int copy_error;

	/* Reads and validates the caller's versioned capacity declaration. */
	error = copyin(argument, &header, sizeof(header));
	if (error != 0)
		return error;
	if (header.version != KERN_MOUNT_INFO_VERSION ||
	    header.struct_size != sizeof(header) ||
	    header.capacity > KERN_MOUNT_INFO_MAX)
		return EINVAL;

	/* Rejects reserved input before allocating the bounded output. */
	for (i = 0; i < 4; i++) {
		if (header.reserved[i] != 0)
			return EINVAL;
	}

	bytes = sizeof(header) + header.capacity * sizeof(output->entries[0]);
	output = kern_malloc(bytes);
	if (output == NULL)
		return ENOMEM;

	/* Initializes the result and captures one checked mount-table snapshot. */
	kern_memset(output, 0, bytes);
	output->version = header.version;
	output->struct_size = sizeof(header);
	output->capacity = header.capacity;
	count = 0;
	error = mount_info_snapshot(output->entries, header.capacity, &count);
	output->count = count;

	/* A short capacity returns only the header containing the required count. */
	if (error == 0 || error == ENOSPC) {
		copy_bytes = sizeof(header);
		if (error == 0)
			copy_bytes += count * sizeof(output->entries[0]);
		copy_error = copyout(output, argument, copy_bytes);
		if (copy_error != 0)
			error = copy_error;
	}

	/* Releases the private snapshot without replacing its operation error. */
	kern_free(output);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the boot identifiers and the device and partition counts. */
static int
system_get_info(
	uintptr_t argument)
{
	struct system_info info;
	int error;

	/* Fills the information record. */
	kern_memset(&info, 0, sizeof(info));
	info.boot_bios_id = kern_boot_bios_id();
	info.device_count = kern_boot_device_count();
	info.partition_count = partition_count();

	/* Copies it to the caller. */

	/* Reports why the copy failed. */
	error = copyout(&info, argument, sizeof(info));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Describes one boot device by index. */
static int
system_get_device(
	uintptr_t argument)
{
	const struct kern_boot_device *device;
	struct system_device_info output;
	uint32_t index;
	int error;

	/* Reads the requested index. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;
	index = output.index;

	/* Finds the device. */
	device = kern_boot_device_at(index);
	if (device == NULL)
		return ENOENT;

	/* Describes it. */
	kern_memset(&output, 0, sizeof(output));
	output.index = index;
	output.device_class = device->device_class;
	output.flags = device->flags;
	output.bios_id = device->bios_id;
	output.display_index = device->display_index;
	output.heads = device->heads;
	output.sectors = device->sectors;

	/* Copies the description to the caller. */

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Describes the PCI function at the caller's index. */
static int
system_get_pci_device(
	uintptr_t argument)
{
	struct system_pci_device_info output;
	uint32_t index;
	int error;

	/* Reads the requested index. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;
	index = output.index;

	/* A kernel without PCI has no function at any index. */
	if (drv_pci_system_describe == NULL)
		return ENOENT;

	/* Describes the function. */
	error = drv_pci_system_describe(index, &output);
	if (error != 0)
		return error;

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Describes the interrupt entry at the caller's index. */
static int
system_get_interrupt(
	uintptr_t argument)
{
	struct system_interrupt_info request;
	struct system_interrupt_info output;
	int error;

	/* Reads and validates the request header. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	if (request.version != KERN_SYSTEM_INTERRUPT_VERSION ||
	    request.struct_size != sizeof(request))
		return EINVAL;

	/* Samples one row of the interrupt table. */
	error = kern_irq_get_interrupt(request.index, &output);
	if (error != 0)
		return error;

	/* Copies the answer back outside the table lock. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Describes the named POSIX message queue in the caller's slot. */
static int
system_get_mqueue(
	uintptr_t argument)
{
	struct system_mqueue_info request;
	struct system_mqueue_info output;
	int empty;
	int error;

	/* Reads and validates the request header. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	if (request.version != KERN_SYSTEM_MQUEUE_VERSION ||
	    request.struct_size != sizeof(request) ||
	    request.reserved0 != 0U)
		return EINVAL;

	/* Refuses a reserved word that is not zero. */
	empty = words_are_zero(request.reserved, 4U);
	if (empty == 0)
		return EINVAL;

	/* Samples one slot of the name table. */
	error = posix_mq_describe(request.index, &output);
	if (error != 0)
		return error;

	/* Copies the answer back outside the table lock. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Describes the block device or partition at the caller's index. */
static int
system_get_block(
	uintptr_t argument)
{
	struct system_block_info request;
	struct system_block_info output;
	int error;

	/* Reads the caller's versioned request. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Describes the entry at the requested index. */
	error = block_table_describe(&request, &output);
	if (error != 0)
		return error;

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Describes the USB device at the caller's index. */
static int
system_get_usb_device(
	uintptr_t argument)
{
	struct system_usb_device_info output;
	uint32_t index;
	int error;

	/* Reads the requested index. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;
	index = output.index;

	/* A kernel without USB has no device at any index. */
	if (drv_usb_system_describe == NULL)
		return ENOENT;

	/* Describes the device. */
	error = drv_usb_system_describe(index, &output);
	if (error != 0)
		return error;

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the strict commit's books. */
static int
system_get_commit(
	uintptr_t argument)
{
	struct vm_commit_statistics output;
	struct vm_commit_stats cs;
	uint64_t anonymous;
	int error;

	/* Samples the books. */
	kern_memset(&output, 0, sizeof(output));
	vm_commit_get_stats(&cs);

	/* The locked anonymous pages are in the pinned total, so they leave the anonymous side. */
	anonymous = cs.used_pages - cs.lock_anon_pages;

	/* Assembles the report in bytes. */
	output.version = VM_COMMIT_STATISTICS_VERSION;
	output.swappable_limit = cs.limit_pages * VM_COMMIT_PAGE_SIZE;
	output.swappable_used =
	    (anonymous + cs.pinned_used_pages) * VM_COMMIT_PAGE_SIZE;

	/* What a user can still map: the superuser's reserve and the kernel's share are both out of reach. */
	output.swappable_available =
	    vm_commit_available_pages(cs.limit_pages,
	    cs.root_reserve_t_pages + cs.kernel_share_pages,
	    anonymous, cs.pinned_used_pages) * VM_COMMIT_PAGE_SIZE;
	output.pinned_limit = cs.pinned_limit_pages * VM_COMMIT_PAGE_SIZE;
	output.pinned_used = cs.pinned_used_pages * VM_COMMIT_PAGE_SIZE;
	output.pinned_available =
	    vm_commit_available_pages(cs.pinned_limit_pages,
	    cs.root_reserve_p_pages, 0, cs.pinned_used_pages) *
	    VM_COMMIT_PAGE_SIZE;
	output.kernel_used =
	    cs.pinned_kind_pages[VM_COMMIT_PIN_KERNEL] * VM_COMMIT_PAGE_SIZE;
	output.pin_used =
	    (cs.pinned_kind_pages[VM_COMMIT_PIN_PIN] +
	    cs.pinned_kind_pages[VM_COMMIT_PIN_LOCK]) * VM_COMMIT_PAGE_SIZE;
	output.pages_used =
	    cs.pinned_kind_pages[VM_COMMIT_PIN_PAGES] * VM_COMMIT_PAGE_SIZE;
	output.metadata_used =
	    cs.pinned_kind_pages[VM_COMMIT_PIN_META] * VM_COMMIT_PAGE_SIZE;

	/* The root table of an address space is counted with the page tables. */
	output.page_tables_used =
	    (cs.pinned_kind_pages[VM_COMMIT_PIN_PT] +
	    cs.pinned_kind_pages[VM_COMMIT_PIN_SPACE]) * VM_COMMIT_PAGE_SIZE;
	output.threads_used =
	    cs.pinned_kind_pages[VM_COMMIT_PIN_THREAD] * VM_COMMIT_PAGE_SIZE;
	output.exec_used =
	    cs.pinned_kind_pages[VM_COMMIT_PIN_EXEC] * VM_COMMIT_PAGE_SIZE;
	output.hal_fixed_used =
	    cs.pinned_kind_pages[VM_COMMIT_PIN_HALFIX] * VM_COMMIT_PAGE_SIZE;
	output.free_reserve = cs.reserve_pages * VM_COMMIT_PAGE_SIZE;
	output.working_minimum = cs.working_min_pages * VM_COMMIT_PAGE_SIZE;
	output.root_reserve_swappable =
	    cs.root_reserve_t_pages * VM_COMMIT_PAGE_SIZE;
	output.root_reserve_pinned =
	    cs.root_reserve_p_pages * VM_COMMIT_PAGE_SIZE;
	output.stalls = cs.stalls;
	output.metadata_overruns = cs.meta_overrun;
	output.forced_after_init = cs.forced_after_init;
	output.user_refusals = cs.user_refused;
	output.floor_frame = cs.floor_frame_pages * VM_COMMIT_PAGE_SIZE;

	/* The I/O tokens and the kernel floor are not in the kernel yet, so their fields stay zero. */

	/* Copies the report to the caller. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the physical, heap, virtual memory, and swap statistics. */
static int
system_get_vmstat(
	uintptr_t argument)
{
	struct vm_statistics output;
	struct kern_memstat hs;
	struct kern_memory_stats ks;
	struct vm_reclaim_stats vs;
	struct vm_commit_stats cs;
	struct swap_backend *swap;
	uint64_t anonymous;
	uint32_t swap_total;
	uint32_t swap_free;
	int error;

	swap = swap_system_backend();
	swap_total = 0;
	swap_free = 0;

	/* Samples every statistics source. */
	kern_memset(&output, 0, sizeof(output));
	kern_memstat(&hs);
	kern_memory_get_stats(&ks);
	vm_reclaim_get_stats(&vs);
	vm_commit_get_stats(&cs);
	if (swap != NULL)
		(void)swap_get_stats(swap, &swap_total, &swap_free);

	/* Assembles the report. */
	output.physical_total = hs.physical_total;
	output.physical_reserved = hs.physical_reserved;
	output.physical_allocated = hs.physical_allocated;
	output.physical_free = hs.physical_free;
	output.image = ks.image_bytes;
	output.heap_fixed = ks.heap_fixed;
	output.heap_current = ks.heap_current;
	output.heap_peak = ks.heap_peak;
	output.heap_largest_free = ks.heap_largest_free;
	output.heap_largest_failed = ks.heap_largest_failed;
	output.kern_tasks = hs.task_count;
	output.kern_task_stack_bytes = hs.task_stack_bytes;
	output.kern_spaces = hs.space_count;
	output.kern_page_tables = hs.page_table_count;
	output.vm_resident = vs.resident;
	output.vm_anonymous = vs.anonymous_resident;
	output.vm_file = vs.file_resident;
	output.vm_wired = vs.wired;
	output.vm_busy = vs.busy;
	output.vm_dirty = vs.dirty;
	output.vm_clean = vs.clean;
	output.vm_swapped = vs.swapped;
	output.vm_faults = vs.faults;
	output.vm_page_in = vs.page_ins;
	output.vm_page_out = vs.page_outs;
	output.vm_reclaims = vs.reclaims;
	output.vm_io_errors = vs.io_errors;
	output.swap_total = swap_total;
	output.swap_free = swap_free;
	output.swap_extents = swap_fat_extent_count();
	output.vm_commit_limit = cs.limit_pages * VM_COMMIT_PAGE_SIZE;
	output.vm_commit_used = cs.used_pages * VM_COMMIT_PAGE_SIZE;

	/* The room a user has left: it leaves the reserve and the kernel's share out, and counts the locked anonymous pages once. */
	anonymous = cs.used_pages - cs.lock_anon_pages;
	output.vm_commit_available =
	    vm_commit_available_pages(cs.limit_pages,
	    cs.root_reserve_t_pages + cs.kernel_share_pages,
	    anonymous, cs.pinned_used_pages) * VM_COMMIT_PAGE_SIZE;

	/* Copies the report to the caller. */

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the kernel resource accounting snapshot. */
static int
system_get_resources(
	uintptr_t argument)
{
	struct system_resource_info output;
	int error;

	/* Takes the snapshot and copies it to the caller. */
	kern_resource_snapshot(&output);

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Drops every idle cache object, so a resource count taken next has no cache in it. */
static void
system_drop_caches(
	void)
{
	unsigned dropped;

	/* Drains in bounded passes until a pass evicts nothing. */
	do {
		dropped = vm_object_cache_drain(NULL);
	} while (dropped != 0);
}

/*
 * Gives the screen back to the text console when the graphical login could
 * not start: a quiet log is drawn again and a quiet boot's logo goes; a hold
 * of the log stays.  Only root may ask.
 */
static int
system_show_console(
	void)
{
	struct ucred *credential;
	int superuser;
	int quiet;

	/* Refuses a caller that is not root. */
	credential = cred_current_ref();
	superuser = cred_is_superuser(credential);
	cred_release(credential);
	if (!superuser)
		return EPERM;

	/* Notes whether the log was kept off the console until now (kmsg=quiet). */
	quiet = kern_log_quiet();

	/*
	 * The display core is asked to give the display back to the console when
	 * no display lease is held and the display drivers agree.  It answers
	 * EBUSY when it does not, which leaves the console where it is: the
	 * reveal below then only has an effect where the console draws.
	 */
	(void)kern_text_return();

	/* A quiet log is loud again, and the console draws what it kept, over the logo. */
	kern_text_reveal_screen();

	/* The first line the console shows again says why. */
	kern_logf("system: the console is shown again (pid %d asked; the log was %s)\n",
		  (int)curthread->proc->pid,
		  quiet ? "quiet" : "shown");

	/* Succeeded: the screen is the console's again. */
	return 0;
}

/*
 * Keeps the kernel's messages off the console, or writes them there again.
 * Only root may ask.
 */
static int
system_console_log(
	uintptr_t argument)
{
	struct ucred *credential;
	uint32_t value;
	uint64_t now;
	unsigned attempts;
	int superuser;
	int settled;
	int hold;
	int error;

	/* Refuses a caller that is not root, before the value is read. */
	credential = cred_current_ref();
	superuser = cred_is_superuser(credential);
	cred_release(credential);
	if (!superuser)
		return EPERM;

	/* Reads the value asked for. */
	error = copyin(argument, &value, sizeof(value));
	if (error != 0)
		return error;

	/* Only off and on are known. */
	if (value != KERN_SYSTEM_CONSOLE_LOG_OFF && value != KERN_SYSTEM_CONSOLE_LOG_ON)
		return EINVAL;

	/* Sets the hold; off holds the log off the console. */
	hold = 0;
	if (value == KERN_SYSTEM_CONSOLE_LOG_OFF)
		hold = 1;
	settled = kern_log_hold_console(hold);

	/*
	 * A record may still be drawing: a thread preempted on this CPU while it
	 * draws one cannot be waited for by spinning.  Lets it run, a tick at a
	 * time, for a while; the hold stands either way.
	 */
	for (attempts = 0; attempts < SYSTEM_CONSOLE_LOG_WAITS; attempts++) {
		if (settled)
			break;

		/* Sleeps one tick, then looks again. */
		now = clock_ticks();
		kern_thread_sleep_until(now + 1U);
		settled = kern_log_hold_console(hold);
	}

	/* Succeeded: the kernel's messages are where the caller asked. */
	return 0;
}

/*
 * Tells whether a thread can run, sleeps, or is gone, from its scheduling
 * state.
 *
 * The state is read once without the scheduler's lock, as thread_wait() reads
 * it; a value that is already out of date is a valid snapshot.  The idle
 * threads are never counted: they always run and say nothing of a process.
 * The caller holds the lock of the process the thread belongs to.
 */
static unsigned
system_thread_class(
	struct thread *thread)
{
	unsigned state;

	/* A kernel idle thread is not a thread of work. */
	if ((thread->flags & THREAD_FLAG_IDLE) != 0U)
		return WAIT_THREAD_GONE;

	/* Reads the state once. */
	state = atomic_raw_load_acquire((volatile unsigned *)&thread->state);

	/* Ready or running: the thread can run. */
	if (state == THREAD_RUNNABLE ||
	    state == THREAD_RUNNING)
		return WAIT_THREAD_RUNS;

	/* Asleep in the kernel. */
	if (state == THREAD_SLEEPING)
		return WAIT_THREAD_SLEEPS;

	/* Not started yet, ended, joined or not, or on the way out: not counted. */
	return WAIT_THREAD_GONE;
}

/* Describes the first process at or after a process identifier. */
static int
system_get_process(
	uintptr_t argument)
{
	struct process_info output;
	struct process *process;
	struct vmspace *vmspace;
	struct ucred *caller_credential;
	struct ucred *target_credential;
	struct thread *thread;
	struct wait_summary waiting;
	uint64_t cpu_counts;
	uint64_t cpu_units;
	unsigned long irq;
	bool counted;
	int error;

	/* Reads the cursor. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;

	/* Finds the process. */
	process = process_find_next_ref(output.pid);
	if (process == NULL)
		return ENOENT;

	/* Samples the process under its lock; the cleared record reads zero. */
	caller_credential = cred_process_ref(curthread->proc);
	target_credential = cred_process_ref(process);
	kern_memset(&output, 0, sizeof(output));
	irq = spin_lock_irqsave(&process->lock);

	output.pid = process->pid;
	if (target_credential != NULL) {
		output.uid = target_credential->euid;
		output.gid = target_credential->egid;
	}

	output.state = process->state;
	output.process_group = process->pgrp;
	output.session = process->session;
	output.nice_value = process->nice_value;
	if (process->controlling_tty != NULL) {
		output.has_controlling_terminal =
		    tty_device_number(process->controlling_tty);

		/* A terminal with no device number still counts as one. */
		if (output.has_controlling_terminal == 0U)
			output.has_controlling_terminal = 1U;
	}

	/*
	 * CPU time leaves in the fixed unit of the ABI, not in kernel ticks.  The
	 * total comes from the counts of the switches, and from the ticks on a
	 * machine with no counter.
	 */
	cpu_counts = process_cpu_counts_locked(process);
	counted = kern_clock_counts_to_rate(cpu_counts, KERN_PROCESS_TIMES_HZ, &cpu_units);
	if (counted) {
		output.cpu_ticks = cpu_units;
	} else {
		output.cpu_ticks = kern_ticks_to_rate(process->cpu_ticks,
		    KERN_PROCESS_TIMES_HZ);
	}
	output.user_ticks = kern_ticks_to_rate(process->user_ticks,
	    KERN_PROCESS_TIMES_HZ);
	output.system_ticks = kern_ticks_to_rate(process->system_ticks,
	    KERN_PROCESS_TIMES_HZ);
	kern_memcpy(output.command, process->command,
	       sizeof(output.command));
	output.command[sizeof(output.command) - 1U] = '\0';

	/* Sums where the threads sleep, which only the process lock keeps stable. */
	wait_summary_init(&waiting);
	for (thread = process->threads; thread != NULL;
	     thread = thread->proc_next)
		wait_summary_add_thread(&waiting, system_thread_class(thread),
		    thread->wait_pc, thread->wait_interruptible,
		    thread->wait_name);

	spin_unlock_irqrestore(&process->lock, irq);

	/*
	 * The threads that can run or sleep, and how many sleep, are public;
	 * where and how they sleep is root's.
	 */
	output.threads = waiting.live;
	output.sleeping_threads = waiting.sleeping;
	if (caller_credential != NULL &&
	    caller_credential->euid == 0) {
		output.wait_pc = waiting.first_pc;
		output.uninterruptible_threads = waiting.uninterruptible;
		kern_memcpy(output.wait_name, waiting.first_name,
		       sizeof(output.wait_name));
	}

	/* Hides the controlling terminal from a caller with another identity. */
	if (caller_credential == NULL ||
	    target_credential == NULL ||
	    (caller_credential->euid != 0 &&
	     caller_credential->euid != target_credential->euid)) {
		output.has_controlling_terminal = 0;
	}

	cred_release(target_credential);
	cred_release(caller_credential);

	/* Adds the parent and the mapped virtual size. */
	output.ppid = process_parent_pid(process);
	output.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	output.struct_size = sizeof(output);
	vmspace = process_vmspace_ref(process);
	if (vmspace != NULL) {
		rwlock_rlock(&vmspace->lock);
		output.virtual_bytes = vmspace->mapped_virtual_bytes;
		rwlock_runlock(&vmspace->lock);
		vmspace_put(vmspace);
	}

	process_release(process);

	/* Copies the description to the caller. */

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Halts, turns off or reboots the machine for init, once the shutdown is
 * prepared.
 *
 * Only init may ask.  It first claims the one way of stopping the
 * machine, which the thermal guard may hold already (EBUSY: the guard is
 * cutting the power).  During the thermal emergency every request is a
 * power-off, and one that fails halts the machine here rather than going
 * back to init.  A preparation that fails is returned, so init tries again.
 *
 * A stop that cannot be carried out (the preparation fails, or the power
 * cannot be cut, in the emergency too) shows the text console, which a quiet
 * boot keeps undrawn, so what is written about it from then on can be read.
 */
static int
system_stop(
	unsigned long request)
{
	const char *what;
	int error;
#if CONFIG_KERN_THERMAL
	bool emergency;
#endif

	/* Only init may stop the machine. */
	if (curthread->proc->pid != 1)
		return EPERM;

#if CONFIG_KERN_THERMAL
	/* Takes the one way of stopping the machine, unless the thermal guard has it. */
	error = kern_thermal_shutdown_claim();
	if (error != 0)
		return error;

	/* During the thermal emergency the power goes off whatever init asked. */
	emergency = kern_thermal_emergency_active();
	if (emergency && request != KERN_SYSTEM_POWEROFF) {
		kern_logf("system: thermal emergency: turning the power off instead\n");
		request = KERN_SYSTEM_POWEROFF;
	}
#endif

	/* Names the request for the log. */
	what = "halt";
	if (request == KERN_SYSTEM_POWEROFF)
		what = "power-off";
	else if (request == KERN_SYSTEM_REBOOT)
		what = "reboot";

	/* Writes the volumes out and stops the devices. */
	error = system_shutdown_prepare();
	if (error != 0) {
		/* The machine stays up with data unwritten: the console tells it from now on, even after a quiet boot. */
		kern_text_reveal();

		/* Says why the request was not taken. */
		kern_logf("system: the %s was not taken: the shutdown preparation failed (error %d)\n", what, error);
		shutdown_limit_retry();
		return error;
	}

	/* A halt and a reboot do not return. */
	if (request == KERN_SYSTEM_HALT)
		kern_platform_halt();
	if (request == KERN_SYSTEM_REBOOT)
		kern_platform_reboot();

	/* A power-off returns only when the platform could not cut its power. */
	error = kern_platform_poweroff();
	if (error != 0) {
		/* The machine is halted next, here or by init: the console shows why, even after a quiet boot. */
		kern_text_reveal();

#if CONFIG_KERN_THERMAL
		/* In the emergency the machine halts at once rather than waiting for init. */
		if (emergency) {
			kern_logf("system: the power-off failed (error %d); halting\n", error);
			kern_platform_halt();
		}
#endif

		/* A platform that could not cut its power answers EOPNOTSUPP, so that init halts it. */
		kern_logf("system: the power-off failed (error %d); halting instead\n", error);
		return EOPNOTSUPP;
	}

	/* Succeeded: the platform reported no error. */
	return 0;
}

/*
 * Gives one process's command line: the line exec gave it, or
 * the title it set instead (setproctitle), empty for a caller of another
 * identity.  ENOENT when no process has the pid.
 */
static int
system_get_process_arguments(
	uintptr_t argument)
{
	struct system_process_arguments output;
	struct process *process;
	struct ucred *caller_credential;
	struct ucred *target_credential;
	unsigned long irq;
	int32_t pid;
	int titled;
	int error;

	/* Reads the pid asked for. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;
	pid = output.pid;

	/* Finds the process. */
	process = process_find_ref(pid);
	if (process == NULL)
		return ENOENT;

	/* Copies the line under the process's lock: a title set since exec stands for it. */
	caller_credential = cred_process_ref(curthread->proc);
	target_credential = cred_process_ref(process);
	kern_memset(&output, 0, sizeof(output));
	irq = spin_lock_irqsave(&process->lock);
	titled = kern_strcmp(process->command, process->command_initial) != 0;
	if (titled) {
		kern_memcpy(output.arguments, process->command, sizeof(process->command));
	} else {
		kern_memcpy(output.arguments, process->arguments, sizeof(output.arguments));
	}

	/* The line ends within its field. */
	output.arguments[sizeof(output.arguments) - 1U] = '\0';
	spin_unlock_irqrestore(&process->lock, irq);

	/* Hides the line from a caller with another identity, as the command is. */
	if (caller_credential == NULL ||
	    target_credential == NULL ||
	    (caller_credential->euid != 0 &&
	     caller_credential->euid != target_credential->euid))
		output.arguments[0] = '\0';
	cred_release(target_credential);
	cred_release(caller_credential);
	process_release(process);

	/* The answer's pid, version and size. */
	output.pid = pid;
	output.version = KERN_SYSTEM_PROCESS_ARGUMENTS_VERSION;
	output.struct_size = sizeof(output);

	/* Gives the caller the line. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the process's command line. */
	return 0;
}

/* Gives the memory one process uses. */
static int
system_get_process_memory(
	uintptr_t argument)
{
	struct system_process_memory query;
	struct system_process_memory output;
	struct vm_memory_usage usage;
	struct kern_gpu_memory gpu;
	struct process *process;
	struct vmspace *vmspace;
	uint32_t valid;
	int detail;
	int known;
	int error;

	/* Reads and validates the query. */
	error = copyin(argument, &query, sizeof(query));
	if (error != 0)
		return error;
	if (query.version != KERN_SYSTEM_PROCESS_MEMORY_VERSION ||
	    query.struct_size != sizeof(query) ||
	    (query.flags & ~KERN_SYSTEM_PROCESS_MEMORY_DETAIL) != 0)
		return EINVAL;

	/* Finds the process. */
	process = process_find_ref(query.pid);
	if (process == NULL)
		return ENOENT;

	/* The walk of the pages is for root and for the process's own user. */
	detail = 0;
	if ((query.flags & KERN_SYSTEM_PROCESS_MEMORY_DETAIL) != 0)
		detail = process_same_user(process);

	/* Measures its address space, or reads the counts it keeps; one without a space has none. */
	error = 0;
	kern_memset(&usage, 0, sizeof(usage));
	vmspace = process_vmspace_ref(process);
	if (vmspace != NULL) {
		if (detail)
			error = vmspace_memory_measure(vmspace, &usage);
		else
			vmspace_memory_counts(vmspace, &usage);
		vmspace_put(vmspace);
	}
	process_release(process);
	if (error != 0)
		return error;

	/* Tells which fields the answer has. */
	valid = KERN_SYSTEM_PROCESS_MEMORY_HAS_RESIDENT;
	if (detail)
		valid |= KERN_SYSTEM_PROCESS_MEMORY_HAS_DETAIL;

	/* Adds what the GPUs hold for the process, when their drivers tell. */
	known = kern_gpu_memory_read(query.pid, &gpu);
	if (known)
		valid |= KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU;

	/* Fills the answer. */
	kern_memset(&output, 0, sizeof(output));
	output.pid = query.pid;
	output.version = KERN_SYSTEM_PROCESS_MEMORY_VERSION;
	output.struct_size = sizeof(output);
	output.valid = valid;
	output.resident = usage.resident;
	output.shared = usage.shared;
	output.proportional = usage.proportional;
	output.unique = usage.unique;
	output.swapped = usage.swapped;
	output.gpu_system = gpu.system_bytes;
	output.gpu_local = gpu.local_bytes;
	output.gpu_imported = gpu.imported_bytes;

	/* Gives the caller the answer. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the process's memory. */
	return 0;
}

/* Tells whether the caller is root or has the user of a process. */
static int
process_same_user(
	struct process *process)
{
	struct ucred *caller;
	struct ucred *target;
	int same;

	/* Compares the two users; a process without one is no one's. */
	caller = cred_process_ref(curthread->proc);
	target = cred_process_ref(process);
	same = 0;
	if (caller != NULL && target != NULL) {
		if (caller->euid == 0 || caller->euid == target->euid)
			same = 1;
	}

	/* Gives both back. */
	cred_release(target);
	cred_release(caller);

	/* 1 for root and for the same user. */
	return same;
}

/* Finds the next process that uses a path or a mount. */
static int
system_get_file_usage(
	uintptr_t argument)
{
	struct system_file_usage output;
	struct process *process;
	struct ucred *credential;
	struct ucred *caller_credential;
	struct path target;
	unsigned flags;
	int error;

	/* Reads and validates the query. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;

	if (output.version != KERN_SYSTEM_FILE_USAGE_VERSION ||
	    output.struct_size != sizeof(output) ||
	    (output.query_flags &
	     ~KERN_SYSTEM_FILE_USAGE_QUERY_MOUNT) != 0)
		return EINVAL;

	output.path[sizeof(output.path) - 1U] = '\0';
	if (output.path[0] == '\0')
		return EINVAL;

	/* Resolves the queried path. */
	path_init(&target);
	error = namei_path_at(curthread->proc->cwdi, output.path, &target);
	if (error != 0)
		return error;

	/* Scans the processes after the cursor for one that uses the path. */
	caller_credential = cred_process_ref(curthread->proc);
	for (;;) {
		process = process_find_next_ref(output.cursor_pid);
		if (process == NULL) {
			cred_release(caller_credential);
			path_release(&target);
			return ENOENT;
		}

		/* Only a process the caller may inspect is examined. */
		credential = cred_process_ref(process);
		if (caller_credential != NULL &&
		    credential != NULL &&
		    (caller_credential->euid == 0 ||
		     caller_credential->euid == credential->euid))
			flags = system_process_file_usage(
			    process, &target, output.query_flags);
		else
			flags = 0;
		cred_release(credential);
		if (flags != 0)
			break;
		output.cursor_pid = process->pid;
		process_release(process);
	}

	/* Describes the user found. */
	kern_memset(output.reserved, 0, sizeof(output.reserved));
	output.reserved0 = 0;
	output.pid = process->pid;
	output.cursor_pid = process->pid;
	output.usage_flags = flags;

	credential = cred_process_ref(process);
	if (credential != NULL)
		output.uid = credential->euid;
	else
		output.uid = 0;

	cred_release(credential);
	process_release(process);
	cred_release(caller_credential);
	path_release(&target);

	/* Copies the description to the caller. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Forwards a swap control request with the caller's privilege. */
static int
system_swap_ioctl(
	unsigned long request,
	uintptr_t argument)
{
	struct ucred *credential;
	int superuser;
	int error;

	/* Samples the caller's privilege. */
	credential = cred_current_ref();
	superuser = cred_is_superuser(credential);
	cred_release(credential);

	/* Forwards the request to the swap device. */
	error = system_swap_device_ioctl(request, argument, superuser);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports how one process uses a path: directories, descriptors, mappings. */
static unsigned
system_process_file_usage(
	struct process *process,
	const struct path *target,
	unsigned query_flags)
{
	struct cwdinfo *cwdi;
	struct filedesc *files;
	struct vmspace *vmspace;
	struct vm_region *region;
	struct file *candidate;
	unsigned flags;
	unsigned long irq;
	int descriptor;
	unsigned socket_match;
	unsigned region_socket_match;

	cwdi = NULL;
	files = NULL;
	flags = 0;

	/* Retains the directory and descriptor tables under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	if (process->cwdi != NULL) {
		cwdi = process->cwdi;
		cwdinfo_retain(cwdi);
	}

	if (process->fd != NULL) {
		files = process->fd;
		filedesc_ref(files);
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Checks the working and root directories. */
	if (cwdi != NULL) {
		irq = spin_lock_irqsave(&cwdi->lock);
		if (system_path_matches(&cwdi->cwd, target, query_flags))
			flags |= KERN_SYSTEM_FILE_USAGE_CWD;
		if (system_path_matches(&cwdi->root, target, query_flags))
			flags |= KERN_SYSTEM_FILE_USAGE_ROOT;
		spin_unlock_irqrestore(&cwdi->lock, irq);
		cwdinfo_release(cwdi);
	}

	/* Checks every open descriptor, telling bound sockets apart. */
	if (files != NULL) {
		for (descriptor = 0; descriptor < KERN_OPEN_MAX; descriptor++) {
			candidate = filedesc_get_ref(files, descriptor);
			socket_match = 0;
			if (system_file_matches(candidate, target, query_flags,
						&socket_match)) {
				if (socket_match)
					flags |= KERN_SYSTEM_FILE_USAGE_SOCKET;
				else
					flags |= KERN_SYSTEM_FILE_USAGE_OPEN;
			}

			if (candidate != NULL)
				(void)file_close(candidate);
		}

		filedesc_destroy(files);
	}

	/* Checks every mapped file, telling executable mappings apart. */
	vmspace = process_vmspace_ref(process);
	if (vmspace != NULL) {
		rwlock_rlock(&vmspace->lock);
		for (region = vmspace->regions; region != NULL;
		     region = region->next) {
			region_socket_match = 0;
			if (!system_file_matches(region->file, target,
						 query_flags, &region_socket_match))
				continue;
			if ((region->prot & KERN_PROT_EXEC) != 0)
				flags |= KERN_SYSTEM_FILE_USAGE_EXECUTABLE;
			else
				flags |= KERN_SYSTEM_FILE_USAGE_MAPPED;
		}

		rwlock_runlock(&vmspace->lock);
		vmspace_put(vmspace);
	}

	/* Reports the usage flags. */
	return flags;
}

/* Tests whether an open file refers to the target path or mount. */
static int
system_file_matches(
	struct file *candidate,
	const struct path *target,
	unsigned query_flags,
	unsigned *socket_match)
{
	struct socket *socket;

	/* A missing file matches nothing. */
	if (candidate == NULL)
		return 0;

	/* The file's own path may match. */
	if (system_path_matches(&candidate->f_path, target, query_flags))
		return 1;

	/* For a path query the backing or mapped inode may match. */
	if ((query_flags & KERN_SYSTEM_FILE_USAGE_QUERY_MOUNT) == 0 &&
	    (candidate->f_inode == target->p_inode ||
	     candidate->f_vm_inode == target->p_inode))
		return 1;

	/* A socket bound to the path matches as a socket. */
	socket = socket_from_file(candidate);
	if (socket != NULL && unix_socket_bound_path_matches(socket, target)) {
		*socket_match = 1;
		return 1;
	}

	/* Reports no match. */
	return 0;
}

/* Tests whether a path refers to the target path or mount. */
static int
system_path_matches(
	const struct path *candidate,
	const struct path *target,
	unsigned query_flags)
{
	int equal;

	/* An empty path matches nothing. */
	if (candidate == NULL || candidate->p_inode == NULL)
		return 0;

	/* A mount query matches any path on the target's mount. */
	if ((query_flags & KERN_SYSTEM_FILE_USAGE_QUERY_MOUNT) != 0) {
		if (candidate->p_mount == target->p_mount)
			return 1;
		return 0;
	}

	/* A path query needs the same path. */
	equal = path_equal(candidate, target);

	/* Reports the path comparison. */
	return equal;
}

/* Tests whether every word of a reserved area is zero. */
static int
words_are_zero(
	const uint32_t *words,
	size_t count)
{
	/* Rejects the first nonzero word. */
	while (count != 0) {
		if (*words != 0)
			return 0;
		words++;
		count--;
	}

	/* Reports an all-zero area. */
	return 1;
}

/* Tests whether a fixed buffer holds a nonempty terminated string. */
static int
bounded_string_valid(
	const char *text,
	size_t capacity)
{
	/* An empty buffer or an empty string is invalid. */
	if (capacity == 0)
		return 0;
	if (text[0] == '\0')
		return 0;

	/* The terminator must lie inside the buffer. */
	if (kern_memchr(text, '\0', capacity) == NULL)
		return 0;

	/* Reports a valid string. */
	return 1;
}

/* Validates the layout and contents of a swap control request. */
static int
control_valid(
	const struct system_swap_control *control)
{
	/* The versioned layout must match exactly. */
	if (control->version != KERN_SYSTEM_SWAP_VERSION)
		return 0;
	if (control->struct_size != sizeof(*control))
		return 0;

	/* No flag or reserved field may be set. */
	if (control->flags != 0)
		return 0;
	if (control->reserved0 != 0)
		return 0;
	if (!words_are_zero(control->reserved,
	    sizeof(control->reserved) / sizeof(control->reserved[0])))
		return 0;

	/* The source must be a terminated string. */
	if (!bounded_string_valid(control->source, sizeof(control->source)))
		return 0;

	/* Reports a valid request. */
	return 1;
}

/* Validates the layout and contents of a swap source query. */
static int
query_valid(
	const struct system_swap_source_info *query)
{
	/* The versioned layout must match exactly. */
	if (query->version != KERN_SYSTEM_SWAP_VERSION)
		return 0;
	if (query->struct_size != sizeof(*query))
		return 0;

	/* No flag or reserved field may be set. */
	if (query->flags != 0)
		return 0;
	if (!words_are_zero(query->reserved,
	    sizeof(query->reserved) / sizeof(query->reserved[0])))
		return 0;

	/* The source identifier must exist. */
	if (query->source_id >= KERN_SYSTEM_SWAP_SOURCE_COUNT)
		return 0;

	/* Reports a valid query. */
	return 1;
}

/* Maps a kernel swap source state onto the public state vocabulary. */
static int
map_source_state(
	uint32_t state,
	uint32_t *mapped)
{
	/* Rejects a missing result. */
	if (mapped == NULL)
		return EINVAL;

	/* Folds the kernel states into the three public ones. */
	switch (state) {
	case SWAP_SOURCE_STATE_INACTIVE:
	case SWAP_SOURCE_STATE_PREPARED:
		*mapped = KERN_SYSTEM_SWAP_STATE_INACTIVE;
		return 0;
	case SWAP_SOURCE_STATE_ACTIVE:
		*mapped = KERN_SYSTEM_SWAP_STATE_ACTIVE;
		return 0;
	case SWAP_SOURCE_STATE_DRAINING:
	case SWAP_SOURCE_STATE_REMOVING:
		*mapped = KERN_SYSTEM_SWAP_STATE_DRAINING;
		return 0;
	default:
		break;
	}

	/* Reports a kernel state without a public counterpart. */
	return EIO;
}

/* Handles a swap add or remove request. */
static int
control_ioctl(
	unsigned long request,
	uintptr_t argument,
	int superuser)
{
	struct system_swap_control control;
	int error;

	/* Copies the request in and validates it. */
	error = copyin(argument, &control, sizeof(control));
	if (error != 0)
		return error;
	if (!control_valid(&control))
		return EINVAL;

	/* Rejects an unprivileged caller. */
	if (!superuser)
		return EPERM;

	/* Performs the requested change. */
	if (request == KERN_SYSTEM_SWAP_ADD)
		error = kern_swap_control_add(control.source);
	else
		error = kern_swap_control_remove(control.source);

	/* Reports why the change failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Handles a swap source query. */
static int
get_source_ioctl(
	uintptr_t argument)
{
	struct system_swap_source_info output;
	struct kern_swap_control_source_info snapshot;
	uint32_t source_id;
	int error;

	/* Copies the query in and validates it. */
	error = copyin(argument, &output, sizeof(output));
	if (error != 0)
		return error;
	if (!query_valid(&output))
		return EINVAL;
	source_id = output.source_id;

	/* Snapshots the source. */
	kern_memset(&snapshot, 0, sizeof(snapshot));
	error = kern_swap_control_get(source_id, &snapshot);
	if (error != 0)
		return error;

	/* Rejects a snapshot that contradicts itself. */
	if (snapshot.source_id != source_id ||
	    snapshot.used_pages > snapshot.total_pages)
		return EIO;

	/* Renders the snapshot in the public layout. */
	kern_memset(&output, 0, sizeof(output));
	output.version = KERN_SYSTEM_SWAP_VERSION;
	output.struct_size = sizeof(output);
	output.source_id = source_id;
	error = map_source_state(snapshot.state, &output.state);
	if (error != 0)
		return error;
	output.header_version = snapshot.header_version;
	output.total_pages = snapshot.total_pages;
	output.used_pages = snapshot.used_pages;
	kern_memcpy(output.uuid, snapshot.uuid, sizeof(output.uuid));
	kern_memcpy(output.label, snapshot.label, sizeof(output.label));
	output.label[sizeof(output.label) - 1U] = '\0';
	kern_memcpy(output.source, snapshot.source, sizeof(output.source));
	output.source[sizeof(output.source) - 1U] = '\0';

	/* Copies the answer out. */

	/* Reports why the copy failed. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
