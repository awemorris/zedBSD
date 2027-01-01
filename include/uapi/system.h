/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * /dev/system
 */

#ifndef KERN_UAPI_SYSTEM_H
#define KERN_UAPI_SYSTEM_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>
#include <uapi/blkid.h>
#include <uapi/block.h>
#include <uapi/ioctl.h>

#define KERN_SYSTEM_IOC_GROUP 's'
#define KERN_SYSTEM_SWAP_PAGE_SIZE 4096U

struct system_info {
	uint32_t boot_bios_id;
	uint32_t device_count;
	uint32_t partition_count;
	uint32_t reserved;
};

struct system_device_info {
	uint32_t index;
	uint32_t device_class;
	uint32_t flags;
	uint32_t bios_id;
	uint32_t display_index;
	uint32_t heads;
	uint32_t sectors;
	uint32_t reserved;
};

/*
 * Memory statistics returned by the system statistics call.
 *
 * The vm_ counts are in pages.  vm_dirty and vm_clean split the resident
 * private pages by whether dropping the page needs I/O: a clean page can
 * be dropped without any, a dirty page cannot.  A resident anonymous page
 * is always dirty, because reclaim writes it to swap instead of dropping
 * it.  A resident file page is dirty once it has been written, and clean
 * before.
 */
struct vm_statistics {
	uint64_t physical_total, physical_reserved, physical_allocated,
	    physical_free;
	uint64_t image, heap_fixed, heap_current, heap_peak;
	uint64_t heap_largest_free, heap_largest_failed;
	uint64_t kern_tasks, kern_task_stack_bytes, kern_spaces, kern_page_tables;
	uint64_t vm_resident, vm_anonymous, vm_file, vm_wired, vm_busy,
	    vm_dirty;
	uint64_t vm_clean, vm_swapped, vm_faults, vm_page_in, vm_page_out;
	uint64_t vm_reclaims, vm_io_errors, swap_total, swap_free, swap_extents;
	uint64_t vm_commit_limit, vm_commit_used, vm_commit_available;
};

/*
 * The strict commit's ledgers, returned by KERN_SYSTEM_GET_COMMIT.
 *
 * Sizes are in bytes and the counts are events since boot.  The swappable
 * ledger holds the anonymous memory that may go to swap together with the
 * pinned memory; the pinned ledger holds what never leaves RAM.  An
 * "available" field is what an unprivileged process may still reserve:
 * root and the kernel may go on into the root reserve.  version is
 * VM_COMMIT_STATISTICS_VERSION; a later kernel fills the spare fields and
 * raises it, and a caller reads only the fields its version names.
 * floor_frame and floor_kernel are the free memory a user frame and a
 * kernel allocation must leave; lines_below_floor is the buffer cache
 * that I/O took beneath them, and io_tokens_draining counts the I/O
 * tokens that wait for their last allocation to come back.
 */
#define VM_COMMIT_STATISTICS_VERSION 1U

struct vm_commit_statistics {
	uint32_t version;
	uint32_t reserved;
	uint64_t swappable_limit, swappable_used, swappable_available;
	uint64_t pinned_limit, pinned_used, pinned_available;
	uint64_t kernel_used, pin_used, pages_used, metadata_used;
	uint64_t page_tables_used, threads_used, exec_used, hal_fixed_used;
	uint64_t io_reserve, io_reserve_used, free_reserve, working_minimum;
	uint64_t root_reserve_swappable, root_reserve_pinned;
	uint64_t stalls, metadata_overruns, forced_after_init;
	uint64_t user_refusals, io_overruns, io_waits;
	uint64_t floor_frame, floor_kernel, lines_below_floor, io_tokens_draining;
	uint64_t spare[4];
};

_Static_assert(sizeof(struct vm_commit_statistics) == 280U,
    "commit statistics ABI must be identical on ILP32 and LP64");

/*
 * Debug/validation snapshot.  Counts are live kernel objects, not capacity.
 */
struct system_resource_info {
	uint64_t process, thread, filedesc, file, pipe;
	uint64_t mount, inode, namecache;
	uint64_t vmspace, vm_object, vm_page, swap_slot;
	uint64_t disk, bio, socket, packet, net_device;
};

#define KERN_SYSTEM_PROCESS_COMMAND_MAX 64U
struct process_info {
	int32_t pid;
	int32_t ppid;
	uint32_t uid;
	uint32_t state;
	uint32_t threads;
	uint32_t gid;
	uint64_t virtual_bytes;
	char command[KERN_SYSTEM_PROCESS_COMMAND_MAX];
	uint32_t version;
	uint32_t struct_size;
	int32_t process_group;
	int32_t session;
	int32_t nice_value;
	/*
	 * Zero when the process has no controlling terminal; otherwise the
	 * device number (st_rdev) of that terminal.  A program that tests it
	 * for non-zero, as earlier ones did, still learns whether there is one.
	 */
	uint32_t has_controlling_terminal;
	/* CPU times in 1/KERN_PROCESS_TIMES_HZ of a second (<uapi/process.h>). */
	uint64_t cpu_ticks;
	uint64_t user_ticks;
	uint64_t system_ticks;
	/*
	 * What the process's threads wait for (BUG-788, BUG-789).  They take
	 * the place of reserved[4] of earlier kernels, so the size and the
	 * offsets of the record do not change and a program built before
	 * reads them as zero.
	 *
	 * sleeping_threads is how many threads of the process are asleep in
	 * the kernel; with threads it tells a process that waits from one that
	 * runs (ps shows S when every thread sleeps).  It is given to every
	 * caller.  The other three are given only to a caller whose effective
	 * user is root, and read zero or empty for any other.
	 *
	 * wait_pc is the kernel address the first sleeping thread entered its
	 * sleep from, to be looked up in the kernel image
	 * (llvm-addr2line -e vmunix); zero when no thread sleeps.  wait_name
	 * is the name of the queue that thread waits on, when it has one.
	 * uninterruptible_threads counts the sleeping threads whose sleep a
	 * signal cannot end (a sleep without WAITQ_INTERRUPTIBLE).
	 */
	uint64_t wait_pc;
	uint32_t sleeping_threads;
	uint32_t uninterruptible_threads;
	char wait_name[16];
};

