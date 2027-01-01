/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB Mass Storage Bulk-Only Transport and minimal SCSI disk driver
 */

#include <drivers/usb/usb-storage.h>
#include <drivers/usb/usb-storage-bot.h>
#include <drivers/usb/usb-storage-scsi.h>
#include <drivers/usb/usb-storage-removal.h>
#include <drivers/usb/usb-storage-media.h>
#include <drivers/usb/usb-storage-sched.h>
#include <drivers/usb/usb.h>
#include <uapi/errno.h>
#include <drivers/kapi/disk.h>
#include <uapi/sysctl.h>
#include <drivers/kapi/partition.h>
#include <drivers/kapi/vfs.h>
#include <drivers/kapi/io-stats.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/waitq.h>
#include <drivers/kapi/thread.h>
#include "drivers/kapi/klog.h"
#include "drivers/kapi/kmem.h"
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/sched-priority.h>

#define USB_MASS_STORAGE_CLASS		0x08U
#define USB_MASS_STORAGE_SCSI		0x06U
#define USB_MASS_STORAGE_BULK_ONLY	0x50U
#define USB_MASS_STORAGE_RESET		0xffU
#define USB_MASS_STORAGE_GET_MAX_LUN	0xfeU

/* The highest LUN a Bulk-Only device may report (a 4-bit field of the CBW). */
#define USB_MASS_STORAGE_LUN_MAX	15U

/*
 * The room for the serial number string, NUL included.  It is wider than the
 * disk's field so that a long serial is cut there rather than refused.
 */
#define USB_STORAGE_SERIAL_MAX		128U

#define BOT_CBW_SIGNATURE		0x43425355U
#define BOT_CSW_SIGNATURE		0x53425355U
#define BOT_DIRECTION_IN		0x80U
/*
 * Timeouts of one BOT stage (the CBW, the data or the CSW transfer).  A
 * device returns the CSW only when the command itself is done, so the CSW
 * stage waits for the whole command: the SCSI disk convention of 30 s per
 * command applies, and SYNCHRONIZE CACHE gets 60 s because writing back the
 * device's cache (for an emulated disk, fdatasync of the host image) can
 * take many seconds.
 */
#define BOT_TIMEOUT_MS			30000U
#define BOT_FLUSH_TIMEOUT_MS		60000U

/* The reply that is asked for with the caching page alone, in bytes. */
#define MODE_CACHE_BYTES		64U
#define STORAGE_CONTROL_POLL_MS		1000U
#define STORAGE_CONTROL_STOP_MS		20000U

/* How many times a partition table that cannot be read is tried. */
#define STORAGE_TABLE_TRIES		3U

#define SCSI_TEST_UNIT_READY		0x00U
#define SCSI_REQUEST_SENSE		0x03U
#define SCSI_INQUIRY			0x12U
#define SCSI_READ_CAPACITY_10		0x25U
#define SCSI_READ_10			0x28U
#define SCSI_SYNCHRONIZE_CACHE_10	0x35U

struct bot_cbw {
	uint8_t signature[4];
	uint8_t tag[4];
	uint8_t transfer_length[4];
	uint8_t flags;
	uint8_t lun;
	uint8_t command_length;
	uint8_t command[16];
} __attribute__((packed));

struct bot_csw {
	uint8_t signature[4];
	uint8_t tag[4];
	uint8_t residue[4];
	uint8_t status;
} __attribute__((packed));

struct storage_read_checkpoint {
	uint32_t lba;
	uint16_t blocks;
};

/* How many transfers of one traced command are kept: the CBW, the data and the CSW. */
#define STORAGE_TRACE_STAGES	3U

/*
 * The times of one mass storage command while hw.usb.trace has
 * HW_USB_TRACE_STORAGE: when the request arrived, when it got the device,
 * and for each of its first transfers the USB core's times and when the
 * waiting thread saw the end.  Kept in the device's state under its lock
 * for the command running; active is 0 between traced commands.
 */
struct storage_trace {
	unsigned active;
	unsigned stages;
	uint64_t arrived_ns;
	uint64_t locked_ns;
	struct drv_usb_urb_trace stage[STORAGE_TRACE_STAGES];
	uint64_t returned_ns[STORAGE_TRACE_STAGES];
};

enum storage_media_state {
	STORAGE_ONLINE,
	STORAGE_RECONFIGURE,
	STORAGE_REVALIDATE,
	STORAGE_ABSENT,
	STORAGE_FAILED
};

struct usb_storage {
	struct drv_usb_interface *interface;
	struct drv_usb_device *device;
	struct drv_usb_endpoint *bulk_in;
	struct drv_usb_endpoint *bulk_out;
	struct drv_usb_urb *control_urb;
	struct drv_usb_urb *bulk_in_urb;
	struct drv_usb_urb *bulk_out_urb;
	struct disk *disk;
	struct mutex lock;
	struct mutex control_lock;
	/*
	 * Orders the commands waiting for lock: reads go before writes, and
	 * one write at a time.  sched_lock guards sched, and sched_wait is
	 * where a write sleeps.  See storage_sched_enter().
	 */
	struct spinlock sched_lock;
	struct wait_queue sched_wait;
	struct drv_usb_storage_sched sched;
	struct thread *control_worker;
	volatile unsigned control_ready;
	volatile unsigned control_stopping;
	/* The answer to INQUIRY of the last successful probe, which names the disk. */
	uint8_t inquiry[36];
	/* The device's serial number string, "" when it has none or cannot be read; read once at attach. */
	char serial[USB_STORAGE_SERIAL_MAX];
	uint32_t next_tag;
	uint32_t block_size;
	size_t transfer_size;
	uint64_t block_count;
	uint8_t lun;
	/*
	 * The highest LUN the device reported at attach (GET MAX LUN), or 0.
	 * Every probe pass tries LUN 0 up to it and keeps the first with a
	 * medium in lun; it does not change after attach.
	 */
	uint8_t maximum_lun;
	uint8_t write_protected;
	uint8_t cache_known;
	uint8_t write_cache_enabled;
	uint8_t dpofua;
	int flush_error;
	int transport_error;
	/* The error of the last command that could not be sent, or 0, and how often it came again. */
	int unsent_error;
	unsigned unsent_repeats;
	enum storage_media_state media_state;
	struct drv_usb_scsi_sense last_sense;
	unsigned media_retired;
	/*
	 * How many more times the reading of the published disk's partition
	 * table may fail; the control worker reads it and sets this to 0.
	 */
	unsigned partitions_pending;
	uint64_t command_deadline;
	enum drv_usb_scsi_flush_policy flush_policy;
	/* The command being traced, under lock. */
	struct storage_trace trace;
#ifdef KERN_TEST_CHECKPOINTS
	unsigned checkpoint_read_sequence;
#endif
};

/*
 * The read or write command the storage last began, for a boot that
 * stops: which disk, the command and its blocks, the tick it began at,
 * and whether it is still running; and how many commands began and
 * failed.  A copy, so a report never reaches a device that went away.
 * Written by storage_submit() under its device's lock; with several
 * devices it is the last one's, and a report may see a torn update.
 */
struct storage_watch {
	char name[DISK_NAME_MAX];
	uint8_t opcode;
	uint32_t lba;
	uint32_t blocks;
	uint64_t started;
	volatile unsigned running;
	volatile uint32_t commands;
	volatile uint32_t errors;
};

static struct storage_watch storage_watch;

/*
 * Forward declaration
 */
static uint32_t get_le32(const uint8_t value[4]);
static void put_le32(uint8_t value[4], uint32_t number);
static uint32_t get_be32(const uint8_t value[4]);
static uint16_t get_be16(const uint8_t value[2]);
static void put_be32(uint8_t value[4], uint32_t number);
static void put_be16(uint8_t value[2], uint16_t number);
static unsigned storage_timeout(struct usb_storage *storage, unsigned timeout);
static int storage_urb_transfer(struct usb_storage *storage, struct drv_usb_urb *urb, void *buffer, size_t length, unsigned timeout, size_t *actual, const struct storage_read_checkpoint *checkpoint);
static int storage_bulk(struct usb_storage *storage, struct drv_usb_endpoint *endpoint, void *buffer, size_t length, unsigned timeout, size_t *actual, const struct storage_read_checkpoint *checkpoint);
static int storage_control(struct usb_storage *storage, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index, void *buffer, size_t length, unsigned timeout, size_t *actual);
static int storage_urbs_alloc(struct usb_storage *storage);
static int storage_transfer_reserve(struct usb_storage *storage);
static void storage_urbs_free(struct usb_storage *storage);
static int bot_reset(struct usb_storage *storage);
static unsigned bot_stage_timeout(const void *cdb, size_t cdb_length);
static void storage_unsent(struct usb_storage *storage, int error, size_t actual);
static void storage_sent(struct usb_storage *storage);
static int bot_command_locked(struct usb_storage *storage, const void *cdb, size_t cdb_length, void *buffer, size_t length, int input, size_t *transferred, int *command_failed, int report_command_failed);
static int request_sense_locked(struct usb_storage *storage, struct drv_usb_scsi_sense *decoded);
static int storage_reconfigure_locked(struct usb_storage *storage);
static int bot_command_sense_locked(struct usb_storage *storage, const void *cdb, size_t cdb_length, void *buffer, size_t length, int input, struct drv_usb_scsi_sense *sense, size_t *transferred, int report_command_failed);
static int bot_command_sense_report(struct usb_storage *storage, const void *cdb, size_t cdb_length, void *buffer, size_t length, int input, struct drv_usb_scsi_sense *sense, size_t *transferred, int report_command_failed);
static int bot_command_sense(struct usb_storage *storage, const void *cdb, size_t cdb_length, void *buffer, size_t length, int input, struct drv_usb_scsi_sense *sense, size_t *transferred);
static int bot_command(struct usb_storage *storage, const void *cdb, size_t cdb_length, void *buffer, size_t length, int input, size_t *transferred);
static const char *flush_policy_name(enum drv_usb_scsi_flush_policy policy);
static void scsi_configure_flush_policy(struct usb_storage *storage);
static int scsi_probe(struct usb_storage *storage, int *medium_absent);
static int storage_probe_luns(struct usb_storage *storage, int *medium_absent);
static void storage_read_serial(struct usb_storage *storage);
static int storage_submit(struct disk *disk, struct bio *bio);
static void storage_sched_enter(struct usb_storage *storage, int is_read);
static void storage_sched_granted(struct usb_storage *storage, int is_read);
static void storage_sched_finished(struct usb_storage *storage, int is_read);
static void storage_trace_note(struct usb_storage *storage, const struct drv_usb_urb *urb);
static void storage_trace_report(struct usb_storage *storage, uint8_t opcode, const struct bio *bio, int error);
static unsigned long storage_trace_us(uint64_t from, uint64_t to);
static int storage_ioctl(struct disk *disk, unsigned long request, void *argument);
static int storage_publish_disk(struct usb_storage *storage);
static int storage_partitions_published(struct usb_storage *storage);
static int storage_refresh_partitions(struct usb_storage *storage);
static int storage_control_step(struct usb_storage *storage);
static void storage_control_worker(void *argument);
static int storage_control_start(struct usb_storage *storage);
static int storage_control_stop(struct usb_storage *storage);
static int storage_attach(struct drv_usb_interface *interface, const struct drv_usb_id *id);
static int storage_detach(struct drv_usb_interface *interface, unsigned flags);
static int storage_quiesce(struct drv_usb_interface *interface);