#define KERN_SYSTEM_PROCESS_INFO_VERSION 1U

/*
 * A process's command line (BUG-274): what exec gave it, the arguments
 * after argv[0] each behind one space, cut to fit with the terminating NUL
 * (KERN_SYSTEM_GET_PROCESS_ARGUMENTS); the title it set instead, when it set
 * one (setproctitle).  The caller names the pid; the record carries the
 * version and size of the answer.  Another identity's process answers an
 * empty line, as KERN_SYSTEM_GET_PROCESS hides its command.
 */
#define KERN_SYSTEM_PROCESS_ARGUMENTS_MAX 256U
#define KERN_SYSTEM_PROCESS_ARGUMENTS_VERSION 1U
struct system_process_arguments {
	int32_t pid;
	uint32_t version;
	uint32_t struct_size;
	uint32_t reserved;
	char arguments[KERN_SYSTEM_PROCESS_ARGUMENTS_MAX];
};

#define KERN_SYSTEM_FILE_USAGE_VERSION 1U
#define KERN_SYSTEM_FILE_USAGE_PATH_MAX 256U
#define KERN_SYSTEM_FILE_USAGE_QUERY_MOUNT 0x00000001U
#define KERN_SYSTEM_FILE_USAGE_CWD 0x00000001U
#define KERN_SYSTEM_FILE_USAGE_ROOT 0x00000002U
#define KERN_SYSTEM_FILE_USAGE_EXECUTABLE 0x00000004U
#define KERN_SYSTEM_FILE_USAGE_OPEN 0x00000008U
#define KERN_SYSTEM_FILE_USAGE_MAPPED 0x00000010U
#define KERN_SYSTEM_FILE_USAGE_SOCKET 0x00000020U

struct system_file_usage {
	uint32_t version;
	uint32_t struct_size;
	int32_t cursor_pid;
	int32_t pid;
	uint32_t uid;
	uint32_t usage_flags;
	uint32_t query_flags;
	uint32_t reserved0;
	char path[KERN_SYSTEM_FILE_USAGE_PATH_MAX];
	uint64_t reserved[4];
};

/*
 * Runtime swap control is a zedBSD extension.  The structures deliberately
 * contain no pointer-sized fields so one request number and one layout serve
 * both ILP32 and LP64 processes.
 */
#define KERN_SYSTEM_SWAP_VERSION 1U
#define KERN_SYSTEM_SWAP_SOURCE_COUNT 4U
#define KERN_SYSTEM_SWAP_SOURCE_MAX 256U
#define KERN_SYSTEM_SWAP_UUID_SIZE 8U
#define KERN_SYSTEM_SWAP_LABEL_SIZE 20U

#define KERN_SYSTEM_SWAP_STATE_INACTIVE 0U
#define KERN_SYSTEM_SWAP_STATE_ACTIVE 1U
#define KERN_SYSTEM_SWAP_STATE_DRAINING 2U

struct system_swap_control {
	uint32_t version;
	uint32_t struct_size;
	uint32_t flags;
	uint32_t reserved0;
	char source[KERN_SYSTEM_SWAP_SOURCE_MAX];
	uint32_t reserved[8];
} __attribute__((aligned(4)));

struct system_swap_source_info {
	uint32_t version;
	uint32_t struct_size;
	uint32_t flags;
	uint32_t source_id;
	uint32_t state;
	uint32_t header_version;
	uint32_t total_pages;
	uint32_t used_pages;
	uint8_t uuid[KERN_SYSTEM_SWAP_UUID_SIZE];
	char label[KERN_SYSTEM_SWAP_LABEL_SIZE];
	char source[KERN_SYSTEM_SWAP_SOURCE_MAX];
	uint32_t reserved[8];
} __attribute__((aligned(4)));

_Static_assert(sizeof(struct system_swap_control) == 304U,
    "runtime swap control ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_swap_control, source) == 16U,
    "runtime swap source selector offset is an ABI contract");
_Static_assert(sizeof(struct system_swap_source_info) == 348U,
    "runtime swap source ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_swap_source_info, source) == 60U,
    "runtime swap diagnostic source offset is an ABI contract");

/*
 * One PCI function, found by its position in the kernel's enumeration.
 *
 * The caller sets index and asks for 0, 1, 2 and so on until the request
 * fails with ENOENT.  A machine without PCI answers ENOENT at once.  Names
 * for the vendor, device and class numbers are not in the kernel; a program
 * that wants them brings its own table.  driver is the name of the driver
 * bound to the function, or empty when none is.  Every field has a fixed
 * width, so one layout serves ILP32 and LP64 processes.
 */
#define KERN_SYSTEM_PCI_DRIVER_NAME_MAX 32U

struct system_pci_device_info {
	uint32_t index;
	uint16_t segment;
	uint8_t bus;
	uint8_t device;
	uint8_t function;
	uint8_t revision;
	uint8_t base_class;
	uint8_t subclass;
	uint8_t programming_interface;
	uint8_t header_type;
	uint16_t reserved0;
	uint16_t vendor;
	uint16_t product;
	uint16_t subvendor;
	uint16_t subproduct;
	char driver[KERN_SYSTEM_PCI_DRIVER_NAME_MAX];
	uint32_t reserved[4];
};

_Static_assert(sizeof(struct system_pci_device_info) == 72U,
    "PCI device description ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_pci_device_info, vendor) == 16U,
    "PCI device identity offset is an ABI contract");
_Static_assert(offsetof(struct system_pci_device_info, driver) == 24U,
    "PCI device driver name offset is an ABI contract");

/*
 * One USB device, found by its position in the kernel's enumeration.
 *
 * Asked for the same way as a PCI function: index 0, 1, 2 and so on until
 * ENOENT.  Root hubs are listed too, flagged KERN_SYSTEM_USB_ROOT_HUB, with
 * address 0.  port_path holds the port on each hub from the root hub down,
 * port_depth of them; a device on a root port has depth 1.  The descriptor
 * fields are the device's own.  driver names the drivers bound to its
 * interfaces, separated by commas, or is empty when none is; a list too long
 * for the field is cut short.  Every field has a fixed width, so one layout
 * serves ILP32 and LP64 processes.
 */
#define KERN_SYSTEM_USB_DRIVER_NAME_MAX 32U
#define KERN_SYSTEM_USB_PORT_DEPTH_MAX 7U
#define KERN_SYSTEM_USB_ROOT_HUB 0x01U

#define KERN_SYSTEM_USB_SPEED_UNKNOWN 0U
#define KERN_SYSTEM_USB_SPEED_LOW 1U
#define KERN_SYSTEM_USB_SPEED_FULL 2U
#define KERN_SYSTEM_USB_SPEED_HIGH 3U
#define KERN_SYSTEM_USB_SPEED_SUPER 4U
#define KERN_SYSTEM_USB_SPEED_SUPER_PLUS 5U

struct system_usb_device_info {
	uint32_t index;
	uint16_t bus;
	uint8_t address;
	uint8_t speed;
	uint8_t port_depth;
	uint8_t port_path[KERN_SYSTEM_USB_PORT_DEPTH_MAX];
	uint16_t vendor;
	uint16_t product;
	uint16_t usb_version;
	uint16_t device_version;
	uint8_t device_class;
	uint8_t device_subclass;
	uint8_t device_protocol;
	uint8_t configuration_count;
	uint8_t interface_count;
	uint8_t flags;
	uint16_t reserved0;
	char driver[KERN_SYSTEM_USB_DRIVER_NAME_MAX];
	uint32_t reserved[4];
};

_Static_assert(sizeof(struct system_usb_device_info) == 80U,
    "USB device description ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_usb_device_info, vendor) == 16U,
    "USB device identity offset is an ABI contract");
_Static_assert(offsetof(struct system_usb_device_info, driver) == 32U,
    "USB device driver name offset is an ABI contract");

#define KERN_SYSTEM_GET_INFO                                                 \
	_IOR(KERN_SYSTEM_IOC_GROUP, 1, struct system_info)
#define KERN_SYSTEM_GET_DEVICE                                               \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 2, struct system_device_info)
#define KERN_SYSTEM_GET_VMSTAT                                               \
	_IOR(KERN_SYSTEM_IOC_GROUP, 3, struct vm_statistics)
#define KERN_SYSTEM_HALT _IO(KERN_SYSTEM_IOC_GROUP, 4)
#define KERN_SYSTEM_REBOOT _IO(KERN_SYSTEM_IOC_GROUP, 5)
/* Discards every idle object the page cache keeps, so counts return to a baseline. */
#define KERN_SYSTEM_DROP_CACHES _IO(KERN_SYSTEM_IOC_GROUP, 15)
#define KERN_SYSTEM_GET_RESOURCES                                            \
	_IOR(KERN_SYSTEM_IOC_GROUP, 6, struct system_resource_info)
#define KERN_SYSTEM_GET_PROCESS                                              \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 7, struct process_info)
#define KERN_SYSTEM_GET_FILE_USAGE                                           \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 8, struct system_file_usage)
#define KERN_SYSTEM_SWAP_ADD                                                 \
	_IOW(KERN_SYSTEM_IOC_GROUP, 9, struct system_swap_control)
#define KERN_SYSTEM_SWAP_REMOVE                                              \
	_IOW(KERN_SYSTEM_IOC_GROUP, 10, struct system_swap_control)
#define KERN_SYSTEM_GET_SWAP_SOURCE                                          \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 11, struct system_swap_source_info)
/* Number 12 is KERN_SYSTEM_GET_MOUNTS in <uapi/mountinfo.h>. */
#define KERN_SYSTEM_GET_PCI_DEVICE                                           \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 13, struct system_pci_device_info)
#define KERN_SYSTEM_GET_USB_DEVICE                                           \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 14, struct system_usb_device_info)
/*
 * Turns the machine's power off (ACPI S5 on a PC), after the same
 * preparation as KERN_SYSTEM_HALT.  Only init may ask.  A platform that
 * cannot cut its own power answers EOPNOTSUPP, and the caller halts instead.
 */
#define KERN_SYSTEM_POWEROFF _IO(KERN_SYSTEM_IOC_GROUP, 16)
#define KERN_SYSTEM_GET_PROCESS_ARGUMENTS                                    \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 20, struct system_process_arguments)

/*
 * The system's events (ws132-p002).  An open of /dev/system names the
 * classes of events it wants with KERN_SYSTEM_EVENT_SUBSCRIBE before it
 * reads; read() then gives whole struct system_event records of those
 * classes (a buffer too small for one is refused with EINVAL; an open
 * that has not subscribed is refused with EINVAL), waits for one unless
 * the file is non-blocking (EAGAIN), and poll() is readable while one
 * waits.  Each open keeps up to KERN_SYSTEM_EVENT_QUEUE records: when they
 * overflow the oldest go, and the next read starts with an OVERFLOW event
 * whose value is how many went, after which the reader asks for the
 * present state again (KERN_SYSTEM_GET_POWER, the device lists).
 */