/* Device operation and registration tables. */
static const struct disk_ops storage_disk_ops = {
	.submit = storage_submit,
	.ioctl = storage_ioctl
};

static const struct drv_usb_id storage_ids[] = {
	{
		.match_flags = DRV_USB_ID_IF_CLASS | DRV_USB_ID_IF_SUBCLASS | DRV_USB_ID_IF_PROTOCOL,
		.interface_class = USB_MASS_STORAGE_CLASS,
		.interface_subclass = USB_MASS_STORAGE_SCSI,
		.interface_protocol = USB_MASS_STORAGE_BULK_ONLY
	}
};

static struct drv_usb_driver storage_driver = {
	.name = "usb-storage",
	.ids = storage_ids,
	.id_count = sizeof(storage_ids) / sizeof(storage_ids[0]),
	.attach = storage_attach,
	.quiesce = storage_quiesce,
	.detach = storage_detach
};

/*
 * Writes the read or write command the storage last began to the kernel
 * log: whether it still runs and for how long, and how many commands
 * began and failed.  For a boot that stops, to tell a disk that does not
 * answer from one that was never asked.
 */
void
drv_usb_storage_report(
	void)
{
	uint64_t age;

	/* Nothing began yet. */
	if (storage_watch.commands == 0U) {
		kern_logf("usb-storage: no read or write yet\n");
		return;
	}

	/* The last command, how long it has run or that it ended, and the counts. */
	age = kern_ticks_to_ms(clock_ticks() - storage_watch.started);
	kern_logf("usb-storage: %s op=%02x lba=%u n=%u %s %llums; cmds=%u err=%u\n",
		  storage_watch.name, (unsigned)storage_watch.opcode, storage_watch.lba,
		  storage_watch.blocks, storage_watch.running ? "RUNNING for" : "ended, began",
		  (unsigned long long)age, storage_watch.commands, storage_watch.errors);
}

/*
 * Registers this driver with the USB subsystem.
 */
int
drv_usb_storage_driver_register(
	void)
{
	int error;

	/* Obtains the drv usb driver register result. */
	error = drv_usb_driver_register(&storage_driver);

	/* Returns the computed result. */
	return error;
}

/* Reads a 32-bit field, least significant byte first. */
static uint32_t
get_le32(
	const uint8_t value[4])
{
	/* Returns the computed result. */
	return (uint32_t)value[0] | ((uint32_t)value[1] << 8) |
	       ((uint32_t)value[2] << 16) | ((uint32_t)value[3] << 24);
}

/* Writes a 32-bit field, least significant byte first. */
static void
put_le32(
	uint8_t value[4],
	uint32_t number)
{
	value[0] = (uint8_t)number;
	value[1] = (uint8_t)(number >> 8);
	value[2] = (uint8_t)(number >> 16);
	value[3] = (uint8_t)(number >> 24);
}

/* Reads a 32-bit field, most significant byte first. */
static uint32_t
get_be32(
	const uint8_t value[4])
{
	/* Returns the computed result. */
	return ((uint32_t)value[0] << 24) | ((uint32_t)value[1] << 16) |
	       ((uint32_t)value[2] << 8) | value[3];
}

/* Reads a 16-bit field, most significant byte first. */
static uint16_t
get_be16(
	const uint8_t value[2])
{
	/* Returns the computed result. */
	return (uint16_t)((uint16_t)value[0] << 8) | value[1];
}

/* Writes a 32-bit field, most significant byte first. */
static void
put_be32(
	uint8_t value[4],
	uint32_t number)
{
	value[0] = (uint8_t)(number >> 24);
	value[1] = (uint8_t)(number >> 16);
	value[2] = (uint8_t)(number >> 8);
	value[3] = (uint8_t)number;
}

/* Writes a 16-bit field, most significant byte first. */
static void
put_be16(
	uint8_t value[2],
	uint16_t number)
{
	value[0] = (uint8_t)(number >> 8);
	value[1] = (uint8_t)number;
}

/* One command budget includes its recovery and REQUEST SENSE. Ownership retirement has its own bounded grace in the USB core. */
static unsigned
storage_timeout(
	struct usb_storage *storage,
	unsigned timeout)
{
	uint64_t now, remaining;

	/* Handles the storage condition. */
	if (storage->command_deadline == 0)
		return timeout;

	/* Handles the now condition. */
	now = clock_ticks();
	if (now >= storage->command_deadline)
		return 0;
	remaining = kern_ticks_to_ms(storage->command_deadline - now);
	if (remaining == 0)
		remaining = 1;

	/* Returns the computed result. */
	return remaining < timeout ? (unsigned)remaining : timeout;
}