#define KERN_SYSTEM_EVENT_POWER		0x00000001U	/* the power and sleep buttons */
#define KERN_SYSTEM_EVENT_LID		0x00000002U	/* the lid opened or closed */
#define KERN_SYSTEM_EVENT_AC		0x00000004U	/* the AC adapter plugged or unplugged */
#define KERN_SYSTEM_EVENT_BATTERY	0x00000008U	/* a battery's state or information */
#define KERN_SYSTEM_EVENT_DISK		0x00000010U	/* a disk or partition added or removed; a mounted volume that stopped taking writes (CHANGE, value 1) */
#define KERN_SYSTEM_EVENT_INPUT		0x00000020U	/* an input device added or removed */
#define KERN_SYSTEM_EVENT_NETWORK	0x00000040U	/* a network interface added or removed */
#define KERN_SYSTEM_EVENT_USB		0x00000080U	/* a USB device attached or detached; a smart card slot's card in or out (CHANGE) */
#define KERN_SYSTEM_EVENT_CAMERA	0x00000100U	/* a camera added or removed */
#define KERN_SYSTEM_EVENT_AUDIO		0x00000200U	/* a sound device's /dev/dspN added or removed */
#define KERN_SYSTEM_EVENT_FORM		0x00000400U	/* a 2-in-1 folded into a tablet (value 1) or opened into a laptop (0) */
#define KERN_SYSTEM_EVENT_OVERFLOW	0x80000000U	/* events were lost (always delivered) */
#define KERN_SYSTEM_EVENT_CLASSES	0x000007ffU

/* What happened. */
#define KERN_SYSTEM_EVENT_ADD		1U
#define KERN_SYSTEM_EVENT_REMOVE	2U
#define KERN_SYSTEM_EVENT_CHANGE	3U
#define KERN_SYSTEM_EVENT_PRESS		4U

/* The records each open keeps, and the sizes of a record's texts. */
#define KERN_SYSTEM_EVENT_QUEUE		64U
#define KERN_SYSTEM_EVENT_SUBJECT_MAX	32U
#define KERN_SYSTEM_EVENT_DETAIL_MAX	64U

/* The classes an open subscribes to; the reserved words are zero. */
struct system_event_subscription {
	uint32_t classes;
	uint32_t reserved[3];
};

/*
 * One event: its size (sizeof the record), class and action, a value (the
 * lid 1 open, the AC 1 plugged, a battery's percent, the events lost), the
 * kernel's sequence number (one more for each event posted), the time it
 * was posted (CLOCK_MONOTONIC nanoseconds), what it is about ("lid",
 * "power-button", "da0s1", "event5", "ue0", "usb1.3", "dsp1"), and details as
 * space-separated key=value words ("removable=1", "name=...").  A volume that
 * stopped has its disk's name and "stopped=1 mount=PATH", the path to the end
 * of the text (it may hold spaces, and a long one is cut).
 */
struct system_event {
	uint32_t size;
	uint32_t class_bit;
	uint32_t action;
	int32_t value;
	uint64_t sequence;
	uint64_t time_ns;
	char subject[KERN_SYSTEM_EVENT_SUBJECT_MAX];
	char detail[KERN_SYSTEM_EVENT_DETAIL_MAX];
};

_Static_assert(sizeof(struct system_event) == 128U,
    "system event ABI must be identical on ILP32 and LP64");

/*
 * The power's present state: which parts are known (KERN_SYSTEM_POWER_HAS_*),
 * the lid (1 open), the AC adapter (1 plugged), the first battery
 * (percent, 1 charging), and what the machine can do
 * (KERN_SYSTEM_POWER_FLAG_*, ws052-p011: KERN_SYSTEM_POWER_FLAG_CAN_SLEEP
 * when KERN_SYSTEM_SLEEP in the mode KERN_SYSTEM_SLEEP_S0IDLE would not be
 * refused with EOPNOTSUPP), and KERN_SYSTEM_POWER_FLAG_TABLET when the
 * form is known (KERN_SYSTEM_POWER_HAS_FORM) and the machine is folded into a
 * tablet.  An unknown part reads zero; a kernel before the flags reads them
 * zero (it cannot sleep).
 */
#define KERN_SYSTEM_POWER_HAS_LID	0x1U
#define KERN_SYSTEM_POWER_HAS_AC	0x2U
#define KERN_SYSTEM_POWER_HAS_BATTERY	0x4U
#define KERN_SYSTEM_POWER_HAS_FORM	0x8U

#define KERN_SYSTEM_POWER_FLAG_CAN_SLEEP	0x1U
#define KERN_SYSTEM_POWER_FLAG_TABLET		0x2U

struct system_power_info {
	uint32_t known;
	uint32_t lid_open;
	uint32_t ac_online;
	uint32_t battery_percent;
	uint32_t battery_charging;
	uint32_t flags;
	uint32_t reserved[2];
};

_Static_assert(sizeof(struct system_power_info) == 32U,
    "power info ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_power_info, flags) == 20U,
    "power info flags offset is an ABI contract");

#define KERN_SYSTEM_EVENT_SUBSCRIBE                                         \
	_IOW(KERN_SYSTEM_IOC_GROUP, 17, struct system_event_subscription)
#define KERN_SYSTEM_GET_POWER                                               \
	_IOR(KERN_SYSTEM_IOC_GROUP, 18, struct system_power_info)

/*
 * Sleep (S0 idle, ws052, docs/architecture/power-management.md).
 * KERN_SYSTEM_SLEEP with the mode KERN_SYSTEM_SLEEP_S0IDLE sleeps to idle
 * until a wake event; KERN_SYSTEM_SLEEP_DEVICES suspends every device and
 * resumes it again at once, without the processors' low-power idle (the
 * test of the devices' suspend and resume).  On input the mode is set and
 * every other field is zero.
 *
 * The ioctl fails only when no attempt was made: EPERM for a caller that
 * is not root, EBUSY while a sleep is under way, EINVAL for an unknown mode
 * or a field that should be zero, EOPNOTSUPP when the platform cannot
 * sleep in that mode (nothing was touched).  Otherwise it succeeds, and
 * result is zero when the machine slept (S0IDLE) or every device was
 * suspended (DEVICES), else the error that stopped it (EBUSY a busy
 * device, EOPNOTSUPP a driver that cannot suspend), with device naming the
 * device that refused ("pci 0000:00:1b.0 hda"); resume_result is zero when
 * every device came back, else the first error of their resume; wake says
 * why the machine woke (S0IDLE only; KERN_SYSTEM_WAKE_NONE in the DEVICES
 * mode and when the machine did not sleep).
 */
#define KERN_SYSTEM_SLEEP_DEVICES	1U	/* suspend and resume the devices only */
#define KERN_SYSTEM_SLEEP_S0IDLE	2U	/* suspend to idle until a wake event */
#define KERN_SYSTEM_SLEEP_DEVICE_MAX	48U

struct system_sleep_request {
	uint32_t mode;
	int32_t result;
	int32_t resume_result;
	uint32_t wake;
	char device[KERN_SYSTEM_SLEEP_DEVICE_MAX];
};

/* Why the machine woke (struct system_sleep_request's wake). */
#define KERN_SYSTEM_WAKE_NONE		0U
#define KERN_SYSTEM_WAKE_POWER_BUTTON	1U
#define KERN_SYSTEM_WAKE_LID		2U
#define KERN_SYSTEM_WAKE_KEYBOARD	3U	/* the embedded controller's keyboard GPE */
#define KERN_SYSTEM_WAKE_USB		4U	/* xHCI or PCIe PME */
#define KERN_SYSTEM_WAKE_AC		5U
#define KERN_SYSTEM_WAKE_TIMER		6U	/* RTC alarm */
#define KERN_SYSTEM_WAKE_SPURIOUS	7U	/* the limit of spurious wakes was reached */
#define KERN_SYSTEM_WAKE_OTHER		8U

_Static_assert(sizeof(struct system_sleep_request) == 64U,
    "sleep request ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_sleep_request, device) == 16U,
    "sleep request device offset is an ABI contract");

#define KERN_SYSTEM_SLEEP                                                   \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 19, struct system_sleep_request)

/*
 * Gives the screen back to the text console: a quiet boot's logo and spinner
 * go, and the console draws again.  The kernel's messages that
 * KERN_SYSTEM_CONSOLE_LOG turned off stay off the console.  sessiond asks for
 * it when the graphical login cannot start, before init starts the
 * console's getty.  Only root may ask (EPERM); asking again changes
 * nothing.
 */
#define KERN_SYSTEM_SHOW_CONSOLE _IO(KERN_SYSTEM_IOC_GROUP, 21)

/*
 * The firmware's variables: the settings a firmware keeps in its own
 * non-volatile store, such as UEFI's boot entries.  A variable is named by
 * a space and a name, both UTF-8 strings ending in NUL.  On UEFI the space
 * is the vendor GUID in its lowercase text form
 * ("8be4df61-93ca-11d2-aa0d-00e098032b8c" for the global variables) and
 * the name the variable's name; the value is bytes the caller interprets.
 * attributes carries the firmware's own attribute bits (on UEFI
 * EFI_VARIABLE_NON_VOLATILE 1, BOOTSERVICE_ACCESS 2, RUNTIME_ACCESS 4).
 *
 * Only root may ask (EPERM).  A platform whose firmware has no variable
 * store the kernel can reach answers EOPNOTSUPP.
 *
 * KERN_SYSTEM_FIRMWARE_VARIABLE_GET reads one variable into the value_size
 * bytes at value and sets value_size and attributes; a variable larger
 * than value_size is refused with ERANGE and value_size set to its size.
 * ENOENT names a variable that does not exist.
 *
 * KERN_SYSTEM_FIRMWARE_VARIABLE_SET writes value_size bytes from value with
 * attributes; a value_size of zero deletes the variable.
 *
 * KERN_SYSTEM_FIRMWARE_VARIABLE_NEXT replaces space and name with those of
 * the variable after them in the firmware's order; an empty name starts at
 * the first.  ENOENT ends the walk.  value and value_size are not used.
 */
#define KERN_SYSTEM_FIRMWARE_VARIABLE_VERSION		1U
#define KERN_SYSTEM_FIRMWARE_VARIABLE_SPACE_MAX		40U
#define KERN_SYSTEM_FIRMWARE_VARIABLE_NAME_MAX		512U
#define KERN_SYSTEM_FIRMWARE_VARIABLE_VALUE_MAX		65536U

struct system_firmware_variable {
	uint32_t version;
	uint32_t attributes;
	uint32_t value_size;
	uint32_t reserved;
	uint64_t value;
	char space[KERN_SYSTEM_FIRMWARE_VARIABLE_SPACE_MAX];
	char name[KERN_SYSTEM_FIRMWARE_VARIABLE_NAME_MAX];
};

_Static_assert(sizeof(struct system_firmware_variable) == 576U,
    "firmware variable ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_firmware_variable, space) == 24U,
    "firmware variable space offset is an ABI contract");

#define KERN_SYSTEM_FIRMWARE_VARIABLE_GET                                   \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 22, struct system_firmware_variable)
#define KERN_SYSTEM_FIRMWARE_VARIABLE_SET                                   \
	_IOW(KERN_SYSTEM_IOC_GROUP, 23, struct system_firmware_variable)
#define KERN_SYSTEM_FIRMWARE_VARIABLE_NEXT                                  \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 24, struct system_firmware_variable)
#define KERN_SYSTEM_GET_COMMIT                                              \
	_IOR(KERN_SYSTEM_IOC_GROUP, 25, struct vm_commit_statistics)