/* USB storage can back swap.  Allocate its synchronous URBs while the device is attached rather than while reclaim is trying to create a free page. The storage mutex serializes every reuse of these three endpoint-specific objects. */
static int
storage_urb_transfer(
	struct usb_storage *storage,
	struct drv_usb_urb *urb,
	void *buffer,
	size_t length,
	unsigned timeout,
	size_t *actual,
	const struct storage_read_checkpoint *checkpoint)
{
	unsigned flags = length <= DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE
				 ? DRV_USB_URB_RECLAIM_SAFE
				 : 0;
	int error;
#ifdef KERN_TEST_CHECKPOINTS
	unsigned checkpoint_sequence = 0;

#else
	(void)checkpoint;
#endif

	/* Handles the actual availability. */
	if (actual != NULL)
		*actual = 0;

	/* Handles the timeout condition. */
	timeout = storage_timeout(storage, timeout);
	if (timeout == 0)
		return ETIMEDOUT;

	/* Checks the operation status. */
	error = drv_usb_urb_setup(urb, buffer, length, flags, timeout, NULL,
				  NULL);
	if (error == 0)
		error = drv_usb_urb_submit(urb);
#ifdef KERN_TEST_CHECKPOINTS

	/*
	 * This marker is intentionally emitted only after the HCD accepted the
	 * READ(10) data URB and while the USB core still publishes it as
	 * pending. HW-T25 waits for it before injecting the concurrent HID
	 * completion.
	 */
	if (error == 0 && checkpoint != NULL &&
	    drv_usb_urb_status(urb) == DRV_USB_URB_PENDING) {
		checkpoint_sequence = ++storage->checkpoint_read_sequence;
		kern_logf(
			"usb-storage-checkpoint: accepted disk=%s "
			"generation=%u "
			"usb%u device=%u lba=%u blocks=%u bytes=%u "
			"status=pending\n",
			storage->disk != NULL ? storage->disk->d_name
					      : "unpublished",
			checkpoint_sequence,
			drv_usb_bus_number(drv_usb_device_bus(storage->device)),
			drv_usb_device_address(storage->device),
			checkpoint->lba, (unsigned)checkpoint->blocks,
			(unsigned)length);
	}

#endif

	/* Checks the operation status. */
	if (error == 0)
		error = drv_usb_urb_wait_reusable(urb);

	/* A traced command keeps this transfer's times. */
	if (storage->trace.active)
		storage_trace_note(storage, urb);
#ifdef KERN_TEST_CHECKPOINTS

	/* Handles the checkpoint sequence condition. */
	if (checkpoint_sequence != 0) {
		kern_logf(
			"usb-storage-checkpoint: completed disk=%s "
			"generation=%u "
			"usb%u device=%u lba=%u blocks=%u bytes=%u status=%u "
			"actual=%u error=%d\n",
			storage->disk != NULL ? storage->disk->d_name
					      : "unpublished",
			checkpoint_sequence,
			drv_usb_bus_number(drv_usb_device_bus(storage->device)),
			drv_usb_device_address(storage->device),
			checkpoint->lba, (unsigned)checkpoint->blocks,
			(unsigned)length, (unsigned)drv_usb_urb_status(urb),
			(unsigned)drv_usb_urb_actual_length(urb), error);
	}

#endif

	/* Handles the actual availability. */
	if (actual != NULL)
		*actual = drv_usb_urb_actual_length(urb);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Runs one bulk transfer against the device. */
static int
storage_bulk(
	struct usb_storage *storage,
	struct drv_usb_endpoint *endpoint,
	void *buffer,
	size_t length,
	unsigned timeout,
	size_t *actual,
	const struct storage_read_checkpoint *checkpoint)
{
	int error;
	struct drv_usb_urb *urb;

	/* Handles the endpoint condition. */
	if (endpoint == storage->bulk_in)
		urb = storage->bulk_in_urb;
	else if (endpoint == storage->bulk_out)
		urb = storage->bulk_out_urb;
	else {
		/* Failed. */
		return EINVAL;
	}

	/* Obtains the storage urb transfer result. */
	error = storage_urb_transfer(storage, urb, buffer, length,
					       timeout, actual, checkpoint);

	/* Returns the computed result. */
	return error;
}

/* Runs one control transfer against the device. */
static int
storage_control(
	struct usb_storage *storage,
	uint8_t request_type,
	uint8_t request,
	uint16_t value,
	uint16_t index,
	void *buffer,
	size_t length,
	unsigned timeout,
	size_t *actual)
{
	uint64_t now;
	uint64_t ticks;
	struct drv_usb_control_request control = {request_type, request, value,
						  index, (uint16_t)length};
	unsigned flags = length <= DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE
				 ? DRV_USB_URB_RECLAIM_SAFE
				 : 0;
	uint64_t deadline = 0;
	int error;

	/* Handles the timeout condition. */
	timeout = storage_timeout(storage, timeout);
	if (timeout == 0)
		return ETIMEDOUT;

	/* Checks the current data length. */
	if (length > UINT16_MAX)
		return EINVAL;

	/* Handles the actual availability. */
	if (actual != NULL)
		*actual = 0;
	/* Handles the timeout condition. */
	if (timeout != 0) {
		now = clock_ticks();
		ticks = kern_ms_to_ticks(timeout);

		deadline = UINT64_MAX - now < ticks ? UINT64_MAX : now + ticks;
	}

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		/* Checks the operation status. */
		error = drv_usb_urb_setup_control_flags(
			storage->control_urb, &control, buffer, length, flags,
			timeout, NULL, NULL);
		if (error == 0)
			error = drv_usb_urb_submit(storage->control_urb);
		if (error != EBUSY || deadline == 0)
			break;

		/* Checks the sched ticks result. */
		if (clock_ticks() >= deadline) {
			error = ETIMEDOUT;
			break;
		}

		kern_thread_yield();
	}

	/* Checks the operation status. */
	if (error == 0)
		error = drv_usb_urb_wait_reusable(storage->control_urb);

	/* Handles the actual availability. */
	if (actual != NULL)
		*actual = drv_usb_urb_actual_length(storage->control_urb);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes the transfers this device needs. */
static int
storage_urbs_alloc(
	struct usb_storage *storage)
{
	storage->control_urb = drv_usb_urb_alloc(storage->device, NULL, 0);
	storage->bulk_in_urb =
		drv_usb_urb_alloc(storage->device, storage->bulk_in, 0);
	storage->bulk_out_urb =
		drv_usb_urb_alloc(storage->device, storage->bulk_out, 0);

	/* Checks the drv usb urb reserve sync result. */
	if (storage->control_urb != NULL && storage->bulk_in_urb != NULL &&
	    storage->bulk_out_urb != NULL &&
	    drv_usb_urb_reserve_sync(storage->control_urb,
				     DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE) == 0 &&
	    drv_usb_urb_reserve_sync(storage->bulk_in_urb,
				     DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE) == 0 &&
	    drv_usb_urb_reserve_sync(storage->bulk_out_urb,
				     DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE) == 0) {
		/* Succeeded. */
		return 0;
	}
	drv_usb_urb_free(storage->bulk_out_urb);
	drv_usb_urb_free(storage->bulk_in_urb);
	drv_usb_urb_free(storage->control_urb);
	storage->bulk_out_urb = NULL;
	storage->bulk_in_urb = NULL;
	storage->control_urb = NULL;

	/* Failed. */
	return ENOMEM;
}

/* Reserves ordinary transfers separately from the controller's reclaim reserve. */
static int
storage_transfer_reserve(
	struct usb_storage *storage)
{
	int error;

	/*
	 * Keeps the established byte limit on controllers without the paired
	 * callbacks.
	 */
	storage->transfer_size = DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE;

	/* Checks the drv usb device hcd capabilities result. */
	if (!(drv_usb_device_hcd_capabilities(storage->device) &
	      DRV_USB_HCD_CAP_TRANSFER_RESERVE)) {
		/* Succeeded. */
		return 0;
	}

	/*
	 * Leaves unusually large logical sectors on their existing one-block
	 * path.
	 */
	if (storage->block_size > DRV_USB_TRANSFER_RESERVE_MAX_SIZE)
		return 0;

	/* Checks the operation status. */
	error = drv_usb_urb_reserve_transfer(storage->control_urb,
					     DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_usb_urb_reserve_transfer(storage->bulk_in_urb,
					     DRV_USB_TRANSFER_RESERVE_MAX_SIZE);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_usb_urb_reserve_transfer(storage->bulk_out_urb,
					     DRV_USB_TRANSFER_RESERVE_MAX_SIZE);
	if (error != 0)
		return error;
	storage->transfer_size = DRV_USB_TRANSFER_RESERVE_MAX_SIZE;

	/*
	 * Publishes the effective limit only after every reservation is ready.
	 */
	return 0;
}

/* Gives them back. */
static void
storage_urbs_free(
	struct usb_storage *storage)
{
	drv_usb_urb_free(storage->bulk_out_urb);
	drv_usb_urb_free(storage->bulk_in_urb);
	drv_usb_urb_free(storage->control_urb);
	storage->bulk_out_urb = NULL;
	storage->bulk_in_urb = NULL;
	storage->control_urb = NULL;
}

/* Resets the device the way the transport defines. */
static int
bot_reset(
	struct usb_storage *storage)
{
	size_t actual = 0;
	int error;

	/* Drops what was cached and resets the interface. */
	disk_persistence_forget(storage->disk);

	/* Checks the operation status. */
	error = storage_control(storage,
				DRV_USB_DIR_OUT | DRV_USB_REQUEST_CLASS |
					DRV_USB_RECIP_INTERFACE,
				USB_MASS_STORAGE_RESET, 0,
				drv_usb_interface_number(storage->interface),
				NULL, 0, 1000U, &actual);
	if (error != 0)
		return error;

	/* Checks the operation status. */
	error = drv_usb_endpoint_clear_halt(storage->bulk_in);
	if (error == 0)
		error = drv_usb_endpoint_clear_halt(storage->bulk_out);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Runs one command, with the device lock held. */
/*
 * Reports the timeout of each BOT stage of a command.
 */
static unsigned
bot_stage_timeout(
	const void *cdb,
	size_t cdb_length)
{
	const uint8_t *opcode = cdb;

	/* A cache flush may write back the device's whole cache first. */
	if (cdb_length != 0 && opcode[0] == SCSI_SYNCHRONIZE_CACHE_10)
		return BOT_FLUSH_TIMEOUT_MS;

	/* Every other command gets the SCSI disk convention. */
	return BOT_TIMEOUT_MS;
}

/*
 * Says that a command could not be sent.  A device that is gone refuses every
 * command the same way, so what comes again is only counted.
 */
static void
storage_unsent(
	struct usb_storage *storage,
	int error,
	size_t actual)
{
	/* The same error as the last time is said already. */
	if (error != 0 && error == storage->unsent_error) {
		storage->unsent_repeats++;
		return;
	}

	/* Says how often the last one came, then what is new. */
	storage_sent(storage);
	storage->unsent_error = error;
	kern_logf("usb-storage: BOT CBW error=%d actual=%u expected=%u\n",
		  error,
		  (unsigned)actual,
		  (unsigned)sizeof(struct bot_cbw));
}

/* Ends a run of commands that could not be sent, and says how long it was. */
static void
storage_sent(
	struct usb_storage *storage)
{
	/* One that did not come again was said whole. */
	if (storage->unsent_repeats != 0) {
		kern_logf("usb-storage: BOT CBW error=%d came %u more times\n",
			  storage->unsent_error,
			  storage->unsent_repeats);
	}

	storage->unsent_error = 0;
	storage->unsent_repeats = 0;
}

static int
bot_command_locked(
	struct usb_storage *storage,
	const void *cdb,
	size_t cdb_length,
	void *buffer,
	size_t length,
	int input,
	size_t *transferred,
	int *command_failed,
	int report_command_failed)
{
	int halt_error;
	struct drv_usb_endpoint *endpoint;
	int data_stalled;
	struct bot_cbw cbw;
	struct bot_csw csw;
	struct storage_read_checkpoint read_checkpoint;
	const struct storage_read_checkpoint *checkpoint = NULL;
	enum drv_usb_bot_csw_result csw_result;
	uint32_t residue, tag;
	size_t actual, data_actual = 0, processed;
	unsigned stage_timeout;
	int error;

	storage->transport_error = 0;

	/* Handles the transferred availability. */
	if (transferred != NULL)
		*transferred = 0;
	/* Checks the operation status. */
	if (command_failed != NULL)
		*command_failed = 0;
	/* Handles the cdb availability. */
	if (cdb == NULL || cdb_length == 0 ||
	    cdb_length > sizeof(cbw.command) || length > UINT32_MAX) {
		/* Failed. */
		return EINVAL;
	}
	kern_memset(&cbw, 0, sizeof(cbw));
	kern_memset(&csw, 0, sizeof(csw));
	put_le32(cbw.signature, BOT_CBW_SIGNATURE);

	/* Handles the tag condition. */
	tag = ++storage->next_tag;
	if (tag == 0)
		tag = ++storage->next_tag;
	put_le32(cbw.tag, tag);
	put_le32(cbw.transfer_length, (uint32_t)length);
	cbw.flags = input ? BOT_DIRECTION_IN : 0;
	cbw.lun = storage->lun;
	cbw.command_length = (uint8_t)cdb_length;
	kern_memcpy(cbw.command, cdb, cdb_length);

	/* Chooses the timeout each stage of this command waits. */
	stage_timeout = bot_stage_timeout(cdb, cdb_length);

	/* Validates the current input. */
	if (input != 0 && ((const uint8_t *)cdb)[0] == SCSI_READ_10 &&
	    cdb_length >= 10U) {
		read_checkpoint.lba = get_be32((const uint8_t *)cdb + 2);
		read_checkpoint.blocks = get_be16((const uint8_t *)cdb + 7);
		checkpoint = &read_checkpoint;
	}

	/* Counts wire attempts, including retries and failed CBWs. */
	io_stats_record(
		cbw.command[0] == SCSI_READ_10
			? IO_USB_READ10
			: (cbw.command[0] == 0x2aU
				   ? IO_USB_WRITE10
				   : (cbw.command[0] ==
						      SCSI_SYNCHRONIZE_CACHE_10
					      ? IO_USB_SYNC_CACHE
					      : IO_USB_OTHER)),
		length);
	actual = 0;

	/* Checks the operation status. */
	error = storage_bulk(storage, storage->bulk_out, &cbw, sizeof(cbw),
			     stage_timeout, &actual, NULL);
	if (error != 0 || actual != sizeof(cbw)) {
		storage_unsent(storage, error, actual);
		goto transport_error;
	}

	/* The device takes commands again. */
	storage_sent(storage);

	/* Checks the current data length. */
	if (length != 0) {
		endpoint = input ? storage->bulk_in : storage->bulk_out;
		data_stalled = 0;

		actual = 0;
		error = storage_bulk(storage, endpoint, buffer, length,
				     stage_timeout, &actual, checkpoint);
		data_actual = actual;

		/* Checks the operation status. */
		if (error == EPIPE) {
			/* Checks the operation status. */
			halt_error = drv_usb_endpoint_clear_halt(endpoint);
			if (halt_error != 0) {
				error = halt_error;
			} else {
				data_stalled = 1;
				error = 0;
			}
		}
		if (error != 0 ||
		    (data_stalled == 0 && !input && actual != length)) {
			kern_logf("usb-storage: BOT data dir=%s error=%d "
				   "actual=%u "
				   "expected=%u\n",
				   input ? "in" : "out", error,
				   (unsigned)actual, (unsigned)length);
			goto transport_error;
		}
	}

	actual = 0;

	/* Checks the operation status. */
	error = storage_bulk(storage, storage->bulk_in, &csw, sizeof(csw),
			     stage_timeout, &actual, NULL);
	if (error == EPIPE) {
		/* Checks the operation status. */
		error = drv_usb_endpoint_clear_halt(storage->bulk_in);
		if (error == 0) {
			error = storage_bulk(storage, storage->bulk_in, &csw,
					     sizeof(csw), stage_timeout,
					     &actual, NULL);
		}
	}
	if (error != 0 || actual != sizeof(csw) ||
	    get_le32(csw.signature) != BOT_CSW_SIGNATURE ||
	    get_le32(csw.tag) != tag) {
		kern_logf("usb-storage: BOT CSW error=%d actual=%u status=%u "
			   "tag=%u expected-tag=%u\n",
			   error, (unsigned)actual, (unsigned)csw.status,
			   get_le32(csw.tag), tag);
		goto transport_error;
	}

	/* Handles the csw result condition. */
	csw_result = drv_usb_bot_classify_csw_status(csw.status);
	if (csw_result == DRV_USB_BOT_CSW_INVALID) {
		kern_logf("usb-storage: BOT invalid CSW status=%u\n",
			   (unsigned)csw.status);
		goto transport_error;
	}

	/* Handles the uint64 t condition. */
	residue = get_le32(csw.residue);
	if ((uint64_t)residue > length) {
		kern_logf("usb-storage: BOT residue=%u exceeds transfer=%u\n",
			   residue, (unsigned)length);
		goto transport_error;
	}

	/* Checks the drv usb bot processed length result. */
	if (csw_result == DRV_USB_BOT_CSW_GOOD &&
	    !drv_usb_bot_processed_length(length, data_actual, residue, input,
					  &processed)) {
		kern_logf(
			"usb-storage: BOT data length=%u actual=%u residue=%u "
			"direction=%s\n",
			(unsigned)length, (unsigned)data_actual, residue,
			input ? "in" : "out");
		goto transport_error;
	}

	/* Handles the csw result condition. */
	if (csw_result == DRV_USB_BOT_CSW_GOOD) {
		/* Handles the transferred availability. */
		if (transferred != NULL)
			*transferred = processed;
		/* Succeeded. */
		return 0;
	}

	/* Handles the drv usb bot csw requests sense condition. */
	if (drv_usb_bot_csw_requests_sense(csw_result)) {
		/* Checks the operation status. */
		if (report_command_failed != 0) {
			kern_logf(
				"usb-storage: BOT check-condition residue=%u\n",
				residue);
		}

		/* Checks the operation status. */
		if (command_failed != NULL)
			*command_failed = 1;
		/* Failed. */
		return EIO;
	}

	kern_logf("usb-storage: BOT phase-error residue=%u\n", residue);
transport_error:
	storage->transport_error = 1;

	/* Returns the computed result. */
	return error != 0 ? error : EIO;
}

/* Asks the device why its last command failed. */
static int
request_sense_locked(
	struct usb_storage *storage,
	struct drv_usb_scsi_sense *decoded)
{
	uint8_t command[6] = {SCSI_REQUEST_SENSE, 0, 0, 0, 18, 0};
	uint8_t sense[18];
	size_t actual = 0;
	int error;

	kern_memset(sense, 0, sizeof(sense));

	/* Handles the decoded availability. */
	if (decoded != NULL)
		kern_memset(decoded, 0, sizeof(*decoded));

	/* Checks the operation status. */
	error = bot_command_locked(storage, command, sizeof(command), sense,
				   sizeof(sense), 1, &actual, NULL, 1);
	if (error == 0 && decoded != NULL &&
	    !drv_usb_scsi_parse_sense(sense, actual, decoded)) {
		/* Failed. */
		return EIO;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Refreshes policy within the original command's lock and deadline. */
static int
storage_reconfigure_locked(
	struct usb_storage *storage)
{
	struct drv_usb_scsi_cache_info cache;
	struct drv_usb_scsi_sense sense;
	enum drv_usb_scsi_flush_policy policy, previous;
	uint8_t mode_command[6], sync_command[10], mode[64];
	size_t actual;
	int error, failed;

	/* Asks the device again how its cache behaves. */
	previous = storage->flush_policy;
	storage->media_state = STORAGE_RECONFIGURE;
	disk_persistence_forget(storage->disk);
	kern_memset(&cache, 0, sizeof(cache));
	kern_memset(mode, 0, sizeof(mode));
	kern_memset(&sense, 0, sizeof(sense));
	(void)drv_usb_scsi_make_mode_sense6_cache_cdb(
		mode_command, sizeof(mode_command), sizeof(mode));

	/* Checks the operation status. */
	error = bot_command_locked(storage, mode_command, sizeof(mode_command),
				   mode, sizeof(mode), 1, &actual, &failed, 1);
	if (error != 0)
		goto fail;
	(void)drv_usb_scsi_parse_mode_sense6_cache(mode, actual, &cache);

	/* Handles the cache condition. */
	if (!cache.header_valid) {
		error = EIO;
		goto fail;
	}

	/*
	 * Flush the old policy's accepted writes before publishing a new
	 * policy.
	 */
	kern_memset(sync_command, 0, sizeof(sync_command));
	sync_command[0] = SCSI_SYNCHRONIZE_CACHE_10;

	/* Checks the operation status. */
	error = bot_command_locked(storage, sync_command, sizeof(sync_command),
				   NULL, 0, 0, NULL, &failed, 1);
	if (error != 0 && failed &&
	    request_sense_locked(storage, &sense) == 0) {
		storage->last_sense = sense;
	}

	policy = drv_usb_scsi_select_flush_policy(&cache, error == 0, &sense);

	/*
	 * A newly advertised FUA/cache-disabled policy cannot prove older
	 * writes.
	 */
	if (error != 0 && (!drv_usb_scsi_sense_is_invalid_opcode(&sense) ||
			   (previous != DRV_USB_SCSI_FLUSH_FUA &&
			    previous != DRV_USB_SCSI_FLUSH_WRITE_THROUGH &&
			    previous != DRV_USB_SCSI_FLUSH_ASSUMED)))
		goto fail;

	/* Checks the drv usb scsi flush policy allows write result. */
	if (!drv_usb_scsi_flush_policy_allows_write(policy)) {
		error = EOPNOTSUPP;
		goto fail;
	}

	storage->write_protected = cache.write_protected;
	storage->cache_known = cache.cache_valid;
	storage->write_cache_enabled = cache.write_cache_enabled;
	storage->dpofua = cache.dpofua;
	storage->flush_policy = policy;

	/* Handles the disk availability. */
	if (storage->disk != NULL && cache.write_protected)
		storage->disk->d_flags |= DISK_READ_ONLY;
	storage->media_state = STORAGE_ONLINE;

	/* Succeeded. */
	return 0;
fail:
	storage->media_state = STORAGE_FAILED;
	disk_media_revoke(storage->disk);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Runs one command and reads its sense data if it failed. */
static int
bot_command_sense_locked(
	struct usb_storage *storage,
	const void *cdb,
	size_t cdb_length,
	void *buffer,
	size_t length,
	int input,
	struct drv_usb_scsi_sense *sense,
	size_t *transferred,
	int report_command_failed)
{
	struct drv_usb_scsi_sense local_sense;
	enum drv_usb_scsi_recovery action;
	unsigned reset_done = 0, ua_retried = 0, mode_retried = 0;
	unsigned deferred_retried = 0;
	uint64_t retry_now;
	int retry;
	uint8_t retry_cdb[16];
	int command_failed, error;
	int lost;
	uint64_t now = clock_ticks();

	/* Handles the cdb availability. */
	if (cdb == NULL || cdb_length == 0 || cdb_length > sizeof(retry_cdb))
		return EINVAL;
	kern_memcpy(retry_cdb, cdb, cdb_length);
	cdb = retry_cdb;

	/* Budgets the command, its reset and one retry from the stage timeout. */
	storage->command_deadline =
		now + kern_ms_to_ticks(3U * bot_stage_timeout(cdb, cdb_length));

	/* Handles the sense availability. */
	if (sense == NULL)
		sense = &local_sense;
	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		kern_memset(sense, 0, sizeof(*sense));
		command_failed = 0;

		/* Checks the operation status. */
		error = bot_command_locked(
			storage, cdb, cdb_length, buffer, length, input,
			transferred, &command_failed, report_command_failed);
		if (error == 0)
			break;

		/* Checks the sched ticks result. */
		if (clock_ticks() >= storage->command_deadline)
			break;

		/*
		 * This storage object retains the original USB device. The core
		 * closes admission on disconnect; a replacement binds a
		 * different object and cannot inherit this operation's reset
		 * authorization.
		 */
		if (drv_usb_device_state(storage->device) !=
		    DRV_USB_STATE_CONFIGURED)
			break;

		/* Checks the operation status. */
		if (storage->transport_error != 0) {
			/* Checks the bot reset result. */
			if (reset_done != 0 || bot_reset(storage) != 0)
				break;
			reset_done = 1;
			continue;
		}

		/* Checks the operation status. */
		if (command_failed == 0 ||
		    request_sense_locked(storage, sense) != 0)
			break;
		storage->last_sense = *sense;

		/* Handles the disk availability. */
		action = drv_usb_scsi_recovery_action(sense);

		/* Any command may tell that a write to the published medium was lost. */
		if (storage->disk != NULL && action == DRV_USB_SCSI_RECOVERY_NONE) {
			lost = drv_usb_scsi_record_lost_write(sense, &storage->flush_error);
			if (lost) {
				kern_logf("usb-storage: %s: the device lost a write it had taken (sense=%02x/%02x/%02x): the disk refuses writes until its medium is published again\n",
					  storage->disk->d_name, sense->key, sense->asc, sense->ascq);

				/* The last flush no longer stands for what was written before it. */
				disk_persistence_forget(storage->disk);
			}
		}

		/* Changed parameters are read again, and the command is sent once more. */
		if (action == DRV_USB_SCSI_RECOVERY_MODE &&
		    storage->disk != NULL && mode_retried == 0) {
			mode_retried = 1;

			/* Checks the operation status. */
			error = storage_reconfigure_locked(storage);
			if (error != 0)
				break;

			/* Handles the retry cdb condition. */
			if (retry_cdb[0] == 0x2aU) {
				/* Handles the storage condition. */
				if (storage->write_protected) {
					error = EROFS;
					break;
				}

				retry_cdb[1] &= ~0x08U;

				/* Checks the drv usb scsi flush policy uses fua result. */
				if (drv_usb_scsi_flush_policy_uses_fua(
					    storage->flush_policy))
					retry_cdb[1] |= 0x08U;
			}

			/* Checks the drv usb scsi flush policy uses sync cache result. */
			if (retry_cdb[0] == SCSI_SYNCHRONIZE_CACHE_10 &&
			    !drv_usb_scsi_flush_policy_uses_sync_cache(
				    storage->flush_policy)) {
				error = 0;
				break;
			}

			continue;
		}

		/*
		 * Retries once when a deferred sense interrupted an eligible
		 * command and the command deadline has not expired.
		 */
		if (action == DRV_USB_SCSI_RECOVERY_NONE &&
		    deferred_retried == 0) {
			retry_now = clock_ticks();
			retry = drv_usb_scsi_deferred_retry_allowed(sense, retry_cdb[0]);
			if (retry && retry_now < storage->command_deadline) {
				deferred_retried = 1;
				continue;
			}
		}

		/*
		 * ASCQ 00 only: do not interpret arbitrary reset/medium-change
		 * indications as proof that our class reset caused them.
		 */
		if (reset_done == 0 || ua_retried != 0 ||
		    action != DRV_USB_SCSI_RECOVERY_RESET) {
			/*
			 * Initial readiness may consume power-on attention
			 * before any disk or cached medium identity exists. Its
			 * bounded probe retries still require success before
			 * publication. Later commands must retain media-change
			 * failures.
			 */
			if (storage->disk != NULL &&
			    action != DRV_USB_SCSI_RECOVERY_NONE) {
				/* Handles the action condition. */
				if (action == DRV_USB_SCSI_RECOVERY_MODE) {
					storage->media_state = STORAGE_FAILED;
					disk_media_revoke(storage->disk);
				} else {
					storage->media_state =
						action == DRV_USB_SCSI_RECOVERY_MEDIA
							? STORAGE_REVALIDATE
						: action == DRV_USB_SCSI_RECOVERY_ABSENT
							? STORAGE_ABSENT
							: STORAGE_FAILED;
					disk_media_revoke(storage->disk);
				}
			}

			break;
		}

		ua_retried = 1;
	}

	storage->command_deadline = 0;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Runs one command and reports the sense data it gave. */
static int
bot_command_sense_report(
	struct usb_storage *storage,
	const void *cdb,
	size_t cdb_length,
	void *buffer,
	size_t length,
	int input,
	struct drv_usb_scsi_sense *sense,
	size_t *transferred,
	int report_command_failed)
{
	int error;

	mutex_lock(&storage->lock);

	error = bot_command_sense_locked(storage, cdb, cdb_length, buffer,
					 length, input, sense, transferred,
					 report_command_failed);

	mutex_unlock(&storage->lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Runs one command and keeps the sense data it gave. */
static int
bot_command_sense(
	struct usb_storage *storage,
	const void *cdb,
	size_t cdb_length,
	void *buffer,
	size_t length,
	int input,
	struct drv_usb_scsi_sense *sense,
	size_t *transferred)
{
	int error;

	/* Obtains the bot command sense report result. */
	error =
		bot_command_sense_report(storage, cdb, cdb_length, buffer,
					 length, input, sense, transferred, 1);

	/* Returns the computed result. */
	return error;
}

/* Runs one command against the device. */
static int
bot_command(
	struct usb_storage *storage,
	const void *cdb,
	size_t cdb_length,
	void *buffer,
	size_t length,
	int input,
	size_t *transferred)
{
	int error;

	/* Obtains the bot command sense result. */
	error = bot_command_sense(storage, cdb, cdb_length, buffer,
					    length, input, NULL, transferred);

	/* Returns the computed result. */
	return error;
}

/* Reports the name of the cache policy in force. */
static const char *
flush_policy_name(
	enum drv_usb_scsi_flush_policy policy)
{
	/* Dispatch the selected operation case. */
	switch (policy) {
	case DRV_USB_SCSI_FLUSH_SYNC_CACHE:
		/* Returns the computed result. */
		return "sync-cache";
	case DRV_USB_SCSI_FLUSH_WRITE_THROUGH:
		/* Returns the computed result. */
		return "write-through";
	case DRV_USB_SCSI_FLUSH_FUA:
		/* Returns the computed result. */
		return "fua";
	case DRV_USB_SCSI_FLUSH_ASSUMED:
		/* Returns the computed result. */
		return "assumed-write-through";
	default:
		/* Returns the computed result. */
		return "unsafe/unknown";
	}
}

/* Decides how this device's write cache must be flushed. */
static void
scsi_configure_flush_policy(
	struct usb_storage *storage)
{
	struct drv_usb_scsi_cache_info cache;
	struct drv_usb_scsi_sense sense;
	uint8_t mode_command[6] = {0};
	uint8_t sync_command[10] = {SCSI_SYNCHRONIZE_CACHE_10};
	uint8_t mode[DRV_USB_SCSI_ALL_PAGES_BYTES];
	size_t actual = 0;
	int error;

	kern_memset(&cache, 0, sizeof(cache));
	kern_memset(mode, 0, sizeof(mode));

	/* Checks the drv usb scsi make mode sense6 cache cdb result. */
	if (!drv_usb_scsi_make_mode_sense6_cache_cdb(
		    mode_command, sizeof(mode_command), MODE_CACHE_BYTES)) {
		/* Returns the computed result. */
		return;
	}

	/* Checks the operation status. */
	error = bot_command_sense(storage, mode_command, sizeof(mode_command),
				  mode, MODE_CACHE_BYTES, 1, &sense, &actual);
	if (error == 0) {
		(void)drv_usb_scsi_parse_mode_sense6_cache(mode, actual,
							   &cache);
	}

	/*
	 * A device that does not answer for the caching page alone is asked
	 * once for every page: the header tells whether the medium is write
	 * protected.  One that refuses this too is taken as writable.
	 */
	if (cache.header_valid == 0) {
		kern_memset(mode, 0, sizeof(mode));
		(void)drv_usb_scsi_make_mode_sense6_all_cdb(mode_command,
							    sizeof(mode_command));
		error = bot_command_sense(storage, mode_command,
					  sizeof(mode_command), mode,
					  sizeof(mode), 1, &sense, &actual);
		if (error == 0) {
			(void)drv_usb_scsi_parse_mode_sense6_cache(mode, actual,
								   &cache);
		}
	}

	/* Handles the cache condition. */
	if (cache.header_valid != 0)
		storage->write_protected = cache.write_protected;
	storage->cache_known = cache.cache_valid;
	storage->write_cache_enabled = cache.write_cache_enabled;
	storage->dpofua = cache.dpofua;

	/*
	 * A protected medium cannot accept volatile writes and needs no flush.
	 */
	if (storage->write_protected != 0) {
		storage->flush_policy = DRV_USB_SCSI_FLUSH_WRITE_THROUGH;

		/* Returns the computed result. */
		return;
	}

	/* Handles the cache condition. */
	if (cache.cache_valid != 0 && cache.write_cache_enabled == 0) {
		storage->flush_policy =
			drv_usb_scsi_select_flush_policy(&cache, 0, NULL);

		/* Returns the computed result. */
		return;
	}

	/*
	 * Probe before publishing the disk.  If this command is unsupported,
	 * every later WRITE must already use the selected fallback policy.
	 */
	error = bot_command_sense(storage, sync_command, sizeof(sync_command),
				  NULL, 0, 0, &sense, NULL);
	storage->flush_policy =
		drv_usb_scsi_select_flush_policy(&cache, error == 0, &sense);
	if (error == 0)
		return;

	/* Handles the sense condition. */
	if (sense.valid) {
		kern_logf("usb-storage: flush preflight error=%d "
			   "sense=%02x/%02x/%02x policy=%s\n",
			   error, sense.key, sense.asc, sense.ascq,
			   flush_policy_name(storage->flush_policy));
	} else {
		kern_logf("usb-storage: flush preflight error=%d "
			   "sense=unavailable policy=%s\n",
			   error, flush_policy_name(storage->flush_policy));
	}
}

/* Reads the geometry the device reports and publishes it. */
static int
scsi_probe(
	struct usb_storage *storage,
	int *medium_absent)
{
	uint8_t ready_command[6] = {SCSI_TEST_UNIT_READY};
	uint8_t inquiry_command[6] = {SCSI_INQUIRY, 0, 0, 0, 36, 0};
	uint8_t capacity_command[10] = {SCSI_READ_CAPACITY_10};
	uint8_t inquiry[36], capacity[8];
	uint32_t last_block, block_size;
	size_t actual;
	int error, removable;
	unsigned attempt;
	struct drv_usb_scsi_sense sense;

	/* Handles the medium absent availability. */
	if (medium_absent != NULL)
		*medium_absent = 0;

	kern_memset(inquiry, 0, sizeof(inquiry));

	/* Checks the operation status. */
	error = bot_command(storage, inquiry_command, sizeof(inquiry_command),
			    inquiry, sizeof(inquiry), 1, &actual);
	if (error != 0)
		return error;

	/* Handles the actual condition. */
	if (actual < 1U || (inquiry[0] & 0x1fU) != 0U)
		return ENODEV;
	removable = actual >= 2U && (inquiry[1] & 0x80U) != 0;
	/* Process each element required by the operation. */
	for (attempt = 0; attempt < 3U; attempt++) {
		/* Checks the operation status. */
		error = bot_command_sense_report(storage, ready_command,
						 sizeof(ready_command), NULL, 0,
						 0, &sense, NULL, 0);
		if (error == 0)
			break;

		/* Checks the drv usb scsi sense is medium absent result. */
		if (removable != 0 &&
		    drv_usb_scsi_sense_is_medium_absent(&sense)) {
			/* Handles the medium absent availability. */
			if (medium_absent != NULL)
				*medium_absent = 1;
			/* Failed. */
			return error;
		}
	}

	/* Checks the operation status. */
	if (error != 0) {
		/* Handles the sense condition. */
		if (sense.valid) {
			kern_logf("usb-storage: LUN %u not ready error=%d "
				   "sense=%02x/%02x/%02x\n",
				   storage->lun, error, sense.key, sense.asc,
				   sense.ascq);
		} else {
			kern_logf("usb-storage: LUN %u not ready error=%d "
				   "sense=unavailable\n",
				   storage->lun, error);
		}

		/* Failed. */
		return error;
	}

	kern_memset(capacity, 0, sizeof(capacity));

	/* Checks the operation status. */
	error = bot_command_sense(storage, capacity_command,
				  sizeof(capacity_command), capacity,
				  sizeof(capacity), 1, NULL, &actual);
	if (error != 0)
		return error;

	/* Handles the actual condition. */
	if (actual < sizeof(capacity))
		return EIO;
	last_block = get_be32(capacity);

	/* Handles the last block condition. */
	block_size = get_be32(capacity + 4);
	if (last_block == UINT32_MAX || block_size == 0)
		return EOVERFLOW;
	storage->block_size = block_size;
	storage->block_count = (uint64_t)last_block + 1U;
	scsi_configure_flush_policy(storage);

	/* Keeps the INQUIRY answer of this probe, which names the disk published next. */
	kern_memcpy(storage->inquiry, inquiry, sizeof(storage->inquiry));

	/* Succeeded. */
	return 0;
}

/* Reads the device's serial number string, leaving it empty when there is none or the read fails. */
static void
storage_read_serial(
	struct usb_storage *storage)
{
	const struct drv_usb_device_descriptor *descriptor;
	int error;

	/* A device without a serial number names no string. */
	descriptor = drv_usb_device_descriptor(storage->device);
	if (descriptor == NULL || descriptor->serial_string == 0U)
		return;

	/* A string that cannot be read leaves the name empty; the disk works without it. */
	error = drv_usb_device_get_string(storage->device, descriptor->serial_string, 0U, storage->serial, sizeof(storage->serial));
	if (error != 0)
		storage->serial[0] = '\0';
}

/*
 * Probes the device's LUNs from 0 and keeps the first that holds a medium.
 *
 * A card reader puts each slot on its own LUN, so the card is found whatever
 * slot it is in.  The geometry the probe of that LUN read stays in
 * the storage, and later commands go to that LUN.
 */
static int
storage_probe_luns(
	struct usb_storage *storage,
	int *medium_absent)
{
	struct storage_lun_scan scan;
	unsigned lun;
	int absent;
	int error;
	int stop;

	/* Starts a pass that has seen no LUN yet. */
	storage_lun_scan_init(&scan);

	/* Probes each LUN in turn, stopping at the first with a medium. */
	for (lun = 0; lun <= storage->maximum_lun; lun++) {
		/* Points the probe's commands at this LUN. */
		storage->lun = (uint8_t)lun;

		/* Reads this LUN's identity, readiness and geometry. */
		absent = 0;
		error = scsi_probe(storage, &absent);

		/* Records what the probe found, and whether the pass stops here. */
		stop = storage_lun_scan_record(&scan, error, absent);
		if (stop)
			break;
	}

	/* Decides between the LUN found, an empty reader and a failure. */
	error = storage_lun_scan_finish(&scan, medium_absent);
	if (error != 0) {
		/* No LUN is in use; the next pass starts from LUN 0 again. */
		storage->lun = 0;
		return error;
	}

	/* Names the LUN in use when the device has more than one. */
	if (storage->maximum_lun != 0) {
		kern_logf_debug(KERN_LOG_CLASS_USB,
				"usb-storage: LUN %u of %u has a medium\n",
				(unsigned)storage->lun,
				(unsigned)storage->maximum_lun + 1U);
	}

	/* Succeeded: storage->lun is the LUN with the medium. */
	return 0;
}

/*
 * Holds a write or a flush back while a read is pending or another write
 * is let through, so that a read waits for the one command that is running
 * and not for every write queued before it (see usb-storage-sched.h).  A
 * read is counted as pending and goes straight on to the command mutex.  A
 * write sleeps here until it may go; the time it has waited for the reads
 * is limited, so it does not starve, and the time it waited for another
 * write is not counted.
 */
static void
storage_sched_enter(
	struct usb_storage *storage,
	int is_read)
{
	unsigned long irq;
	uint64_t observed;
	uint64_t started;
	uint64_t deadline;
	uint64_t waited_ms;
	int behind_write;

	irq = spin_lock_irqsave(&storage->sched_lock);

	/* A read only announces itself. */
	if (is_read != 0) {
		drv_usb_storage_sched_read_arrive(&storage->sched);
		spin_unlock_irqrestore(&storage->sched_lock, irq);
		return;
	}

	/* A write waits for the reads and for the write ahead of it. */
	started = clock_ticks();
	behind_write = 0;
	drv_usb_storage_sched_write_wait(&storage->sched);
	for (;;) {
		/* The wait for another write is not a wait for the reads. */
		if (storage->sched.write_admitted != 0U) {
			behind_write = 1;
		} else if (behind_write != 0) {
			behind_write = 0;
			started = clock_ticks();
		}

		waited_ms = kern_ticks_to_ms(clock_ticks() - started);
		if (drv_usb_storage_may_dispatch(0,
				storage->sched.reads_pending,
				storage->sched.write_admitted, waited_ms,
				storage->sched.reads_in_row) != 0)
			break;

		/*
		 * Sleeps until a read or the write ahead ends.  Behind a
		 * write there is no limit to wait for; otherwise the
		 * limit on the wait for the reads is the deadline.
		 */
		deadline = 0;
		if (behind_write == 0)
			deadline = started +
				kern_ms_to_ticks(DRV_USB_STORAGE_WRITE_WAIT_MS);
		observed = waitq_sequence(&storage->sched_wait);
		(void)waitq_sleep(&storage->sched_wait, &storage->sched_lock,
				  observed, deadline, 0U);
	}

	/* This write is the one let through. */
	drv_usb_storage_sched_write_admit(&storage->sched);
	spin_unlock_irqrestore(&storage->sched_lock, irq);
}

/* Notes that a read has the device. */
static void
storage_sched_granted(
	struct usb_storage *storage,
	int is_read)
{
	unsigned long irq;

	if (is_read == 0)
		return;

	irq = spin_lock_irqsave(&storage->sched_lock);
	drv_usb_storage_sched_read_granted(&storage->sched);
	spin_unlock_irqrestore(&storage->sched_lock, irq);
}

/*
 * Notes that the command has ended and wakes the writes that wait, which
 * check again whether they may go.
 */
static void
storage_sched_finished(
	struct usb_storage *storage,
	int is_read)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&storage->sched_lock);

	if (is_read != 0)
		drv_usb_storage_sched_read_finish(&storage->sched);
	else
		drv_usb_storage_sched_write_finish(&storage->sched);
	waitq_wake_all(&storage->sched_wait);

	spin_unlock_irqrestore(&storage->sched_lock, irq);
}

/* Serves one block request against this device. */
static int
storage_submit(
	struct disk *disk,
	struct bio *bio)
{
	struct usb_storage *storage = disk->d_data;
	struct drv_usb_scsi_sense sense;
	uint8_t command[10] = {0};
	uint8_t opcode = 0;
	size_t actual = 0;
	size_t expected = 0;
	uint64_t arrived_ns;
	int is_read;
	int tracing;
	int error;
	int gone;
	int kept;

	kern_memset(&sense, 0, sizeof(sense));

	/* A traced command notes when it arrived, before it waits for the device. */
	arrived_ns = 0;
	tracing = drv_usb_trace_enabled(HW_USB_TRACE_STORAGE);
	if (tracing)
		arrived_ns = drv_usb_trace_now_ns();

	/* Reads go before writes and flushes; see storage_sched_enter(). */
	is_read = bio->b_op == BIO_READ;
	storage_sched_enter(storage, is_read);
	mutex_lock(&storage->lock);
	storage_sched_granted(storage, is_read);

	/* And when it got the device. */
	kern_memset(&storage->trace, 0, sizeof(storage->trace));
	if (tracing) {
		storage->trace.active = 1U;
		storage->trace.arrived_ns = arrived_ns;
		storage->trace.locked_ns = drv_usb_trace_now_ns();
	}

	/* Handles the storage condition. */
	if (storage->media_state != STORAGE_ONLINE) {
		error = EIO;
	} else if (storage->flush_error != 0 &&
		   (bio->b_op == BIO_WRITE || bio->b_op == BIO_FLUSH)) {
		error = drv_usb_scsi_refused_error(storage->flush_error);
	} else if (bio->b_op == BIO_FLUSH) {
		/* Checks the drv usb scsi flush policy uses sync cache result. */
		if (drv_usb_scsi_flush_policy_uses_sync_cache(
			    storage->flush_policy)) {
			opcode = command[0] = SCSI_SYNCHRONIZE_CACHE_10;
			error = bot_command_sense_locked(storage, command,
							 sizeof(command), NULL,
							 0, 0, &sense, NULL, 1);
			kept = storage->flush_error;
			drv_usb_scsi_record_flush_result(storage->flush_policy,
							 error,
							 &storage->flush_error);

			/* Says once why the disk takes no more writes. */
			if (kept == 0 && storage->flush_error != 0) {
				/* A medium that is gone takes nothing anyway. */
				gone = disk_media_status(disk);
				if (gone == 0) {
					kern_logf("usb-storage: %s: a cache flush failed (error %d): the disk refuses writes until its medium is published again\n",
						  disk->d_name,
						  error);
				}
			}
		} else if (drv_usb_scsi_flush_policy_allows_write(
				   storage->flush_policy)) {
			error = 0;
		} else {
			error = EOPNOTSUPP;
		}
	} else if (bio->b_op != BIO_READ && bio->b_op != BIO_WRITE) {
		error = EOPNOTSUPP;
	} else if (bio->b_mapped_block > UINT32_MAX ||
		   bio->b_block_count == 0 || bio->b_block_count > UINT16_MAX) {
		error = EOVERFLOW;
	} else {
		/* Handles the bio condition. */
		if (bio->b_op == BIO_WRITE && storage->write_protected != 0) {
			error = EROFS;
			goto out;
		}

		/* Checks the drv usb scsi make rw10 cdb result. */
		if (!drv_usb_scsi_make_rw10_cdb(command, sizeof(command),
						bio->b_op == BIO_WRITE,
						storage->flush_policy)) {
			error = bio->b_op == BIO_WRITE ? EROFS : EIO;
			goto out;
		}

		opcode = command[0];
		put_be32(command + 2, (uint32_t)bio->b_mapped_block);
		put_be16(command + 7, (uint16_t)bio->b_block_count);
		expected = (size_t)bio->b_block_count * disk->d_block_size;

		/* Notes the command for the state report while it runs. */
		kern_strncpy(storage_watch.name, disk->d_name, sizeof(storage_watch.name) - 1U);
		storage_watch.opcode = opcode;
		storage_watch.lba = (uint32_t)bio->b_mapped_block;
		storage_watch.blocks = (uint32_t)bio->b_block_count;
		storage_watch.started = clock_ticks();
		storage_watch.commands++;
		storage_watch.running = 1U;

		/* Checks the operation status. */
		error = bot_command_sense_locked(
			storage, command, sizeof(command), bio->b_data,
			expected, bio->b_op == BIO_READ, &sense, &actual, 1);
		if (error == 0 && actual != expected)
			error = EIO;
		storage_watch.running = 0U;
		if (error != 0)
			storage_watch.errors++;

		/*
		 * A write whose transport failed, and that a reset and a second
		 * try did not save (the reset itself may have failed), may have
		 * reached the medium or not.  The disk takes no write from now
		 * on, as after a flush that failed: a device that lets every
		 * command time out would hold up its writers for ever.  A write
		 * the device itself refused with a sense that could be read,
		 * such as one to a bad sector, is left to its writer.
		 */
		if (error != 0 && bio->b_op == BIO_WRITE &&
		    storage->transport_error != 0 && storage->flush_error == 0) {
			storage->flush_error = error;

			/* A medium that is gone takes nothing anyway. */
			gone = disk_media_status(disk);
			if (gone == 0) {
				kern_logf("usb-storage: %s: a write could not be proven (error %d): the disk refuses writes until its medium is published again\n",
					  disk->d_name,
					  error);
			}
		}
	}

out:

	/* A traced command is described once it has ended. */
	if (storage->trace.active) {
		storage_trace_report(storage, opcode, bio, error);
		storage->trace.active = 0U;
	}

	mutex_unlock(&storage->lock);
	storage_sched_finished(storage, is_read);

	/* Checks the operation status. */
	if (error != 0 && (opcode != 0 || bio->b_op == BIO_FLUSH)) {
		/* Handles the bio condition. */
		if (bio->b_op == BIO_FLUSH && sense.valid) {
			kern_logf("usb-storage: %s flush policy=%s error=%d "
				   "sense=%02x/%02x/%02x\n",
				   disk->d_name,
				   flush_policy_name(storage->flush_policy),
				   error, sense.key, sense.asc, sense.ascq);
		} else if (bio->b_op == BIO_FLUSH) {
			kern_logf("usb-storage: %s flush policy=%s error=%d "
				   "sense=unavailable\n",
				   disk->d_name,
				   flush_policy_name(storage->flush_policy),
				   error);
		} else if (sense.valid) {
			kern_logf("usb-storage: %s op=%02x lba=%u blocks=%u "
				   "error=%d sense=%02x/%02x/%02x\n",
				   disk->d_name, opcode,
				   (uint32_t)bio->b_mapped_block,
				   bio->b_block_count, error, sense.key,
				   sense.asc, sense.ascq);
		} else {
			kern_logf("usb-storage: %s op=%02x lba=%u blocks=%u "
				   "error=%d sense=unavailable\n",
				   disk->d_name, opcode,
				   (uint32_t)bio->b_mapped_block,
				   bio->b_block_count, error);
		}
	}

	bio_complete(bio, error,
		     error == 0 && bio->b_op != BIO_FLUSH ? expected : 0);

	/* Succeeded. */
	return 0;
}

/* Keeps the times of one transfer of the traced command, up to the stages kept. */
static void
storage_trace_note(
	struct usb_storage *storage,
	const struct drv_usb_urb *urb)
{
	unsigned stage;

	/* A command with more transfers (a REQUEST SENSE after it) keeps its first ones. */
	stage = storage->trace.stages;
	if (stage >= STORAGE_TRACE_STAGES)
		return;

	/* The USB core's times, and when this thread saw the end. */
	drv_usb_urb_trace_read(urb, &storage->trace.stage[stage]);
	storage->trace.returned_ns[stage] = drv_usb_trace_now_ns();
	storage->trace.stages = stage + 1U;
}

/*
 * Describes a traced command in the kernel log: how long it waited for the
 * device, its whole time, and for each transfer (the CBW, the data, the
 * CSW) three parts in microseconds: from the submission to the
 * controller's report (the device and the controller), from that report to
 * the end the USB core published (the drivers), and from that end to when
 * the waiting thread saw it (the wake).  A part with no report is "-".
 */
static void
storage_trace_report(
	struct usb_storage *storage,
	uint8_t opcode,
	const struct bio *bio,
	int error)
{
	char parts[STORAGE_TRACE_STAGES][48];
	const struct drv_usb_urb_trace *times;
	uint64_t now;
	unsigned stage;

	/* Each kept transfer's three parts. */
	for (stage = 0; stage < STORAGE_TRACE_STAGES; stage++) {
		times = &storage->trace.stage[stage];

		/* A transfer the command did not make. */
		if (stage >= storage->trace.stages) {
			(void)kern_snprintf(parts[stage], sizeof(parts[stage]), "-");
			continue;
		}

		/* A controller that did not report the transfer leaves its first two parts as one. */
		if (times->event_ns == 0U) {
			(void)kern_snprintf(parts[stage], sizeof(parts[stage]), "-/%lu/%lu",
			    storage_trace_us(times->submitted_ns, times->completed_ns),
			    storage_trace_us(times->completed_ns, storage->trace.returned_ns[stage]));
			continue;
		}

		(void)kern_snprintf(parts[stage], sizeof(parts[stage]), "%lu/%lu/%lu",
		    storage_trace_us(times->submitted_ns, times->event_ns),
		    storage_trace_us(times->event_ns, times->completed_ns),
		    storage_trace_us(times->completed_ns, storage->trace.returned_ns[stage]));
	}

	/* One line for the command. */
	now = drv_usb_trace_now_ns();
	kern_logf("usb-storage-trace: %s op=%02x lba=%llu blocks=%u error=%d "
	    "queue_us=%lu total_us=%lu xfer1=%s xfer2=%s xfer3=%s\n",
	    storage->disk != NULL ? storage->disk->d_name : "unpublished",
	    (unsigned)opcode,
	    (unsigned long long)bio->b_mapped_block,
	    (unsigned)bio->b_block_count,
	    error,
	    storage_trace_us(storage->trace.arrived_ns, storage->trace.locked_ns),
	    storage_trace_us(storage->trace.locked_ns, now),
	    parts[0],
	    parts[1],
	    parts[2]);
}

/* Reports the microseconds between two traced times, 0 when either is missing or they are out of order. */
static unsigned long
storage_trace_us(
	uint64_t from,
	uint64_t to)
{
	/* A missing time or a reversed pair has no length. */
	if (from == 0U || to == 0U)
		return 0UL;
	if (to < from)
		return 0UL;

	/* Succeeded: the length. */
	return (unsigned long)((to - from) / 1000U);
}

/* Serves one control request against this device. */
static int
storage_ioctl(
	struct disk *disk,
	unsigned long request,
	void *argument)
{
	struct disk_geometry *geometry = argument;
	uint64_t cylinders;

	/* Handles the geometry availability. */
	if (request != DISK_IOCTL_GET_GEOMETRY || geometry == NULL)
		return EOPNOTSUPP;
	geometry->heads = 255U;
	geometry->sectors_per_track = 63U;
	cylinders = disk->d_block_count /
		    ((uint64_t)geometry->heads * geometry->sectors_per_track);
	geometry->cylinders =
		cylinders > UINT32_MAX ? UINT32_MAX : (uint32_t)cylinders;

	/* Succeeded. */
	return 0;
}

/* Publishes a probed medium without consuming the class/control owner on error. */
static int
storage_publish_disk(
	struct usb_storage *storage)
{
	struct disk_identity identity;
	struct disk *disk;
	int error;

	/* Handles the disk availability. */
	if (storage->disk != NULL)
		return EBUSY;

	/* Builds normal core/HCD reserves before publishing a usable disk. */

	/* Checks the operation status. */
	error = storage_transfer_reserve(storage);
	if (error != 0) {
		return error;
	}

	/*
	 * READ CAPACITY may describe 4KiB (or larger) logical sectors. Bound
	 * BIOs by bytes, not the historical sixteen 512-byte blocks.
	 */
	if (storage->block_size > DRV_USB_URB_RECLAIM_SAFE_MAX_SIZE) {
		/* Checks the operation status. */
		error = drv_usb_urb_reserve_sync(storage->bulk_in_urb,
						 storage->block_size);
		if (error == 0) {
			error = drv_usb_urb_reserve_sync(storage->bulk_out_urb,
							 storage->block_size);
		}
		if (error != 0) {
			return error;
		}
	}

	/* Handles the disk availability. */
	disk = disk_alloc();
	if (disk == NULL) {
		return ENOSPC;
	}

	/* Checks the operation status. */
	error = disk_alloc_sd_name(disk);
	if (error != 0) {
		(void)disk_destroy(disk);

		/* Failed. */
		return error;
	}

	disk->d_flags =
		DISK_REMOVABLE |
		(drv_usb_scsi_flush_policy_requires_read_only(
			 storage->flush_policy, storage->write_protected)
			 ? DISK_READ_ONLY
			 : 0);

	/*
	 * Cache-disabled or working SYNCHRONIZE CACHE policy establishes
	 * persistence.
	 */
	if (drv_usb_scsi_flush_policy_allows_write(storage->flush_policy))
		disk->d_flags |= DISK_FLUSH_PROOF;
	disk->d_block_size = storage->block_size;
	disk->d_block_count = storage->block_count;
	disk->d_max_transfer_blocks =
		storage->transfer_size / storage->block_size;

	/* Handles the disk condition. */
	if (disk->d_max_transfer_blocks == 0)
		disk->d_max_transfer_blocks = 1;
	disk->d_ops = &storage_disk_ops;
	disk->d_data = storage;
	storage->disk = disk;

	/* hw.diskstats lists it as a USB mass storage disk. */
	disk_set_stats_kind(disk, DISK_STATS_KIND_USB);

	/* Names the disk with its INQUIRY vendor and product and the device's serial number. */
	kern_memset(&identity, 0, sizeof(identity));
	identity.vendor = storage->inquiry + 8;
	identity.vendor_length = 8U;
	identity.model = storage->inquiry + 16;
	identity.model_length = 16U;
	identity.serial = storage->serial;
	identity.serial_length = kern_strlen(storage->serial);
	disk_set_identity(disk, &identity);

	/* Checks the operation status. */
	error = disk_create(disk);
	if (error != 0) {
		storage->disk = NULL;
		(void)disk_destroy(disk);

		/* Failed. */
		return error;
	}

	kern_logf_debug(KERN_LOG_CLASS_USB,
		"usb-storage: %s blocks=%u block-size=%u cache=%s "
		"dpofua=%s flush=%s%s\n",
		disk->d_name, (uint32_t)disk->d_block_count,
		disk->d_block_size,
		storage->cache_known == 0	       ? "unknown"
		: storage->write_cache_enabled != 0 ? "write-back"
						    : "disabled",
		storage->dpofua != 0 ? "yes" : "no",
		flush_policy_name(storage->flush_policy),
		(disk->d_flags & DISK_READ_ONLY) != 0 ? " read-only" : "");

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether partitions of this storage's disk are already published.
 *
 * The boot scan of the disks publishes them for a disk that was there when the
 * kernel booted.  The pool is read without its reload exclusion: only this
 * disk's own records are compared, and they change only by a reload or a
 * retirement of this disk, which leaves the disk with a table or without its
 * records, so a concurrent change elsewhere in the pool cannot make the
 * answer wrong for this disk.
 */
static int
storage_partitions_published(
	struct usb_storage *storage)
{
	const struct partition *partition;
	unsigned index;

	/* Looks for a published record whose parent is this disk. */
	for (index = 0;; index++) {
		/* Reads the next published record, if any. */
		partition = partition_at(index);
		if (partition == NULL)
			break;

		/* A child of this disk is already published. */
		if (partition->p_parent == storage->disk)
			return 1;
	}

	/* Succeeded at looking: no partition of this disk is published. */
	return 0;
}

/* Publishes replacement partitions outside the recursive command mutex. */
static int
storage_refresh_partitions(
	struct usb_storage *storage)
{
	enum storage_partition_step step;
	int root_mounted;
	int published;
	int error;

	/*
	 * Asks whether the root is mounted.  The kernel mounts it only after the
	 * boot scan of the disks, so until then that scan may still read this
	 * disk and must not be raced.
	 */
	root_mounted = kern_root_mounted();

	/* Asks whether the boot scan already published this disk's partitions. */
	published = storage_partitions_published(storage);

	/* Decides between waiting, keeping the published table and reading it. */
	step = storage_partition_decide(root_mounted, published);
	if (step == STORAGE_PARTITIONS_WAIT)
		return 0;

	/*
	 * A table the boot scan read is in use (the root may be mounted from it):
	 * nothing is left pending for this disk.
	 */
	if (step == STORAGE_PARTITIONS_KEEP) {
		storage->partitions_pending = 0;
		return 0;
	}

	/*
	 * Retries temporary ownership/allocation failures on a later control
	 * pass.
	 */

	/* Checks the operation status. */
	/* Reload requires exactly one administrative open, outside command lock. */
	error = disk_open(storage->disk);
	if (error != 0)
		return error;
	error = partition_reload(storage->disk);
	disk_close(storage->disk);
	if (error == 0 || error == EINVAL || error == EOPNOTSUPP)
		storage->partitions_pending = 0;

	/*
	 * Leaves a whole-disk filesystem usable when it has no partition table.
	 */
	if (error == EINVAL || error == EOPNOTSUPP)
		return 0;

	/* A disk in use or a lack of memory passes; another failure is the medium's, and is not tried for ever. */
	if (error != 0 && error != EBUSY && error != ENOMEM) {
		storage->partitions_pending--;
		if (storage->partitions_pending == 0)
			kern_logf("usb-storage: %s: the partition table could not be read (%d)\n", storage->disk->d_name, error);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Executes one bounded pass under control ownership, never from a submitted BIO. */
static int
storage_control_step(
	struct usb_storage *storage)
{
	uint8_t ready[6] = {SCSI_TEST_UNIT_READY};
	int error, absent;
	int media_error;

	/* A medium that was closed is told as gone, once, whatever closed it. */
	if (storage->disk != NULL) {
		media_error = disk_media_status(storage->disk);
		if (media_error != 0)
			disk_media_gone(storage->disk);
	}

	/* Checks the drv usb device state result. */
	if (drv_usb_device_state(storage->device) != DRV_USB_STATE_CONFIGURED)
		return ENODEV;
	mutex_lock(&storage->lock);

	/* Handles the storage condition. */
	if (storage->media_state == STORAGE_ONLINE) {
		error = bot_command_sense_locked(storage, ready, sizeof(ready),
						 NULL, 0, 0, NULL, NULL, 0);
		mutex_unlock(&storage->lock);
		if (error == 0 && storage->partitions_pending)
			error = storage_refresh_partitions(storage);

		/* Failed. */
		return error;
	}

	/* Handles the storage condition. */
	if (storage->media_state != STORAGE_REVALIDATE &&
	    storage->media_state != STORAGE_ABSENT) {
		mutex_unlock(&storage->lock);

		/* Failed. */
		return EIO;
	}

	/* Handles the disk availability. */
	if (storage->disk != NULL) {
		/* Handles the storage condition. */
		if (!storage->media_retired) {
			/* Checks the operation status. */
			error = partition_retire_media(storage->disk);
			if (error != 0) {
				mutex_unlock(&storage->lock);

				/* Failed. */
				return error;
			}

			storage->media_retired = 1;
		}

		/* Checks the operation status. */
		error = disk_destroy(storage->disk);
		if (error != 0) {
			mutex_unlock(&storage->lock);

			/* Failed. */
			return error;
		}

		storage->disk = NULL;
		storage->media_retired = 0;
	}

	/*
	 * Fresh policy is permitted only after complete old-identity
	 * retirement.
	 */
	storage->flush_error = 0;
	storage->transport_error = 0;
	storage->write_protected = 0;
	storage->cache_known = 0;
	storage->write_cache_enabled = 0;
	storage->dpofua = 0;
	storage->flush_policy = DRV_USB_SCSI_FLUSH_UNSAFE;
	storage->block_size = 0;
	storage->block_count = 0;
	storage->partitions_pending = 0;
	storage_urbs_free(storage);
	error = storage_urbs_alloc(storage);

	mutex_unlock(&storage->lock);

	/* Checks the operation status. */
	if (error != 0)
		return error;
	/* Finds a LUN with a medium again, whatever slot it is now in. */
	absent = 0;
	error = storage_probe_luns(storage, &absent);
	mutex_lock(&storage->lock);
	if (error != 0) {
		storage->media_state =
			absent ? STORAGE_ABSENT : STORAGE_REVALIDATE;
	} else {
		storage->media_state = STORAGE_ONLINE;

		/* Checks the operation status. */
		error = storage_publish_disk(storage);
		if (error != 0)
			storage->media_state = STORAGE_REVALIDATE;
		else
			storage->partitions_pending = STORAGE_TABLE_TRIES;
	}

	mutex_unlock(&storage->lock);

	/* Checks the operation status. */
	if (error == 0 && storage->partitions_pending)
		error = storage_refresh_partitions(storage);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Polls readiness outside submitted BIOs, with class lifetime held until join. */
static void
storage_control_worker(
	void *argument)
{
	struct usb_storage *storage = argument;

	/* Continue while the operation condition remains true. */
	while (!atomic_raw_load_acquire(&storage->control_ready)) {
		/* Checks the atomic raw load acquire result. */
		if (atomic_raw_load_acquire(&storage->control_stopping))
			return;
		kern_thread_block();
	}
	while (!atomic_raw_load_acquire(&storage->control_stopping)) {
		mutex_lock(&storage->control_lock);

		/* Checks the atomic raw load acquire result. */
		if (!atomic_raw_load_acquire(&storage->control_stopping))
			(void)storage_control_step(storage);
		mutex_unlock(&storage->control_lock);

		/* Checks the atomic raw load acquire result. */
		if (!atomic_raw_load_acquire(&storage->control_stopping))
			kern_thread_sleep_until(clock_ticks() +
			    kern_ms_to_ticks(STORAGE_CONTROL_POLL_MS));
	}
}

/* Allocates before disk publication and waits for the attach-ready handshake. */
static int
storage_control_start(
	struct usb_storage *storage)
{
	int error;

	/* Checks the operation status. */
	error = kthread_create(storage_control_worker, storage,
			       SCHED_PRIORITY_DEFAULT,
			       &storage->control_worker);
	if (error == 0)
		thread_start(storage->control_worker);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Never waits with a command/control mutex held; failed joins retain ownership. */
static int
storage_control_stop(
	struct usb_storage *storage)
{
	struct thread *worker;
	uint64_t deadline;
	int error;

	/* Handles the worker availability. */
	worker = storage->control_worker;
	if (worker == NULL)
		return 0;
	atomic_raw_store_release(&storage->control_stopping, 1U);

	/* Wakes the control worker so it sees the stop request. */
	kern_thread_wakeup(worker);
	deadline = clock_ticks() + kern_ms_to_ticks(STORAGE_CONTROL_STOP_MS);
	/* Waits until the worker has ended, or the deadline. */
	if (kern_thread_wait_exit_until(worker, deadline) != 0)
		return EBUSY;

	/* Checks the operation status. */
	error = thread_wait(worker, NULL);
	if (error == 0)
		storage->control_worker = NULL;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Binds this driver to an interface the bus has matched. */
static int
storage_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_id *id)
{
	struct usb_storage *storage;
	uint8_t maximum_lun = 0;
	size_t actual = 0;
	int error, medium_absent = 0;

	(void)id;

	/* Handles the storage availability. */
	storage = kern_malloc(sizeof(*storage));
	if (storage == NULL)
		return ENOMEM;
	kern_memset(storage, 0, sizeof(*storage));
	storage->interface = interface;
	storage->device = drv_usb_interface_device(interface);
	storage->bulk_in = drv_usb_interface_find_endpoint(
		interface, DRV_USB_TRANSFER_BULK, DRV_USB_DIR_IN, NULL);
	storage->bulk_out = drv_usb_interface_find_endpoint(
		interface, DRV_USB_TRANSFER_BULK, DRV_USB_DIR_OUT, NULL);

	/* Handles the bulk in availability. */
	if (storage->bulk_in == NULL || storage->bulk_out == NULL) {
		kern_free(storage);

		/* Failed. */
		return ENODEV;
	}

	(void)mutex_init(&storage->lock, LOCK_RANK_DISK, "usb-storage");
	(void)mutex_init(&storage->control_lock, LOCK_RANK_DEVICE,
			 "usb-storage control");
	spin_init(&storage->sched_lock, LOCK_RANK_DISK, "usb-storage sched");
	waitq_init(&storage->sched_wait, "usb-storage sched");

	/* Checks the operation status. */
	error = storage_urbs_alloc(storage);
	if (error != 0) {
		kern_free(storage);

		/* Failed. */
		return error;
	}

	/*
	 * Asks for the highest LUN.  A card reader has one per slot; a device
	 * that does not answer (many single-LUN sticks stall the request) has
	 * only LUN 0.
	 */
	error = storage_control(storage,
				DRV_USB_DIR_IN | DRV_USB_REQUEST_CLASS |
					DRV_USB_RECIP_INTERFACE,
				USB_MASS_STORAGE_GET_MAX_LUN,
				0,
				drv_usb_interface_number(interface),
				&maximum_lun,
				1,
				1000U,
				&actual);

	/* Keeps only an answer that a Bulk-Only device can give. */
	if (error != 0) {
		/* The request failed: the device has only LUN 0. */
		maximum_lun = 0;
	} else if (actual != 1) {
		/* The answer is not the one byte asked for. */
		maximum_lun = 0;
	} else if (maximum_lun > USB_MASS_STORAGE_LUN_MAX) {
		/* The LUN does not fit the CBW's 4-bit field. */
		maximum_lun = 0;
	}

	/* Every probe pass tries LUN 0 up to this one. */
	storage->maximum_lun = maximum_lun;

	/* Reads the serial number once, here on the attach thread, for the names of the disks. */
	storage_read_serial(storage);

	/* Says that the medium is looked for on every LUN. */
	if (maximum_lun != 0) {
		kern_logf_debug(KERN_LOG_CLASS_USB,
				"usb-storage: %u LUNs; probing each for a medium\n",
				(unsigned)maximum_lun + 1U);
	}

	/* Finds the first LUN with a medium, or learns that every slot is empty. */
	error = storage_probe_luns(storage, &medium_absent);
	if (error != 0 && !medium_absent)
		goto fail;

	/* Handles the medium absent condition. */
	if (medium_absent)
		storage->media_state = STORAGE_ABSENT;

	/* Checks the operation status. */
	error = storage_control_start(storage);
	if (error != 0)
		goto fail;

	/* Handles the medium absent condition. */
	if (!medium_absent) {
		/* Checks the operation status. */
		error = storage_publish_disk(storage);
		if (error != 0)
			goto fail;

		/*
		 * The control worker reads the partition table of the disk
		 * published here, without the command lock held, once the boot
		 * scan of the disks is over.  Until this, a hot-plugged
		 * stick with a table never got its partitions.
		 */
		storage->partitions_pending = STORAGE_TABLE_TRIES;
	}

	(void)drv_usb_interface_set_driver_data(interface, storage);
	atomic_raw_store_release(&storage->control_ready, 1U);

	/* Wakes the control worker now that the driver data is set. */
	kern_thread_wakeup(storage->control_worker);

	/* Says that the reader waits for a medium in any of its LUNs. */
	if (medium_absent && maximum_lun == 0) {
		kern_logf_debug(KERN_LOG_CLASS_USB,
			"usb-storage: LUN 0 has no medium; reader attached "
			"without a disk\n");
	} else if (medium_absent) {
		kern_logf_debug(KERN_LOG_CLASS_USB,
			"usb-storage: LUNs 0-%u have no medium; reader "
			"attached without a disk\n",
			(unsigned)maximum_lun);
	}

	/* Succeeded. */
	return 0;
fail:

	/* Checks the storage control stop result. */
	if (storage_control_stop(storage) != 0) {
		/*
		 * Retain a class owner so a later detach can finish the failed
		 * join.
		 */
		storage->media_state = STORAGE_FAILED;
		(void)drv_usb_interface_set_driver_data(interface, storage);
		kern_logf("usb-storage: attach error=%d; control owner "
			   "retained for stop\n",
			   error);

		/* Succeeded. */
		return 0;
	}

	storage_urbs_free(storage);
	kern_free(storage);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Stops terminal activity without destroying root/swap-referenced media. */
static int
storage_quiesce(
	struct drv_usb_interface *interface)
{
	struct usb_storage *storage;
	int error;

	/* A failed attach may not have published any class owner. */
	storage = drv_usb_interface_driver_data(interface);
	if (storage == NULL)
		return 0;

	/* Excludes media revalidation and waits for the current BOT command. */
	mutex_lock(&storage->control_lock);
	atomic_raw_store_release(&storage->control_stopping, 1U);
	mutex_lock(&storage->lock);
	storage->media_state = STORAGE_FAILED;
	mutex_unlock(&storage->lock);
	mutex_unlock(&storage->control_lock);

	/* Joins without either mutex held; failure keeps the worker and URBs. */
	error = storage_control_stop(storage);
	return error;
}

/* Gives that interface up and everything held for it. */
static int
storage_detach(
	struct drv_usb_interface *interface,
	unsigned flags)
{
	struct usb_storage *storage = drv_usb_interface_driver_data(interface);
	enum storage_removal_step step;
	int revoked;
	int status;
	int force;
	int error;

	/* Handles the storage availability. */
	if (storage == NULL)
		return 0;
	mutex_lock(&storage->control_lock);

	/* Handles the disk availability. */
	if (storage->disk != NULL) {
		/* Handles the storage condition. */
		if (!storage->media_retired) {
			/* A revoked medium is retired, a live disk removed, each only when idle. */
			revoked = 0;
			status = disk_media_status(storage->disk);
			if (status != 0)
				revoked = 1;
			if (revoked) {
				error = partition_retire_media(storage->disk);
			} else {
				error = disk_gone_if_idle(storage->disk);
			}

			/*
			 * A mounted disk whose device was pulled out: its
			 * medium is revoked and its going posted, so that volumed
			 * sees it gone and unmounts it; the USB core tries this
			 * detach again until the disk is idle.
			 */
			force = 0;
			if ((flags & DRV_USB_DETACH_FORCE) != 0U)
				force = 1;
			step = storage_removal_decide(error, force);
			if (step == STORAGE_REMOVAL_REVOKE)
				disk_media_gone(storage->disk);
			if (step != STORAGE_REMOVAL_DESTROY)
				goto unlock;
			storage->media_retired = 1;
		}

		/* Checks the operation status. */
		error = disk_destroy(storage->disk);
		if (error != 0)
			goto unlock;
		storage->disk = NULL;
	}

	atomic_raw_store_release(&storage->control_stopping, 1U);

	mutex_unlock(&storage->control_lock);

	/* Checks the operation status. */
	error = storage_control_stop(storage);
	if (error != 0)
		return error;

	/* Says how many commands were refused; none is sent after this. */
	storage_sent(storage);

	storage_urbs_free(storage);
	kern_free(storage);

	/* Succeeded. */
	return 0;
unlock:

	mutex_unlock(&storage->control_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