/*
 * Registered interrupt lines, message vectors, host-owned messages, and
 * per-CPU local interrupts (used by lsirq).
 *
 * This interface is for the base system's ls utilities and is not promised
 * as a stable ABI across releases.
 *
 * The caller sets version to KERN_SYSTEM_INTERRUPT_VERSION, struct_size to
 * sizeof(struct system_interrupt_info), and index to 0, 1, 2 and so on
 * until ENOENT.  Entries are ordered by kind, then irq, then vector.
 */
#define KERN_SYSTEM_INTERRUPT_VERSION		1U
#define KERN_SYSTEM_INTERRUPT_LINE		1U
#define KERN_SYSTEM_INTERRUPT_MSI		2U
#define KERN_SYSTEM_INTERRUPT_MSIX		3U
#define KERN_SYSTEM_INTERRUPT_MESSAGE		4U
#define KERN_SYSTEM_INTERRUPT_LOCAL		5U

#define KERN_SYSTEM_INTERRUPT_SHARED		0x1U
#define KERN_SYSTEM_INTERRUPT_WAKE		0x2U
#define KERN_SYSTEM_INTERRUPT_HOST		0x4U

#define KERN_SYSTEM_INTERRUPT_TRIGGER_UNKNOWN	0U
#define KERN_SYSTEM_INTERRUPT_TRIGGER_EDGE	1U
#define KERN_SYSTEM_INTERRUPT_TRIGGER_LEVEL	2U

#define KERN_SYSTEM_INTERRUPT_POLARITY_UNKNOWN	0U
#define KERN_SYSTEM_INTERRUPT_POLARITY_HIGH	1U
#define KERN_SYSTEM_INTERRUPT_POLARITY_LOW	2U

#define KERN_SYSTEM_INTERRUPT_CONTROLLER_MAX	16U
#define KERN_SYSTEM_INTERRUPT_DEVICE_MAX	32U
#define KERN_SYSTEM_INTERRUPT_NAME_MAX		32U
#define KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS	8U

struct system_interrupt_info {
	uint32_t index;
	uint32_t version;
	uint32_t struct_size;
	uint32_t kind;
	int32_t irq;
	int32_t parent_irq;
	uint32_t vector;
	uint32_t flags;
	uint32_t trigger;
	uint32_t polarity;
	uint64_t count;
	uint64_t affinity[KERN_SYSTEM_INTERRUPT_AFFINITY_WORDS];
	char controller[KERN_SYSTEM_INTERRUPT_CONTROLLER_MAX];
	char device[KERN_SYSTEM_INTERRUPT_DEVICE_MAX];
	char name[KERN_SYSTEM_INTERRUPT_NAME_MAX];
	uint32_t generation;
	uint32_t reserved[3];
};

_Static_assert(sizeof(struct system_interrupt_info) == 208U,
    "interrupt info ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_interrupt_info, count) == 40U,
    "interrupt info count offset is an ABI contract");
_Static_assert(offsetof(struct system_interrupt_info, affinity) == 48U,
    "interrupt info affinity offset is an ABI contract");

#define KERN_SYSTEM_GET_INTERRUPT                                           \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 26, struct system_interrupt_info)

/*
 * Process open files, working/root directories, file-backed memory mappings,
 * and record locks.  This interface is for the base system's ls-family
 * commands and is not promised as a stable ABI.
 */
#define KERN_SYSTEM_PROCESS_FILE_VERSION	1U
/* slot: the walk goes CWD, ROOT, DESCRIPTOR 0..1023, MAPPED 0..; START begins it */
#define KERN_SYSTEM_PROCESS_FILE_START		0U
#define KERN_SYSTEM_PROCESS_FILE_CWD		1U
#define KERN_SYSTEM_PROCESS_FILE_ROOT		2U
#define KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR	3U
#define KERN_SYSTEM_PROCESS_FILE_MAPPED		4U

/* kind: file or descriptor object classification. */
#define KERN_SYSTEM_FILE_KIND_UNKNOWN		0U
#define KERN_SYSTEM_FILE_KIND_REGULAR		1U
#define KERN_SYSTEM_FILE_KIND_DIRECTORY		2U
#define KERN_SYSTEM_FILE_KIND_CHARACTER		3U
#define KERN_SYSTEM_FILE_KIND_BLOCK		4U
#define KERN_SYSTEM_FILE_KIND_FIFO		5U
#define KERN_SYSTEM_FILE_KIND_SYMLINK		6U
#define KERN_SYSTEM_FILE_KIND_SOCKET		7U
#define KERN_SYSTEM_FILE_KIND_PIPE		8U	/* anonymous pipe */
#define KERN_SYSTEM_FILE_KIND_HANDLE		9U	/* kernel handle */

#define KERN_SYSTEM_PROCESS_FILE_DELETED	0x01U	/* no name left */
#define KERN_SYSTEM_PROCESS_FILE_CLOEXEC	0x02U
#define KERN_SYSTEM_PROCESS_FILE_LOCK_READ	0x10U	/* process (POSIX) or description (OFD, flock) holds one */
#define KERN_SYSTEM_PROCESS_FILE_LOCK_WRITE	0x20U
#define KERN_SYSTEM_PROCESS_FILE_LOCK_WHOLE	0x40U
#define KERN_SYSTEM_PROCESS_FILE_PATH_CUT	0x80U
#define KERN_SYSTEM_PROCESS_FILE_PATH_MAX	256U

struct system_process_file {
	uint32_t version;
	uint32_t struct_size;
	int32_t pid;			/* in */
	uint32_t slot;			/* in: slot of the last answer (START to begin); out */
	int32_t index;			/* in: index of the last answer; out: descriptor or mapping's place */
	uint32_t kind;
	uint32_t open_flags;		/* as F_GETFL */
	uint32_t flags;
	uint64_t description;		/* open file description id; 0 for CWD, ROOT, MAPPED */
	uint64_t device;		/* st_dev */
	uint64_t rdev;
	uint64_t inode;			/* as fstat gives */
	uint64_t size;
	int64_t offset;			/* -1 where none */
	uint64_t map_start;		/* MAPPED only */
	uint64_t map_end;
	uint32_t map_prot;
	uint32_t socket_family;		/* AF_*; 0 unless a socket */
	uint32_t socket_type;
	uint32_t socket_protocol;
	uint32_t socket_state;		/* TCP: net.tcpstats's state numbers */
	uint16_t local_port;
	uint16_t remote_port;
	uint8_t local_address[16];	/* IPv4 in the first 4 bytes, network order */
	uint8_t remote_address[16];
	char path[KERN_SYSTEM_PROCESS_FILE_PATH_MAX];	/* fs_path_of; unix socket's bound path; "" when no name */
	uint32_t reserved[4];
};

_Static_assert(sizeof(struct system_process_file) == 424U,
    "process file ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_process_file, description) == 32U,
    "process file description offset is an ABI contract");
_Static_assert(offsetof(struct system_process_file, path) == 152U,
    "process file path offset is an ABI contract");

#define KERN_SYSTEM_PROCESS_LOCK_VERSION	1U
#define KERN_SYSTEM_LOCK_POSIX			1U	/* fcntl F_SETLK: the process owns it */
#define KERN_SYSTEM_LOCK_OFD			2U	/* F_OFD_SETLK: the description owns it */
#define KERN_SYSTEM_LOCK_FLOCK			3U	/* flock: the description owns it, whole file */
#define KERN_SYSTEM_LOCK_READ			1U
#define KERN_SYSTEM_LOCK_WRITE			2U
#define KERN_SYSTEM_LOCK_WAITERS		0x1U	/* someone waits on this file's locks */
#define KERN_SYSTEM_PROCESS_LOCK_PATH_MAX	256U

struct system_process_lock {
	uint32_t version;
	uint32_t struct_size;
	int32_t pid;			/* in */
	int32_t descriptor;		/* in: last answer's (-1 to begin); out */
	uint32_t ordinal;		/* in: last answer's; out: place in that file's list */
	uint32_t kind;
	uint32_t type;
	uint32_t flags;
	int64_t start;
	int64_t end;			/* last byte; INT64_MAX: to the end and beyond */
	uint64_t device;
	uint64_t inode;
	uint64_t description;		/* open file description id for OFD and FLOCK, 0 for POSIX */
	uint64_t size;			/* the file's size now */
	char path[KERN_SYSTEM_PROCESS_LOCK_PATH_MAX];
	uint32_t reserved[4];
};

_Static_assert(sizeof(struct system_process_lock) == 352U,
    "process lock ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_process_lock, start) == 32U,
    "process lock start offset is an ABI contract");
_Static_assert(offsetof(struct system_process_lock, path) == 80U,
    "process lock path offset is an ABI contract");

#define KERN_SYSTEM_GET_PROCESS_FILE                                        \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 27, struct system_process_file)
#define KERN_SYSTEM_GET_PROCESS_LOCK                                        \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 28, struct system_process_lock)

/*
 * One block device or partition in the kernel's table.
 *
 * This interface is for the base ls commands and is not a stable ABI.
 *
 * The caller sets index (0, 1, 2, ... until ENOENT), version
 * (KERN_SYSTEM_BLOCK_VERSION), and struct_size, with all other fields
 * zero.  transport carries DISK_STATS_KIND_* (a partition takes its
 * whole disk's kind), info holds the same fields as BLKGETINFO, and
 * identity carries any cached filesystem and partition identity with
 * identity_known nonzero when present.  vendor, model, and serial name a
 * whole disk's hardware, as its driver learnt it, in printable ASCII; a
 * partition, and a disk whose driver names nothing, leaves them empty.
 * table is the kind of partition table found on the disk ("gpt", "dos",
 * "mac", "sun"), which a partition takes from its disk, or empty.  A
 * kernel that does not fill a field leaves it zero.  generation changes
 * when the set of live disks or partitions changes.  Every field has a
 * fixed width so one layout serves ILP32 and LP64 processes.
 */
#define KERN_SYSTEM_BLOCK_VERSION	1U
#define KERN_SYSTEM_BLOCK_MODEL_MAX	48U
#define KERN_SYSTEM_BLOCK_SERIAL_MAX	32U
#define KERN_SYSTEM_BLOCK_TABLE_MAX	8U
#define KERN_SYSTEM_BLOCK_VENDOR_MAX	12U

struct system_block_info {
	uint32_t index;
	uint32_t version;
	uint32_t struct_size;
	uint32_t transport;
	struct kern_block_info info;
	struct block_identity identity;
	uint32_t identity_known;
	char model[KERN_SYSTEM_BLOCK_MODEL_MAX];
	char serial[KERN_SYSTEM_BLOCK_SERIAL_MAX];
	char table[KERN_SYSTEM_BLOCK_TABLE_MAX];
	uint32_t generation;
	char vendor[KERN_SYSTEM_BLOCK_VENDOR_MAX];
	uint32_t reserved[1];
};

_Static_assert(sizeof(struct system_block_info) == 496U,
    "block table ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_block_info, info) == 16U,
    "block table info offset is an ABI contract");
_Static_assert(offsetof(struct system_block_info, identity) == 104U,
    "block table identity offset is an ABI contract");
_Static_assert(offsetof(struct system_block_info, vendor) == 480U,
    "block table vendor offset is an ABI contract");
_Static_assert(offsetof(struct system_block_info, reserved) == 492U,
    "block table reserved offset is an ABI contract");

#define KERN_SYSTEM_GET_BLOCK                                               \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 29, struct system_block_info)

/*
 * One named POSIX message queue.
 *
 * This interface is for the base ls commands and is not a stable ABI.
 *
 * The caller sets index (a slot of the name table, 0 to
 * KERN_POSIX_MQ_SLOTS - 1 of <uapi/posix-mq.h>), version
 * (KERN_SYSTEM_MQUEUE_VERSION), and struct_size, with all other fields
 * zero.  ENXIO is an empty slot, ENOENT the end.  A queue that was
 * unlinked has no name and is not listed.  messages is the number of
 * queued messages and used_bytes the sum of their lengths; no message is
 * given.  name holds "/", the longest name and the closing NUL.  Every
 * field has a fixed width so one layout serves ILP32 and LP64 processes.
 */
#define KERN_SYSTEM_MQUEUE_VERSION	1U
#define KERN_SYSTEM_MQUEUE_NAME_MAX	264U

struct system_mqueue_info {
	uint32_t index;
	uint32_t version;
	uint32_t struct_size;
	uint32_t uid;
	uint32_t gid;
	uint32_t mode;
	uint32_t messages;
	uint32_t reserved0;
	int64_t maximum_messages;
	int64_t message_size;
	uint64_t used_bytes;
	char name[KERN_SYSTEM_MQUEUE_NAME_MAX];
	uint32_t reserved[4];
};

_Static_assert(sizeof(struct system_mqueue_info) == 336U,
    "message queue table ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_mqueue_info, name) == 56U,
    "message queue table name offset is an ABI contract");

#define KERN_SYSTEM_GET_MQUEUE                                              \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 30, struct system_mqueue_info)

/*
 * Keeps the kernel's messages off the console, or writes them there again.
 * The argument points to one of the two values below.  While they are off,
 * every message is still in the log (dmesg), and a class that the boot
 * parameter kmsg.debug= names is still written to the console.  A boot with
 * kmsg=console or kmsg.debug=all answers success and changes nothing.  A
 * panic and a stop that cannot be stopped are always shown.  On return a
 * message that was being drawn has been drawn whole (unless the console was
 * kept busy for long).  Asking for the same value again succeeds.  init asks
 * for OFF as it starts.
 *
 * Errors: EPERM for a caller that is not root (before the value is read),
 * EFAULT for an argument that cannot be read, EINVAL for another value, and
 * ENOTTY from a kernel without this request.
 */
#define KERN_SYSTEM_CONSOLE_LOG_OFF	0U	/* keep the kernel's messages off the console */
#define KERN_SYSTEM_CONSOLE_LOG_ON	1U	/* write them on the console again */

#define KERN_SYSTEM_CONSOLE_LOG                                             \
	_IOW(KERN_SYSTEM_IOC_GROUP, 31, uint32_t)

/*
 * The memory one process uses.  Set pid, version
 * (KERN_SYSTEM_PROCESS_MEMORY_VERSION) and struct_size, with every other
 * field zero.  All sizes are in bytes, and every field has a fixed width so
 * one layout serves ILP32 and LP64 processes.
 *
 * resident is every page in memory that the process maps, and shared the
 * part of it that files and shared memory hold.  A page that several
 * processes map counts whole in each of them.  Memory of the kernel (page
 * tables), a device's memory that the process maps, and pages on swap are
 * not in it.  A process without an address space has zeros.
 *
 * With KERN_SYSTEM_PROCESS_MEMORY_DETAIL in flags the pages are measured
 * one by one, which takes longer the more memory the process has: unique is
 * the pages no other mapping has, proportional is every page divided by the
 * number of its mappings, and swapped is the pages on swap.  resident and
 * shared are from the same measure then, so unique <= proportional <=
 * resident.  A page that one process maps twice has two mappings.  The sum
 * of proportional over all processes is the memory they map together.  Only
 * root and a caller with the process's user are given these; others have
 * resident and shared alone.
 *
 * gpu_system and gpu_local are the system memory and the GPU's own memory
 * that the GPU drivers hold for the process: the buffers it made, and the
 * page tables and command buffers of its opens.  They are not in resident
 * nor in the fields of the measure, also when the process maps a buffer, so
 * gpu_system can be added to proportional.  gpu_imported is the buffers of
 * other processes that it opened; each is in gpu_system or gpu_local of the
 * process that made it, so it is not to be added to them.  The count is
 * for the process that opened the GPU, and for any caller.
 *
 * valid names the groups of fields that are filled in; a reader shows the
 * others as not known.
 *
 * Errors: EINVAL for another version, size or flag, ENOENT for a pid no
 * process has, and ENOTTY from a kernel without this request.
 */
#define KERN_SYSTEM_PROCESS_MEMORY_VERSION	1U

/* What a caller asks for in flags. */
#define KERN_SYSTEM_PROCESS_MEMORY_DETAIL	0x1U	/* measure the pages */

/* What an answer has, in valid. */
#define KERN_SYSTEM_PROCESS_MEMORY_HAS_RESIDENT	0x1U	/* resident and shared */
#define KERN_SYSTEM_PROCESS_MEMORY_HAS_DETAIL	0x2U	/* proportional, unique and swapped */
#define KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU	0x4U	/* gpu_system, gpu_local and gpu_imported */

struct system_process_memory {
	int32_t pid;
	uint32_t version;
	uint32_t struct_size;
	uint32_t flags;
	uint32_t valid;
	uint32_t reserved0;
	uint64_t resident;
	uint64_t shared;
	uint64_t proportional;
	uint64_t unique;
	uint64_t swapped;
	uint64_t gpu_system;
	uint64_t gpu_local;
	uint64_t gpu_imported;
	uint64_t reserved[4];
};

_Static_assert(sizeof(struct system_process_memory) == 120U,
    "process memory ABI must be identical on ILP32 and LP64");
_Static_assert(offsetof(struct system_process_memory, resident) == 24U,
    "process memory sizes offset is an ABI contract");

#define KERN_SYSTEM_GET_PROCESS_MEMORY                                      \
	_IOWR(KERN_SYSTEM_IOC_GROUP, 32, struct system_process_memory)

#ifdef __cplusplus
}
#endif

#endif
