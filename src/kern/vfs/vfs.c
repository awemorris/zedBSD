/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The VFS bring-up.
 *
 * kern_vfs_init() registers the filesystems and device classes, scans
 * the physical disks for partitions, mounts the boot and swap sources
 * named by the boot parameters, selects the native or overlay root, and
 * mounts the runtime filesystems under it.  Platforms without a boot
 * parameter source fall back to the legacy UFS autoroot.
 */

#include "kern/vfs.h"
#include "kern/boot.h"
#include "kern/disk.h"
#include "kern/block-identity.h"
#include "kern/fat.h"
#include "kern/file.h"
#include "kern/ufs.h"
#include "kern/mount.h"
#include "kern/partition.h"
#include "kern/platform.h"
#include "kern/process.h"
#include "kern/cdev.h"
#include "kern/console-device.h"
#include "kern/input-device.h"
#include <kern/kcrt.h>
#if CONFIG_DRIVER_GRAPHICS_DEVICE
#include "kern/graphics-device.h"
#endif
#include "kern/system-device.h"
#include "kern/memory-device.h"
#include "kern/devfs.h"
#include "kern/tmpfs.h"
#include "kern/overlayfs.h"
#if CONFIG_DRIVER_FS_USERFS
#include "kern/fs/userfs-internal.h"
#endif
#include "kern/loop.h"
#include "kern/klog.h"
#include "kern/inode.h"
#include "kern/swap-boot.h"
#include "kern/swap-control.h"
#include "kern/swap-source.h"
#include "disk-summary.h"
#ifdef INPUT_TEST_INJECT
#include <drivers/generic/input-inject.h>
#endif
#ifdef SECURITY_KEY_TEST_LOOPBACK
#include <drivers/generic/hidraw.h>
#include <drivers/generic/smartcard.h>
#endif
#ifdef BT_TEST_LOOPBACK
#include <drivers/generic/bt-hci.h>
#endif
#ifdef CONFIG_INPUT_BRIDGE
#include <drivers/generic/input-bridge.h>
#endif

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <hal/hal.h>

#include <uapi/sysctl.h>

#define VFS_HIGH __attribute__((section(".hightext")))
/* kern_logf() reaches both the console and the ring buffer. */
#define VFS_LOG(...) kern_logf(__VA_ARGS__)
/*
 * The ordinary progress of the bring-up: kept in the ring, and drawn on the
 * console only when kmsg.debug= names storage.
 */
#define VFS_LOG_DEBUG(...) kern_logf_debug(KERN_LOG_CLASS_STORAGE, __VA_ARGS__)

/*
 * How many times the root volume is mounted read-write while the mount
 * fails with an I/O error, before it is mounted read-only.  The disk's
 * driver has already tried each transfer several times, so a mount that
 * still meets an error may have met a fault that passes (an SD card's
 * data errors come and go); mounting again costs a few reads.
 */
#define VFS_ROOT_READ_WRITE_TRIES 3U

#if !defined(HAL_ARCH_I386) && !defined(HAL_ARCH_X86_64)
#define VFS_LEGACY_NULL_AUTOROOT 1
#endif

/*
 * An overlay root stacks OverlayFS on two loop disks, so a kernel mounts
 * one only when both are built.
 */
#if CONFIG_DRIVER_FS_OVERLAYFS && CONFIG_DRIVER_LOOP
#define VFS_OVERLAY_ROOT 1
#endif

#if defined(HAL_ARCH_ARM64)
#define LEGACY_ROOTFS_IMAGE_PRIMARY "/rootfs.img"
#define LEGACY_ROOTFS_IMAGE_UNIFIED "/rootfs.rp4"
#define LEGACY_DATA_IMAGE "/data.img"
#endif

struct cwdinfo kern_cwdinfo __attribute__((section(".vfs_bss")));
static struct kern_boot_source_context boot_sources
	__attribute__((section(".vfs_bss")));
static struct kern_swap_source_set swap_sources
	__attribute__((section(".vfs_bss")));

struct vfs_swap_control_context {
	struct kern_boot_source_context *boot_sources;
	/* Owned system-lifetime reference; NULL for an overlay root. */
	struct disk *native_root;
};

static struct vfs_swap_control_context swap_control_context
	__attribute__((section(".vfs_bss")));

/* The boot slots shown at /boot/bootN; each is shown at most once. */
static unsigned vfs_boot_slot_published[KERN_BOOT_SOURCE_SLOT_COUNT]
	__attribute__((section(".vfs_bss")));

/*
 * The private mount of the EFI system partition shown at /boot/efi, when
 * no boot slot already holds that partition (WS238).
 *
 * It is made once at boot and kept for the system's lifetime, like the boot
 * slots' mounts; NULL means the ESP is a boot slot's partition, or is not
 * shown.  It lives in .vfs_bss with the other boot-time VFS state.  A
 * kernel built without FAT shows no ESP and has none.
 */
#if CONFIG_DRIVER_FS_FAT
static struct mount *vfs_efi_mount
	__attribute__((section(".vfs_bss")));
#endif

/*
 * The whole disks the boot-time scan reads partition tables from.
 *
 * It has room for every disk the registry can hold, so no disk is left
 * unscanned because of where the bus enumeration put it: the boot stick
 * may come after any number of other disks.  The scan fills it, reads each
 * entry once and drops each reference before it returns, so between scans
 * it holds nothing.  It lives in .vfs_bss with the other boot-time VFS
 * state rather than on the stack, which on the small ports cannot spare a
 * pointer for every possible disk.
 */
static struct disk *vfs_scan_disks[DISK_MAX]
	__attribute__((section(".vfs_bss")));

/*
 * The summary line of the disk the boot-time scan has just read.
 *
 * Only the thread that brings the file systems up writes and reads it, one
 * disk at a time.  It is here rather than on the stack, where the scan's
 * partition entries already take several kilobytes.
 */
static char vfs_disk_summary_text[VFS_DISK_SUMMARY_MAX]
	__attribute__((section(".vfs_bss")));

struct vfs_disk_range {
	struct disk *leaf;
	uint64_t first;
	uint64_t last;
};

#if defined(VFS_OVERLAY_ROOT)
struct vfs_overlay_setup {
	struct path lower_file_path;
	struct path upper_file_path;
	struct path lower_root;
	struct path upper_root;
	struct file *lower_file;
	struct file *upper_file;
	struct disk *lower_loop;
	struct disk *upper_loop;
	struct mount *lower_mount;
	struct mount *upper_mount;
};
#endif

#if defined(VFS_LEGACY_NULL_AUTOROOT) && defined(HAL_ARCH_ARM64)
struct vfs_legacy_overlay_setup {
	struct path lower_root;
	struct path upper_root;
	struct disk *lower_loop;
	struct disk *upper_loop;
	struct mount *boot_mount;
	struct mount *lower_mount;
	struct mount *upper_mount;
};

/*
 * The boot partition the legacy ARM overlay root reads its images from.
 *
 * It is mounted privately and stays mounted for the system's lifetime,
 * because the loop devices under the root read from it.  It is set once,
 * when that root is mounted, and stays NULL for every other root.
 */
static struct mount *vfs_legacy_boot_mount __attribute__((section(".vfs_bss")));
#endif

static int vfs_swap_resolve_path(void *opaque, const char *selector, struct path *result);
static int vfs_swap_resolve_disk(void *opaque, const char *selector, struct disk **result);
static int vfs_disk_range_resolve(struct disk *disk, struct vfs_disk_range *range);
static int vfs_swap_validate_raw(void *opaque, struct disk *candidate);
static int vfs_fail(const char *stage, int error);
static int vfs_ensure_root_directory(const struct path *root, const char *name, mode_t mode);
static int vfs_mount_run(const struct path *root);
static void vfs_publish_boot_filesystems(const struct kern_boot_parameters *parameters);
static void vfs_boot_reference_mark(const char *value, unsigned *referenced);
static void vfs_publish_boot_slot(unsigned index, struct mount *mountp, struct disk *disk);
static int vfs_publish_boot_directory(const char *name, struct mount *mountp);
static void vfs_publish_efi_system_partition(void);
static void vfs_swap_source_added(void *opaque, const char *selector);
static int vfs_bind_boot_mount(struct mount *mountp, const struct path *directory, const char *name);
static void vfs_log_boot_handoff(const struct kern_boot_handoff *handoff, unsigned device_count);
static void vfs_scan_physical_disks(const struct kern_boot_handoff *handoff, struct disk *boot_physical, struct disk **loader_boot_partition);
static void vfs_log_disk_summary(struct disk *disk, const struct partition *entries, int count);
#if defined(VFS_LEGACY_NULL_AUTOROOT)
static VFS_HIGH int ufs_root_marker_matches(struct disk *disk, int *matches);
#if defined(HAL_ARCH_ARM64)
static void vfs_legacy_overlay_setup_init(struct vfs_legacy_overlay_setup *setup);
static int vfs_legacy_overlay_setup_cleanup(struct vfs_legacy_overlay_setup *setup);
static VFS_HIGH int vfs_mount_legacy_arm_overlay(struct disk *boot_partition, struct mount **root_out);
#endif
static VFS_HIGH int vfs_mount_legacy_root(struct disk *boot_partition, struct disk *boot_physical, struct disk **root_disk_out, struct mount **root_out);
#endif
#if defined(VFS_OVERLAY_ROOT)
static void vfs_overlay_setup_init(struct vfs_overlay_setup *setup);
static int vfs_overlay_setup_cleanup(struct vfs_overlay_setup *setup);
static void vfs_overlay_setup_release_transient(struct vfs_overlay_setup *setup);
#endif
static VFS_HIGH int vfs_mount_overlay_root(const struct kern_boot_parameters *parameters, struct mount **root_out);
static VFS_HIGH int vfs_resolve_native_root(const char *selector, struct disk **root_disk_out);
static VFS_HIGH int vfs_mount_native_root(struct disk *disk, struct mount **root_out);
static VFS_HIGH int vfs_mount_root_volume(struct fat_mount_args *args, struct mount **root_out);

static const struct kern_swap_control_resolver_ops vfs_swap_resolver = {
	.resolve_path = vfs_swap_resolve_path,
	.resolve_disk = vfs_swap_resolve_disk,
	.validate_raw = vfs_swap_validate_raw,
	.source_added = vfs_swap_source_added,
};

/* Observes the live root image, independent of retained configuration strings. */
VFS_HIGH int
kern_vfs_root_image_info(struct root_image_info *result)
{
	struct mount *root;
#if defined(VFS_OVERLAY_ROOT)
	struct path lower;
	struct file *backing;
	struct stat status;
	unsigned flags;
	int error, close_error;
#endif

	if (result == NULL)
		return EINVAL;
	kern_memset(result, 0, sizeof(*result));
	result->version = ROOT_IMAGE_VERSION;
	root = mount_root_get_ref();
	if (root == NULL)
		return ENXIO;

#if !defined(VFS_OVERLAY_ROOT)
	/* A kernel without OverlayFS or loop disks has no mounted root image. */
	mount_release(root);
	return 0;
#else
	/* Retain the lower path before inspecting its loop attachment. */
	error = overlay_lower_root_ref(root, &lower);
	if (error == EOPNOTSUPP) {
		mount_release(root);
		return 0;
	}
	if (error != 0) {
		mount_release(root);
		return error;
	}
	result->flags = ROOT_IMAGE_OVERLAY | ROOT_IMAGE_MOUNTED;
	if (lower.p_mount->m_flags & MOUNT_READ_ONLY)
		result->flags |= ROOT_IMAGE_READ_ONLY;
	backing = NULL;
	if (lower.p_mount->m_disk == NULL)
		error = EOPNOTSUPP;
	else {
		result->loop_device = lower.p_mount->m_disk->d_dev;
		error = loop_backing_file_ref(lower.p_mount->m_disk, &backing, &flags);
	}

	/* File identity is retained under its inode lock, never reconstructed by name. */
	if (error == 0) {
		mutex_lock(&backing->f_inode->i_lock);
		error = inode_getattr(backing->f_inode, &status);
		mutex_unlock(&backing->f_inode->i_lock);
		if (error == 0) {
			if (!S_ISREG(status.st_mode) || status.st_size <= 0)
				error = EINVAL;
			else {
				result->backing_device = status.st_dev;
				result->backing_inode = status.st_ino;
				result->backing_bytes = (uint64_t)status.st_size;
				if (flags & LOOP_READ_ONLY)
					result->flags |= ROOT_IMAGE_LOOP_READ_ONLY;
			}
		}
		close_error = file_close(backing);
		if (error == 0)
			error = close_error;
	} else if (error == EOPNOTSUPP) {
		/* An overlay on a plain filesystem is not a mounted root image. */
		error = 0;
	}
	path_release(&lower);
	mount_release(root);
	return error;
#endif
}

/*
 * Brings up the VFS from the boot handoff.
 *
 * Registers the filesystems and devices, scans the disks, mounts the
 * boot and swap sources, selects and mounts the root, and mounts the
 * runtime filesystems, publishing the runtime boot selectors and swap
 * control at the end.
 */
int
kern_vfs_init(
	const struct kern_boot_handoff *handoff,
	const struct kern_boot_device *devices,
	unsigned device_count)
{
	struct disk *boot_physical;
	struct disk *loader_boot_partition;
	struct disk *root_partition;
	struct mount *root_mount;
	struct path root_path;
	const struct kern_boot_parameters *parameters;
	enum kern_boot_root_mode root_mode;
	const char *failure_stage;
	const char *boot_text;
	unsigned skipped_swap;
	unsigned skipped_count;
	unsigned configured_count;
	unsigned i;
	int error;
	int legacy_autoroot;
#if defined(VFS_LEGACY_NULL_AUTOROOT)
	int names_rootpart;
	int names_overlay_root;
	int names_overlay_data;
#endif
	int cleanup_error;
	int swap_error;
	uint32_t total;
	uint32_t free_slots;
	unsigned source_index;
	const struct kern_swap_source *source;
	struct path dev_path;
	struct path shm_path;
	struct mount *shm_mount;
	struct kern_swap_control_registration registration;

	/* Starts before the first stage with nothing mounted. */
	boot_physical = NULL;
	loader_boot_partition = NULL;
	root_partition = NULL;
	root_mount = NULL;
	root_mode = KERN_BOOT_ROOT_NATIVE;
	failure_stage = "initialize root cwd";
	legacy_autoroot = 0;

	/* Sets the table of open files up before anything can open one. */
	error = file_pool_init();
	if (error != 0) {
		error = vfs_fail("file table", error);
		return error;
	}

	/* Rejects a missing handoff or parameter state. */
	if (handoff == NULL) {
		error = vfs_fail("handoff", EINVAL);
		return error;
	}

	parameters = kern_boot_parameters_current();
	if (parameters == NULL) {
		error = vfs_fail("boot parameter state", EINVAL);
		return error;
	}

	/*
	 * Selects the root mode, or the legacy autoroot.  The legacy autoroot
	 * is used without a parameter source, and also with one that names no
	 * root: a board's firmware passes its own line (on the Raspberry Pi,
	 * one written for Linux), which says nothing about zedBSD's root.
	 */
#if defined(VFS_LEGACY_NULL_AUTOROOT)
	legacy_autoroot = !kern_boot_parameters_source_present();
	names_rootpart = kern_boot_parameters_rootpart(parameters) != NULL;
	names_overlay_root = kern_boot_parameters_overlay_root(parameters) != NULL;
	names_overlay_data = kern_boot_parameters_overlay_data(parameters) != NULL;
	if (!names_rootpart && !names_overlay_root && !names_overlay_data)
		legacy_autoroot = 1;
#endif
	if (!legacy_autoroot) {
		error = kern_boot_source_root_mode(
		    kern_boot_parameters_rootpart(parameters),
		    kern_boot_parameters_overlay_root(parameters),
		    kern_boot_parameters_overlay_data(parameters), &root_mode);
		if (error != 0) {
			error = vfs_fail("select root mode", error);
			return error;
		}
	} else {
		VFS_LOG("vfs: no root named by the parameters; using legacy autoroot\n");
	}

	/* Logs the handoff and finds the physical disk the loader booted from. */
	vfs_log_boot_handoff(handoff, device_count);
	for (i = 0; i < device_count; i++) {
		if (devices[i].bios_id == handoff->boot_bios_id) {
			boot_physical = kern_platform_block_device(&devices[i]);
			break;
		}
	}

	/* Initializes mounts while preserving devices published during discovery. */
	mount_reset();
#if CONFIG_DRIVER_LOOP
	(void)loop_init();
#endif
	kern_boot_source_context_init(&boot_sources);
	partition_reset();
#if CONFIG_DRIVER_FS_FAT
	error = filesystem_register(&fat_filesystem_type);
	if (error != 0) {
		error = vfs_fail("register FAT", error);
		return error;
	}
#endif

	error = filesystem_register(&ufs_filesystem_type);
	if (error != 0) {
		error = vfs_fail("register UFS", error);
		return error;
	}

	error = filesystem_register(&devfs_type);
	if (error != 0) {
		error = vfs_fail("register devfs", error);
		return error;
	}

	error = filesystem_register(&tmpfs_type);
	if (error != 0) {
		error = vfs_fail("register tmpfs", error);
		return error;
	}

#if CONFIG_DRIVER_FS_OVERLAYFS
	error = overlayfs_init();
	if (error != 0) {
		error = vfs_fail("register overlayfs", error);
		return error;
	}
#endif

#if CONFIG_DRIVER_FS_USERFS
	error = userfs_init();
	if (error != 0)
		VFS_LOG("vfs: register userfs failed: %d\n", error);
#endif

	drv_input_core_init();

#ifdef CONFIG_INPUT_BRIDGE
	/* Publishes /dev/input/bridge, where the Bluetooth daemon makes its HID devices (ws143-p005). */
	error = drv_input_bridge_register();
	if (error != 0) {
		error = vfs_fail("register input bridge", error);
		return error;
	}
#endif

#ifdef INPUT_TEST_INJECT
	/* Publishes the test-only pen injector of test builds. */
	error = drv_input_inject_register();
	if (error != 0) {
		error = vfs_fail("register input-inject", error);
		return error;
	}
#endif

#ifdef SECURITY_KEY_TEST_LOOPBACK
	/* Publishes the test-only loopback security key of test builds (ws161-p002). */
	error = drv_hidraw_loopback_register();
	if (error != 0) {
		error = vfs_fail("register hidraw-loopback", error);
		return error;
	}

	/* And the test-only loopback smart card (ws161-p003). */
	error = drv_smartcard_loopback_register();
	if (error != 0) {
		error = vfs_fail("register smartcard-loopback", error);
		return error;
	}
#endif

#ifdef BT_TEST_LOOPBACK
	/* Publishes the test-only loopback Bluetooth controller of test builds (ws143-p002). */
	error = drv_bt_hci_loopback_register();
	if (error != 0) {
		error = vfs_fail("register bt-loopback", error);
		return error;
	}
#endif

	/* Publishes the console after the device subsystems are ready. */
	error = console_device_register();
	if (error != 0) {
		error = vfs_fail("register console", error);
		return error;
	}

	error = kern_platform_input_init();
	if (error != 0) {
		error = vfs_fail("initialize platform input", error);
		return error;
	}

#if CONFIG_DRIVER_GRAPHICS_DEVICE
	error = drv_graphics_device_register();
	if (error != 0) {
		error = vfs_fail("register graphics", error);
		return error;
	}

#endif
	error = memory_device_register();
	if (error != 0) {
		error = vfs_fail("register memory devices", error);
		return error;
	}

	error = system_device_register();
	if (error != 0) {
		error = vfs_fail("register system", error);
		return error;
	}

	/* Scans the physical disks and publishes their partitions. */
	vfs_scan_physical_disks(handoff, boot_physical, &loader_boot_partition);

#if defined(VFS_LEGACY_NULL_AUTOROOT)
	/* Discovers the legacy root before retaining any separate boot FAT. */
	if (legacy_autoroot) {
		error = vfs_mount_legacy_root(loader_boot_partition,
					      boot_physical,
					      &root_partition,
					      &root_mount);
		if (error != 0)
			return error;

#if defined(HAL_BOARD_RPI4) || defined(HAL_BOARD_RPI5)
		/*
		 * Keeps the firmware's FAT beside a native UFS root for kernel
		 * updates and the bootlog service's logs.  An overlay already owns its FAT mount, and a root
		 * on the boot partition must not mount that partition twice.
		 */
		if (root_partition != NULL &&
		    root_partition != loader_boot_partition) {
			error = kern_boot_source_context_mount(
			    &boot_sources,
			    parameters,
			    loader_boot_partition,
			    NULL);
			if (error != 0) {
				VFS_LOG("vfs: Raspberry Pi boot FAT unavailable (error %d)\n",
				    error);
			}
		}

#endif
		/*
		 * Legacy root discovery has no swapN parameters, but the runtime
		 * UAPI still owns the same active (initially empty) four-source
		 * manager.
		 */
		kern_swap_source_set_init(&swap_sources);
		error = kern_swap_source_set_activate(&swap_sources);
		if (error != 0) {
			disk_release(root_partition);
			error = vfs_fail("activate legacy runtime swap manager", error);
			return error;
		}

		error = kern_boot_source_retain_configured(&boot_sources);
		if (error != 0) {
			(void)kern_swap_source_set_abort(&swap_sources);
			disk_release(root_partition);
			error = vfs_fail("retain legacy runtime boot slots", error);
			return error;
		}

		goto root_ready;
	}

#endif

	/* Mounts the boot sources named by the parameters. */
	error = kern_boot_source_context_mount(&boot_sources, parameters,
	    loader_boot_partition, hal_get_arch_handoff("boot.selector"));
	if (error != 0) {
		VFS_LOG("vfs: boot%u %s failed (error %d)\n",
		    boot_sources.failure_slot,
		    kern_boot_source_failure_stage_name(
			boot_sources.failure_stage), error);
		if (boot_sources.cleanup_error != 0)
			VFS_LOG("vfs: boot-slot rollback failed (error %d)\n",
			    boot_sources.cleanup_error);
		return error;
	}

	for (i = 0; i < KERN_BOOT_SOURCE_SLOT_COUNT; i++) {
		if (!boot_sources.slot[i].configured)
			continue;
		boot_text = kern_boot_parameters_boot(parameters, i);
		if (boot_text == NULL)
			boot_text = "<loader-origin>";
		VFS_LOG_DEBUG("vfs: boot%u %s -> /dev/%s (private FAT)\n", i, boot_text,
		    boot_sources.slot[i].disk->d_name);
	}

	/* Resolves the native root partition. */
	if (root_mode == KERN_BOOT_ROOT_NATIVE) {
		error = vfs_resolve_native_root(
		    kern_boot_parameters_rootpart(parameters), &root_partition);
		if (error != 0) {
			cleanup_error =
			    kern_boot_source_context_destroy(&boot_sources);
			if (cleanup_error != 0)
				VFS_LOG("vfs: rootpart resolution rollback failed "
				    "(error %d)\n", cleanup_error);
			return error;
		}
	}

	/*
	 * Prepare every selected source before root
	 * selection.  File-backed sources retain their private boot slot; root
	 * selection may then release every unrelated slot without invalidating
	 * swap extents.
	 */
	skipped_swap = 0;
	error = kern_swap_boot_prepare(parameters, &boot_sources, &swap_sources,
	    root_partition, &skipped_swap);
	if (error != 0) {
		VFS_LOG("vfs: swap prepare failed (error %d)\n", error);
		cleanup_error = kern_boot_source_context_destroy(&boot_sources);
		if (cleanup_error != 0)
			VFS_LOG("vfs: swap rollback failed (error %d)\n",
			    cleanup_error);
		disk_release(root_partition);
		return error;
	}

	/*
	 * A raw swap source that aliases the native root was left out above, so
	 * this is only a check of that.
	 */
	if (root_mode == KERN_BOOT_ROOT_NATIVE) {
		error = kern_swap_source_set_validate_native_root(&swap_sources,
		    root_partition);
		if (error != 0) {
			swap_error = kern_swap_source_set_abort(&swap_sources);
			cleanup_error =
			    kern_boot_source_context_destroy(&boot_sources);
			if (swap_error != 0)
				VFS_LOG("vfs: swap alias rollback failed (error %d)\n",
				    swap_error);
			if (cleanup_error != 0)
				VFS_LOG("vfs: swap alias boot-slot rollback failed "
				    "(error %d)\n", cleanup_error);
			disk_release(root_partition);
			error = vfs_fail("validate rootpart swap alias", error);
			return error;
		}
	}

	/*
	 * Runtime `bootN:PATH` is a stable selector, not merely a boot-time
	 * convenience.  Earlier code released every configured slot which was
	 * unrelated to root/boot swap at root selection.  Retain all configured
	 * slots now, while context_destroy can still unwind every private
	 * mount; publication is deferred until the complete VFS namespace is
	 * ready.
	 */
	error = kern_boot_source_retain_configured(&boot_sources);
	if (error != 0) {
		swap_error = kern_swap_source_set_abort(&swap_sources);
		cleanup_error =
		    kern_boot_source_context_destroy(&boot_sources);
		if (swap_error != 0)
			VFS_LOG("vfs: swap retain rollback failed (error %d)\n",
			    swap_error);
		if (cleanup_error != 0)
			VFS_LOG("vfs: boot-slot retain rollback failed (error %d)\n",
			    cleanup_error);
		disk_release(root_partition);
		error = vfs_fail("retain runtime boot slots", error);
		return error;
	}

	/*
	 * Publish the fully prepared aggregate only after a native root has
	 * been resolved and checked against every raw source.  Root mounting
	 * may then release unused boot slots or commit the namespace.  If
	 * publication fails, every retained file source and private FAT mount
	 * can still be unwound by destroying the untouched boot-source context.
	 */
	error = kern_swap_source_set_activate(&swap_sources);
	if (error != 0) {
		swap_error = kern_swap_source_set_abort(&swap_sources);
		if (swap_error != 0)
			VFS_LOG("vfs: swap activation rollback failed (error %d)\n",
			    swap_error);
		cleanup_error = kern_boot_source_context_destroy(&boot_sources);
		if (cleanup_error != 0)
			VFS_LOG("vfs: swap boot-slot rollback failed (error %d)\n",
			    cleanup_error);
		disk_release(root_partition);
		error = vfs_fail("activate swap sources", error);
		return error;
	}

	/* Mounts the root in the selected mode. */
	if (root_mode == KERN_BOOT_ROOT_NATIVE)
		error = vfs_mount_native_root(root_partition, &root_mount);
	else
		error = vfs_mount_overlay_root(parameters, &root_mount);
	if (error != 0) {
		swap_error = kern_swap_source_set_abort(&swap_sources);
		if (swap_error != 0)
			VFS_LOG("vfs: swap rollback failed (error %d)\n",
			    swap_error);
		cleanup_error = kern_boot_source_context_destroy(&boot_sources);
		if (cleanup_error != 0)
			VFS_LOG("vfs: root-selection rollback failed (error %d)\n",
			    cleanup_error);
		disk_release(root_partition);
		return error;
	}

	/* Logs the active swap sources. */
	for (source_index = 0;
	     source_index < KERN_SWAP_SOURCE_COUNT; source_index++) {
		source = &swap_sources.range[source_index].source;
		if (source->ops == NULL)
			continue;
		VFS_LOG("swap: swap%u source=%s slots=%u\n",
		    source->parameter_index,
		    kern_boot_parameters_swap(parameters,
			source->parameter_index), source->slot_count);
	}

	/* Summarizes the sources, also when none is used. */
	configured_count = 0;
	skipped_count = 0;
	for (source_index = 0; source_index < KERN_SWAP_SOURCE_COUNT;
	     source_index++) {
		if (kern_boot_parameters_swap(parameters, source_index) != NULL)
			configured_count++;
		if ((skipped_swap & (1U << source_index)) != 0)
			skipped_count++;
	}

	if (swap_sources.count != 0 &&
	    swap_get_stats(&swap_sources.backend, &total, &free_slots) == 0)
		VFS_LOG("swap: active sources=%u (%u configured, %u not used) total=%u free=%u\n",
		    swap_sources.count, configured_count, skipped_count,
		    total, free_slots);
	else
		VFS_LOG("swap: active sources=%u (%u configured, %u not used)\n",
		    swap_sources.count, configured_count, skipped_count);

#if defined(VFS_LEGACY_NULL_AUTOROOT)
root_ready:
#endif
	/* Makes the root the boot working directory. */
	path_set(&root_path, root_mount, root_mount->m_root);
	error = cwdinfo_init(&kern_cwdinfo, &root_path);
	if (error != 0)
		goto out_root;
	process_attach_boot_cwd(&kern_cwdinfo);

	/* Mounts /tmp, /run, and /dev, creating their directories when possible. */
	VFS_LOG_DEBUG("vfs: mounting runtime filesystems...\n");
	error = vfs_ensure_root_directory(&root_path, "shm", 01777U);
	if (error != 0 && error != EROFS && error != EOPNOTSUPP)
		goto out_root;
	error = vfs_ensure_root_directory(&root_path, "tmp", 01777U);
	if (error != 0 && error != EROFS && error != EOPNOTSUPP)
		goto out_root;
	failure_stage = "mount /tmp";
	error = mount_at("tmpfs", &root_path, "tmp", 0, NULL, NULL);
	if (error != 0)
		goto out_root;
	error = vfs_ensure_root_directory(&root_path, "run", 0755U);
	if (error != 0 && error != EROFS && error != EOPNOTSUPP)
		goto out_root;
	failure_stage = "mount /run";
	error = vfs_mount_run(&root_path);
	if (error != 0)
		goto out_root;
	failure_stage = "mount /dev";
	error = mount_at("devfs", &root_path, "dev", 0, NULL, NULL);
	if (error != 0)
		goto out_root;

	/* Mounts /dev/shm and binds it at /shm. */
	shm_mount = NULL;
	path_init(&dev_path);
	path_init(&shm_path);
	failure_stage = "resolve /dev";
	error = namei_path_at(&kern_cwdinfo, "/dev", &dev_path);
	if (error == 0) {
		failure_stage = "mount /dev/shm";
		error = mount_at("tmpfs", &dev_path, "shm", 0, NULL,
				 &shm_mount);
	}

	if (error == 0) {
		path_set(&shm_path, shm_mount, shm_mount->m_root);
		failure_stage = "bind /dev/shm at /shm";
		error =
		    mount_bind_at(&shm_path, &root_path, "shm", NULL);
	}

	path_release(&shm_path);
	path_release(&dev_path);
	if (error != 0)
		goto out_root;
	VFS_LOG_DEBUG("vfs: runtime filesystems mounted\n");

	/* Shows the boot slots that boot files use at /boot/boot0 to /boot/boot3. */
	vfs_publish_boot_filesystems(parameters);

	/* Shows the ESP the loader came from at /boot/efi. */
	vfs_publish_efi_system_partition();

	/* Discovery publishes devices. Auxiliary filesystems require explicit mounts. */

	/* Publishes the runtime boot selectors and the swap control interface. */
	failure_stage = "publish runtime boot selectors";
	error = kern_boot_source_publish_runtime(&boot_sources);
	if (error != 0)
		goto out_root;
	kern_memset(&swap_control_context, 0,
	    sizeof(swap_control_context));
	swap_control_context.boot_sources = &boot_sources;
	if (root_partition != NULL) {
		disk_ref(root_partition);
		swap_control_context.native_root = root_partition;
	}

	kern_memset(&registration, 0, sizeof(registration));
	registration.sources = &swap_sources;
	registration.resolver = &vfs_swap_resolver;
	registration.resolver_context = &swap_control_context;
	failure_stage = "register runtime swap control";
	error = kern_swap_control_register(&registration);
	if (error != 0) {
		disk_release(swap_control_context.native_root);
		swap_control_context.native_root = NULL;
		goto out_root;
	}

	path_release(&root_path);
	disk_release(root_partition);

	/* Reports the initialized VFS. */
	return 0;

out_root:
	path_release(&root_path);
	disk_release(root_partition);

	/* Reports the failed stage. */
	error = vfs_fail(failure_stage, error);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Resolves a swap path selector: an absolute path or a runtime boot selector. */
static int
vfs_swap_resolve_path(
	void *opaque,
	const char *selector,
	struct path *result)
{
	struct vfs_swap_control_context *context;
	int error;

	/* Rejects a missing context, selector, or result. */
	context = opaque;
	if (context == NULL || selector == NULL || result == NULL)
		return EINVAL;

	/* An absolute path resolves in the root namespace. */
	if (selector[0] == '/') {
		error = namei_path_at(&kern_cwdinfo, selector, result);
		return error;
	}

	/* Reports the failure. */
	error = kern_boot_source_runtime_lookup(context->boot_sources, selector,
	    result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Resolves a swap disk selector through the block identity registry. */
static int
vfs_swap_resolve_disk(
	void *opaque,
	const char *selector,
	struct disk **result)
{
	int error;

	(void)opaque;

	/* Rejects a missing result or an invalid selector. */
	if (result == NULL)
		return EINVAL;
	*result = NULL;
	error = kern_boot_source_selector_validate(selector);
	if (error != 0)
		return error;

	/* Reports the failure. */
	error = block_identity_resolve(selector, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Resolves the first and last block of a disk on its leaf. */
static int
vfs_disk_range_resolve(
	struct disk *disk,
	struct vfs_disk_range *range)
{
	struct disk *first_leaf;
	struct disk *last_leaf;
	uint64_t first;
	uint64_t last;
	int error;

	/* Rejects a missing operand or an empty disk. */
	if (disk == NULL || range == NULL || disk->d_block_count == 0)
		return EINVAL;

	/* Both ends must map onto the same leaf in order. */
	error = disk_resolve_range(disk, 0, 1, &first_leaf, &first);
	if (error != 0)
		return error;
	error = disk_resolve_range(disk, disk->d_block_count - 1U, 1,
	    &last_leaf, &last);
	if (error != 0)
		return error;
	if (first_leaf != last_leaf || last < first)
		return EIO;
	range->leaf = first_leaf;
	range->first = first;
	range->last = last;
	return 0;
}

/* Refuses a raw swap candidate that overlaps the native root. */
static int
vfs_swap_validate_raw(
	void *opaque,
	struct disk *candidate)
{
	struct vfs_swap_control_context *context;
	struct vfs_disk_range root;
	struct vfs_disk_range source;
	int error;

	/* Rejects a missing context or candidate. */
	context = opaque;
	if (context == NULL || candidate == NULL)
		return EINVAL;

	/* An overlay root has no native partition to protect. */
	if (context->native_root == NULL)
		return 0;

	/* Compares the leaf ranges. */
	error = vfs_disk_range_resolve(context->native_root, &root);
	if (error != 0)
		return error;
	error = vfs_disk_range_resolve(candidate, &source);
	if (error != 0)
		return error;
	if ((root.leaf == source.leaf || root.leaf->d_dev == source.leaf->d_dev) &&
	    root.first <= source.last &&
	    source.first <= root.last)
		return EEXIST;
	return 0;
}

/* Logs a failed bring-up stage and passes its error through. */
static int
vfs_fail(
	const char *stage,
	int error)
{
	VFS_LOG("vfs: %s failed (error %d)\n", stage, error);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Makes sure a directory exists under the root, creating it when missing. */
static int
vfs_ensure_root_directory(
	const struct path *root,
	const char *name,
	mode_t mode)
{
	struct componentname component;
	struct inode_creation_request request;
	struct inode *inode;
	int error;

	inode = NULL;

	/* An existing entry must be a directory. */
	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = COMPONENT_LAST;
	error = inode_lookup(root->p_inode, &component, &inode);
	if (error == 0) {
		if (inode->i_type == INODE_DIR)
			error = 0;
		else
			error = ENOTDIR;
		inode_release(inode);
		return error;
	}

	if (error != ENOENT)
		return error;

	/* Creates the directory as a system request. */
	error = inode_creation_request_system(INODE_DIR, mode, 0, 0, 0,
	    &request);
	if (error == 0)
		error = inode_mkdir(root->p_inode, &component, &request, &inode);
	if (inode != NULL)
		inode_release(inode);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Mounts the memory file system of /run, which only root may write.
 *
 * The root of a new tmpfs is for everyone (01777), as /tmp needs.  The
 * daemons put their sockets, locks and directories in /run under fixed
 * names, so no one else may make a name there first.  No process runs yet,
 * so nothing sees /run between the mount and the change of its mode.
 *
 * Returns the error of the mount.  A mode that cannot be set is logged and
 * the boot goes on with /run open to everyone: ending the boot here would
 * leave the machine idle until its power is cycled.
 */
static int
vfs_mount_run(
	const struct path *root)
{
	struct mount *run_mount;
	struct stat attributes;
	int error;

	/* Mounts an empty tmpfs, whose root belongs to root. */
	run_mount = NULL;
	error = mount_at("tmpfs", root, "run", 0, NULL, &run_mount);
	if (error != 0)
		return error;

	/* Leaves its root writable by its owner alone. */
	kern_memset(&attributes, 0, sizeof(attributes));
	attributes.st_mode = S_IFDIR | 0755U;
	error = inode_setattr(run_mount->m_root, &attributes, INODE_ATTR_MODE);
	if (error != 0)
		VFS_LOG("vfs: ERROR: set the mode of /run failed (error %d); every user may write in it\n", error);

	/* Succeeded: /run is mounted, and only root makes names in it unless the log says otherwise. */
	return 0;
}

/*
 * Shows the boot slots that boot files use at /boot/boot0 to /boot/boot3.
 *
 * The kernel keeps each configured boot partition's FAT mounted privately
 * for the system's lifetime, and a second mount of the same partition is
 * refused (BUG-065).  A slot that a bootN: file names -- the overlay root,
 * the overlay data, or only a swap file -- is shown read-write at
 * /boot/bootN on every platform (user decision, 2026-09-27).  Slot 0, the
 * FAT the loader read zedbsd.cfg from, is shown even when no file names it,
 * so that the kernel and zedbsd.cfg can be updated through the
 * running system and a kernel log copied there for another machine to read
 * (the Raspberry Pi 4 since BUG-288, every platform since WS238).  Another
 * slot used only through a direct selector is not shown, and /boot itself
 * is a directory of the root.  The ESP is shown at /boot/efi by
 * vfs_publish_efi_system_partition(); an fstab line for /boot/esp may also
 * adopt the kernel's mount.  Each is a bind of the private mount's root, so
 * the kernel and the namespace share one FAT state, and the files in use
 * stay readable but cannot be changed (the backing claims).  A publication
 * that fails is logged and leaves the mount private; the system boots
 * either way.
 */
static void
vfs_publish_boot_filesystems(
	const struct kern_boot_parameters *parameters)
{
	struct kern_boot_source_slot *slot;
	unsigned referenced[KERN_BOOT_SOURCE_SLOT_COUNT];
	const char *value;
	unsigned index;
	int private;

	/* Nothing is referenced yet. */
	for (index = 0; index < KERN_BOOT_SOURCE_SLOT_COUNT; index++)
		referenced[index] = 0;

	/* Exposes the boot files of slot 0 even when the root is native UFS. */
	referenced[0] = 1;

	/* Marks the slots of the overlay root and data images. */
	value = kern_boot_parameters_overlay_root(parameters);
	vfs_boot_reference_mark(value, referenced);
	value = kern_boot_parameters_overlay_data(parameters);
	vfs_boot_reference_mark(value, referenced);

	/* Marks the slots of the swap files. */
	for (index = 0; index < KERN_SWAP_SOURCE_COUNT; index++) {
		value = kern_boot_parameters_swap(parameters, index);
		vfs_boot_reference_mark(value, referenced);
	}

	/* Shows each held slot that a boot file names. */
	for (index = 0; index < KERN_BOOT_SOURCE_SLOT_COUNT; index++) {
		slot = &boot_sources.slot[index];

		/* Skips a slot that holds no private mount of its own. */
		if (!slot->configured)
			continue;
		if (slot->mount == NULL)
			continue;
		private = mount_is_private(slot->mount);
		if (!private)
			continue;

		/* Lets an fstab mount of the partition show the kernel's mount. */
		(void)mount_private_allow_adoption(slot->mount);

		/* Leaves slots hidden unless their files or the board require them. */
		if (!referenced[index])
			continue;
		vfs_publish_boot_slot(index, slot->mount, slot->disk);
	}

#if defined(VFS_LEGACY_NULL_AUTOROOT) && defined(HAL_ARCH_ARM64)
	/*
	 * The legacy ARM overlay root reads its images from the loader's boot
	 * partition outside the slots; that partition is its boot0.
	 */
	if (vfs_legacy_boot_mount != NULL) {
		(void)mount_private_allow_adoption(vfs_legacy_boot_mount);
		vfs_publish_boot_slot(0, vfs_legacy_boot_mount,
		    vfs_legacy_boot_mount->m_disk);
	}
#endif
}

/* Marks the slot of a bootN: reference; any other value marks nothing. */
static void
vfs_boot_reference_mark(
	const char *value,
	unsigned *referenced)
{
	struct kern_boot_source_reference reference;
	int error;

	/* An absent value names no slot. */
	if (value == NULL)
		return;

	/* A direct selector names no slot. */
	error = kern_boot_source_reference_parse(value, &reference);
	if (error != 0)
		return;

	/* Marks the slot the reference names. */
	referenced[reference.slot] = 1;
}

/*
 * Shows one boot slot's private mount at /boot/bootN.
 *
 * Each slot is shown once: a slot already shown, even one unmounted
 * since, is left alone.  The callers serialize publications: the VFS
 * bring-up before init, and the single swap control operation after it.
 */
static void
vfs_publish_boot_slot(
	unsigned index,
	struct mount *mountp,
	struct disk *disk)
{
	static const char *const names[KERN_BOOT_SOURCE_SLOT_COUNT] = {
		"boot0",
		"boot1",
		"boot2",
		"boot3",
	};
	const char *kind;
	int esp;
	int error;

	/* A slot is shown once. */
	if (vfs_boot_slot_published[index])
		return;

	/* Shows the slot's root at /boot/bootN. */
	error = vfs_publish_boot_directory(names[index], mountp);
	if (error != 0) {
		VFS_LOG("vfs: publish boot%u at /boot/%s failed (error %d); it stays private\n",
		    index, names[index], error);
		return;
	}

	/* Records the slot as shown. */
	vfs_boot_slot_published[index] = 1;

	/* Names the kind of partition in the log. */
	esp = 0;
	if (disk != NULL)
		esp = partition_disk_is_efi_system(disk);
	if (esp)
		kind = "ESP";
	else
		kind = "BOOT";
	VFS_LOG_DEBUG("vfs: boot%u (%s) published at /boot/%s\n", index, kind,
	    names[index]);
}

/*
 * Binds a private boot mount's root at /boot/NAME, making the directories.
 *
 * Reports the first error: the root may be read-only, or the name taken.
 */
static int
vfs_publish_boot_directory(
	const char *name,
	struct mount *mountp)
{
	struct path root_path;
	struct path boot_path;
	int error;

	/* Makes sure /boot exists as a directory of the root. */
	path_init(&root_path);
	path_init(&boot_path);
	error = namei_path_at(&kern_cwdinfo, "/", &root_path);
	if (error == 0)
		error = vfs_ensure_root_directory(&root_path, "boot", 0755U);
	path_release(&root_path);

	/* Makes sure /boot/NAME exists in it. */
	if (error == 0)
		error = namei_path_at(&kern_cwdinfo, "/boot", &boot_path);
	if (error == 0)
		error = vfs_ensure_root_directory(&boot_path, name, 0755U);
	if (error != 0) {
		path_release(&boot_path);
		return error;
	}

	/* Shows the mount's root there. */
	error = vfs_bind_boot_mount(mountp, &boot_path, name);
	path_release(&boot_path);
	if (error != 0)
		return error;

	/* Succeeded: the boot filesystem is visible at /boot/NAME. */
	return 0;
}

/*
 * Shows the EFI system partition the loader was started from at /boot/efi.
 *
 * The loader reports the GPT partition the firmware loaded it from, which
 * on a UEFI boot is the ESP; a partition of any other type, or a boot with
 * no such report (BIOS, MBR), shows nothing (WS238, 2026-10-14 user).  When
 * a boot slot holds the same partition -- an ESP that also carries
 * zedbsd.cfg is boot0 -- /boot/efi is a second bind of that slot's mount,
 * since a partition is mounted only once (BUG-065) and both names then
 * share one FAT state.  Otherwise the ESP is mounted privately here for
 * the system's lifetime, and an fstab line may adopt it.  Every failure is
 * logged and leaves the ESP unshown; the system boots either way.  A
 * kernel built without FAT shows no ESP.
 */
static void
vfs_publish_efi_system_partition(
	void)
{
#if CONFIG_DRIVER_FS_FAT
	struct kern_boot_source_slot *slot;
	struct mount *mountp;
	struct disk *disk;
	enum bootfat_type fat_type;
	const char *selector;
	unsigned index;
	int differs;
	int esp;
	int supported;
	int error;

	/* Only a GPT partition the loader reported can be named. */
	selector = kern_boot_source_selector(0);
	differs = kern_strncmp(selector, "PARTUUID=", 9U);
	if (differs != 0)
		return;

	/* Finds the partition. */
	error = block_identity_resolve(selector, &disk);
	if (error != 0) {
		VFS_LOG("vfs: the loader's partition %s not found (error %d); /boot/efi not shown\n",
		    selector, error);
		return;
	}

	/* Only a partition of the EFI system type is the ESP. */
	esp = partition_disk_is_efi_system(disk);
	if (!esp) {
		disk_release(disk);
		return;
	}

	/* Takes a boot slot's mount of the same partition. */
	mountp = NULL;
	for (index = 0; index < KERN_BOOT_SOURCE_SLOT_COUNT; index++) {
		slot = &boot_sources.slot[index];
		if (!slot->configured || slot->mount == NULL)
			continue;
		if (slot->disk->d_dev == disk->d_dev) {
			mountp = slot->mount;
			break;
		}
	}

	/* Mounts the ESP privately when no slot holds it. */
	if (mountp == NULL) {
		error = fat_probe_type(disk, &fat_type);
		if (error == 0) {
			supported = kern_boot_source_fat_type_supported(fat_type);
			if (!supported)
				error = EOPNOTSUPP;
		}

		if (error == 0)
			error = mount_private("fat", disk, 0, NULL, &vfs_efi_mount);
		if (error != 0) {
			disk_release(disk);
			VFS_LOG("vfs: mount the ESP failed (error %d); /boot/efi not shown\n",
			    error);
			return;
		}

		/* Lets an fstab mount of the ESP show the kernel's mount. */
		(void)mount_private_allow_adoption(vfs_efi_mount);
		mountp = vfs_efi_mount;
	}

	/* The mount holds its own disk reference. */
	disk_release(disk);

	/* Shows the ESP's root at /boot/efi. */
	error = vfs_publish_boot_directory("efi", mountp);
	if (error != 0) {
		VFS_LOG("vfs: publish the ESP at /boot/efi failed (error %d)\n",
		    error);
		return;
	}

	/* Records where the ESP went in the log. */
	if (mountp == vfs_efi_mount)
		VFS_LOG_DEBUG("vfs: ESP published at /boot/efi\n");
	else
		VFS_LOG_DEBUG("vfs: ESP (boot%u) published at /boot/efi\n", index);
#endif
}

/*
 * Shows the boot slot of a swap file added while the system runs.
 *
 * A swap file named as bootN:PATH makes its slot one that a boot file
 * uses, so it is shown at /boot/bootN like the slots the boot parameters
 * name.  The swap control calls this within its single operation.
 */
static void
vfs_swap_source_added(
	void *opaque,
	const char *selector)
{
	struct kern_boot_source_reference reference;
	struct kern_boot_source_slot *slot;
	int private;
	int error;

	/* The slots live in this file; the context is not needed. */
	(void)opaque;

	/* Only a bootN: reference names a slot. */
	if (selector == NULL)
		return;
	error = kern_boot_source_reference_parse(selector, &reference);
	if (error != 0)
		return;

	/* The slot must hold a private mount of its own. */
	slot = &boot_sources.slot[reference.slot];
	if (!slot->configured)
		return;
	if (slot->mount == NULL)
		return;
	private = mount_is_private(slot->mount);
	if (!private)
		return;

	/* Shows it at /boot/bootN. */
	vfs_publish_boot_slot(reference.slot, slot->mount, slot->disk);
}

/* Binds the root of a private boot mount under a name in a directory. */
static int
vfs_bind_boot_mount(
	struct mount *mountp,
	const struct path *directory,
	const char *name)
{
	struct path source;
	int error;

	/* Names the private mount's root as the bind's source. */
	path_init(&source);
	path_set(&source, mountp, mountp->m_root);

	/* Binds it; the bind holds its own reference on the private mount. */
	error = mount_bind_at(&source, directory, name, NULL);
	path_release(&source);
	if (error != 0)
		return error;

	/* Succeeded: the boot filesystem is visible under the name. */
	return 0;
}

/* Logs the boot device and partition the loader handed off. */
static void
vfs_log_boot_handoff(
	const struct kern_boot_handoff *handoff,
	unsigned device_count)
{
	if (handoff->version == KERN_HANDOFF_VERSION_MULTIBOOT &&
	    handoff->boot_partition_scheme == KERN_PARTITION_SCHEME_SUN) {
		/* The loader named a slice of a Sun-labelled disk. */
		VFS_LOG_DEBUG("vfs: boot BIOS=%02x Sun slice=%u devices=%u\n",
			handoff->boot_bios_id, handoff->boot_partition_index,
			device_count);
	} else if (handoff->version == KERN_HANDOFF_VERSION_MULTIBOOT &&
	    handoff->boot_partition_scheme != KERN_PARTITION_SCHEME_LBA) {
		/* The partition index is unknown when the loader could not tell. */
		if (handoff->boot_partition_scheme ==
		    KERN_PARTITION_SCHEME_MBR &&
		    handoff->boot_partition_index ==
		    KERN_PARTITION_INDEX_UNKNOWN)
			VFS_LOG_DEBUG(
			    "vfs: boot BIOS=%02x MBR partition=unknown devices=%u\n",
			    handoff->boot_bios_id, device_count);
		else if (handoff->boot_partition_scheme ==
		    KERN_PARTITION_SCHEME_MBR)
			VFS_LOG_DEBUG(
			    "vfs: boot BIOS=%02x MBR partition=%u devices=%u\n",
			    handoff->boot_bios_id,
			    handoff->boot_partition_index, device_count);
		else if (handoff->boot_partition_scheme ==
		    KERN_PARTITION_SCHEME_GPT &&
		    handoff->boot_partition_index ==
		    KERN_PARTITION_INDEX_UNKNOWN)
			VFS_LOG_DEBUG(
			    "vfs: boot BIOS=%02x GPT partition=unknown devices=%u\n",
			    handoff->boot_bios_id, device_count);
		else
			VFS_LOG_DEBUG(
			    "vfs: boot BIOS=%02x scheme=%u partition=%u devices=%u\n",
			    handoff->boot_bios_id,
			    handoff->boot_partition_scheme,
			    handoff->boot_partition_index, device_count);
	} else if (handoff->version == KERN_HANDOFF_VERSION_X68K) {
		VFS_LOG_DEBUG("vfs: boot SCSI=%u X68k partition=%u devices=%u\n",
			handoff->boot_bios_id, handoff->boot_partition_index,
			device_count);
	} else {
		/* The loader named its partition by a whole-disk LBA. */
		VFS_LOG_DEBUG("vfs: boot BIOS=%02X partition LBA=%u devices=%u\n",
			handoff->boot_bios_id, handoff->boot_partition_lba,
			device_count);
	}
}

/* Scans the physical disks, publishes their partitions, and finds the loader's. */
static void
vfs_scan_physical_disks(
	const struct kern_boot_handoff *handoff,
	struct disk *boot_physical,
	struct disk **loader_boot_partition)
{
	struct disk **physical;
	struct partition entries[PARTITION_MAX];
	struct disk_geometry geometry;
	struct disk *disk;
	const char *boot_name;
	unsigned physical_count;
	unsigned skipped;
	unsigned empty;
	unsigned i;
	int geometry_error;
	int partition_error;
	int count;
	int slot;
	int matches;

	physical = vfs_scan_disks;
	physical_count = 0;
	skipped = 0;

	/*
	 * Collects every whole disk before any partition is published, so
	 * the partitions this scan adds to the registry are not walked as
	 * disks of their own.  The walk ends where the registry does, and
	 * the array holds as many disks as the registry can, so a disk is
	 * skipped only if the registry has changed underneath the walk.
	 */
	for (i = 0;
	     ;
	     i++) {
		disk = disk_at(i);
		if (disk == NULL)
			break;

		/* A partition is published by the scan of its whole disk. */
		if ((disk->d_flags & DISK_PARTITION) != 0) {
			disk_release(disk);
			continue;
		}

		/* A disk that does not fit is named, never dropped in silence. */
		if (physical_count == DISK_MAX) {
			VFS_LOG("vfs: %s not scanned: more than %u disks\n",
				disk->d_name, DISK_MAX);
			skipped++;
			disk_release(disk);
			continue;
		}

		physical[physical_count++] = disk;
	}

	/* Reports the disk the loader named and how many disks are read. */
	if (boot_physical != NULL)
		boot_name = boot_physical->d_name;
	else
		boot_name = "none";
	VFS_LOG_DEBUG("vfs: native boot disk=%s physical disks=%u\n", boot_name,
		physical_count);

	/* Says how many disks the scan could not hold. */
	if (skipped != 0)
		VFS_LOG("vfs: %u disks not scanned\n", skipped);

	/* Scans each disk's partition table and publishes its entries. */
	for (i = 0; i < physical_count; i++) {
		geometry_error =
		    disk_ioctl(physical[i], DISK_IOCTL_GET_GEOMETRY, &geometry);
		count = partition_scan(physical[i], entries, PARTITION_MAX);
		if (geometry_error == 0)
			VFS_LOG_DEBUG(
			    "vfs: scan %s H/S=%u/%u blocks=%u: %d entries\n",
			    physical[i]->d_name, geometry.heads,
			    geometry.sectors_per_track,
			    (uint32_t)physical[i]->d_block_count, count);
		else
			VFS_LOG_DEBUG("vfs: scan %s: %d entries\n",
				physical[i]->d_name, count);
		if (count < 0) {
			/* The console still says what the disk is, and why. */
			vfs_log_disk_summary(physical[i], entries, count);
			disk_release(physical[i]);
			physical[i] = NULL;
			continue;
		}

		/*
		 * Publishes the entries that hold blocks.  A table with fixed
		 * slots (PC-98 has sixteen) reports its unused ones as empty
		 * entries, so they are counted into one line after the loop
		 * rather than named one per line on a slow console.
		 */
		empty = 0;
		for (slot = 0; slot < count; slot++) {
			/*
			 * The entries are reused from disk to disk; only a
			 * publication below may leave a disk in one, which is
			 * what the summary takes for a partition.
			 */
			entries[slot].p_disk = NULL;
			if (entries[slot].p_block_count == 0) {
				empty++;
				continue;
			}

			partition_error = partition_create_disk(&entries[slot]);
			if (partition_error != 0) {
				VFS_LOG("vfs: %s partition %u create failed "
				    "(error %d)\n", physical[i]->d_name,
				    entries[slot].p_index + 1U, partition_error);
				continue;
			}

			VFS_LOG_DEBUG(
			    "vfs: %s partition %u start=%08X:%08X "
			    "data=%08X:%08X blocks=%08X:%08X\n",
			    physical[i]->d_name, entries[slot].p_index + 1U,
			    (uint32_t)(entries[slot].p_start_block >> 32),
			    (uint32_t)entries[slot].p_start_block,
			    (uint32_t)(entries[slot].p_data_block >> 32),
			    (uint32_t)entries[slot].p_data_block,
			    (uint32_t)(entries[slot].p_block_count >> 32),
			    (uint32_t)entries[slot].p_block_count);

			/* The loader's partition is matched by the scheme it reported. */
			if (physical[i] != boot_physical)
				continue;
			matches = 0;
			if (handoff->version == KERN_HANDOFF_VERSION_MULTIBOOT &&
			    handoff->boot_partition_scheme ==
			    KERN_PARTITION_SCHEME_MBR &&
			    entries[slot].p_index + 1U ==
			    handoff->boot_partition_index)
				matches = 1;
			else if (handoff->version == KERN_HANDOFF_VERSION_MULTIBOOT &&
			    handoff->boot_partition_scheme ==
			    KERN_PARTITION_SCHEME_SUN &&
			    entries[slot].p_index == handoff->boot_partition_index)
				matches = 1;
			else if (handoff->version == KERN_HANDOFF_VERSION_MULTIBOOT &&
			    handoff->boot_partition_scheme ==
			    KERN_PARTITION_SCHEME_APM &&
			    entries[slot].p_index + 1U ==
			    handoff->boot_partition_index)
				matches = 1;
			else if (handoff->version == KERN_HANDOFF_VERSION_X68K &&
			    handoff->boot_partition_scheme ==
			    KERN_PARTITION_SCHEME_X68K &&
			    entries[slot].p_index + 1U ==
			    handoff->boot_partition_index &&
			    entries[slot].p_start_block ==
			    handoff->boot_partition_lba)
				matches = 1;
			else if (handoff->boot_partition_scheme ==
			    KERN_PARTITION_SCHEME_LBA &&
			    entries[slot].p_start_block ==
			    handoff->boot_partition_lba)
				matches = 1;
			if (matches)
				*loader_boot_partition = entries[slot].p_disk;
		}

		/* Says how many entries held no blocks and were not published. */
		if (empty != 0)
			VFS_LOG_DEBUG("vfs: %s: %u partition entries have zero blocks; "
			    "not published\n", physical[i]->d_name, empty);

		/* Says on the console what the disk is and what it holds. */
		vfs_log_disk_summary(physical[i], entries, count);
		disk_release(physical[i]);
		physical[i] = NULL;
	}
}

/* Writes on the console the one line that tells what a scanned disk is. */
static void
vfs_log_disk_summary(
	struct disk *disk,
	const struct partition *entries,
	int count)
{
	char table[8];

	/* Takes the kind of table the scan recorded. */
	disk_copy_table(disk, table, sizeof(table));

	/* Writes the line. */
	vfs_disk_summary(vfs_disk_summary_text, sizeof(vfs_disk_summary_text), disk, table, entries, count);
	VFS_LOG("%s\n", vfs_disk_summary_text);
}

#if defined(VFS_LEGACY_NULL_AUTOROOT)
/* Tests whether a disk carries the legacy UFS root marker file. */
static VFS_HIGH int
ufs_root_marker_matches(
	struct disk *disk,
	int *matches)
{
	static const char expected[] = "zedBSD ufs root v1\n";
	struct mount *mountp;
	struct path marker;
	struct file *file;
	char value[sizeof(expected)];
	ssize_t count;
	int error;

	mountp = NULL;
	file = NULL;

	/* A disk that is not a UFS filesystem simply does not match. */
	*matches = 0;
	path_init(&marker);
	error = mount_private("ufs", disk, MOUNT_READ_ONLY, NULL, &mountp);
	if (error == EOPNOTSUPP)
		return 0;

	/* A UFS volume that cannot be read is not taken for the root, and the log says so (BUG-312). */
	if (error == EINVAL || error == EROFS) {
		VFS_LOG("vfs: %s: a UFS volume that could not be mounted read-only (error %d) is not taken for the root\n", disk->d_name, error);
		return 0;
	}
	if (error != 0)
		return error;

	/* Reads the marker file when it exists. */
	error = mount_private_lookup(mountp, "etc/zedbsd-root", &marker);
	if (error == ENOENT || error == ENOTDIR) {
		error = 0;
		goto out;
	}

	if (error != 0)
		goto out;
	error = file_open_resolved(&marker, O_RDONLY, &file);
	if (error != 0)
		goto out;
	count = file_read(file, value, sizeof(value));
	if (count < 0) {
		error = (int)-count;
		goto out;
	}

	*matches = count == (ssize_t)(sizeof(expected) - 1U) &&
		   kern_memcmp(value, expected, sizeof(expected) - 1U) == 0;
out:
	if (file != NULL)
		(void)file_close(file);
	path_release(&marker);
	if (unmount_private(mountp) != 0 && error == 0)
		error = EBUSY;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

#if defined(HAL_ARCH_ARM64)
/* Clears a legacy overlay setup. */
static void
vfs_legacy_overlay_setup_init(
	struct vfs_legacy_overlay_setup *setup)
{
	kern_memset(setup, 0, sizeof(*setup));
	path_init(&setup->lower_root);
	path_init(&setup->upper_root);
}

/* Releases everything a legacy overlay setup holds, reporting the first error. */
static int
vfs_legacy_overlay_setup_cleanup(
	struct vfs_legacy_overlay_setup *setup)
{
	int error;
	int first_error;

	first_error = 0;

	/* Releases in the reverse order of acquisition. */
	path_release(&setup->upper_root);
	path_release(&setup->lower_root);
	if (setup->upper_mount != NULL) {
		error = unmount_private(setup->upper_mount);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->upper_mount = NULL;
	}

	if (setup->lower_mount != NULL) {
		error = unmount_private(setup->lower_mount);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->lower_mount = NULL;
	}

	if (setup->upper_loop != NULL) {
		error = loop_detach(setup->upper_loop);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->upper_loop = NULL;
	}

	if (setup->lower_loop != NULL) {
		error = loop_detach(setup->lower_loop);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->lower_loop = NULL;
	}

	if (setup->boot_mount != NULL) {
		error = unmount_private(setup->boot_mount);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->boot_mount = NULL;
	}

	return first_error;
}

/* Mounts the legacy ARM root overlay from images on the boot partition. */
static VFS_HIGH int
vfs_mount_legacy_arm_overlay(
	struct disk *boot_partition,
	struct mount **root_out)
{
	struct vfs_legacy_overlay_setup setup;
	struct overlay_mount_args args;
	struct path boot_root;
	const char *stage;
	int cleanup_error;
	int error;

	stage = "mount legacy boot partition";

	/* Mounts the boot partition privately to reach the images. */
	vfs_legacy_overlay_setup_init(&setup);
	path_init(&boot_root);
	error = mount_private("auto", boot_partition, 0, NULL,
	    &setup.boot_mount);
	if (error != 0)
		goto fail;
	path_set(&boot_root, setup.boot_mount, setup.boot_mount->m_root);

	/* Attaches the root image under either of its names; none means no overlay. */
	stage = "attach legacy rootfs image";
	error = loop_attach_path(&boot_root, LEGACY_ROOTFS_IMAGE_PRIMARY,
	    LOOP_READ_ONLY, &setup.lower_loop);
	if (error == ENOENT)
		error = loop_attach_path(&boot_root, LEGACY_ROOTFS_IMAGE_UNIFIED,
		    LOOP_READ_ONLY, &setup.lower_loop);
	if (error == ENOENT && setup.lower_loop == NULL) {
		path_release(&boot_root);
		cleanup_error = vfs_legacy_overlay_setup_cleanup(&setup);
		if (cleanup_error != 0) {
			error = vfs_fail("release legacy boot mount", cleanup_error);
			return error;
		}

		return ENOENT;
	}

	if (error != 0)
		goto fail;

	/* Attaches the data image read-write. */
	stage = "attach legacy data image";
	error = loop_attach_path(&boot_root, LEGACY_DATA_IMAGE, LOOP_READ_WRITE,
	    &setup.upper_loop);
	path_release(&boot_root);
	if (error != 0)
		goto fail;
	VFS_LOG_DEBUG("vfs: %s <- legacy rootfs image (private, read-only)\n",
	    setup.lower_loop->d_name);
	VFS_LOG_DEBUG("vfs: %s <- legacy data image (private, read-write)\n",
	    setup.upper_loop->d_name);

	/* Mounts both images and stacks the overlay as the root. */
	stage = "mount legacy rootfs image";
	error = mount_private("auto", setup.lower_loop, MOUNT_READ_ONLY, NULL,
	    &setup.lower_mount);
	if (error != 0)
		goto fail;
	stage = "mount legacy data image";
	error = mount_private("auto", setup.upper_loop, 0, NULL,
	    &setup.upper_mount);
	if (error != 0)
		goto fail;
	path_set(&setup.lower_root, setup.lower_mount,
	    setup.lower_mount->m_root);
	path_set(&setup.upper_root, setup.upper_mount,
	    setup.upper_mount->m_root);
	kern_memset(&args, 0, sizeof(args));
	args.upper = setup.upper_root;
	args.lower = setup.lower_root;
	args.flags = OVERLAY_READ_WRITE;
	stage = "mount legacy root overlay";
	error = mount_root_create("overlay", 0, &args, root_out);
	if (error != 0)
		goto fail;
	VFS_LOG_DEBUG("vfs: root=legacy-overlay lower=%s upper=%s\n",
	    setup.lower_loop->d_name, setup.upper_loop->d_name);

	/* Keeps the boot partition's mount so that it can be shown at /boot. */
	vfs_legacy_boot_mount = setup.boot_mount;
	path_release(&setup.upper_root);
	path_release(&setup.lower_root);
	return 0;

fail:
	/* Undoes the partial setup, reporting a cleanup that also failed. */
	path_release(&boot_root);
	cleanup_error = vfs_legacy_overlay_setup_cleanup(&setup);
	if (cleanup_error != 0)
		VFS_LOG("vfs: %s cleanup failed (error %d)\n", stage,
		    cleanup_error);

	/* Reports the stage that failed. */

	/* Reports the failure. */
	error = vfs_fail(stage, error);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
#endif

/* Mounts the legacy root: a marked UFS partition, an ARM overlay, or the boot partition. */
static VFS_HIGH int
vfs_mount_legacy_root(
	struct disk *boot_partition,
	struct disk *boot_physical,
	struct disk **root_disk_out,
	struct mount **root_out)
{
	struct disk *root_partition;
	struct fat_mount_args args;
	unsigned index;
	int error;
	const struct partition *partition;
	int matches;

	root_partition = NULL;
	kern_memset(&args, 0, sizeof(args));

	/* The loader must have identified its boot partition. */
	*root_disk_out = NULL;
	*root_out = NULL;
	if (boot_partition == NULL) {
		error = vfs_fail("find loader boot partition", ENXIO);
		return error;
	}

	/* Looks for exactly one marked UFS root among the sibling partitions. */
	for (index = 0; index < partition_count(); index++) {
		partition = partition_at(index);
		matches = 0;
		if (partition == NULL ||
		    partition->p_disk == NULL ||
		    partition->p_disk == boot_partition ||
		    partition->p_parent != boot_physical)
			continue;

		/* Says which partition is read, so a disk that stops answering is named. */
		VFS_LOG("vfs: looking for the root marker on %s\n", partition->p_disk->d_name);
		error = ufs_root_marker_matches(partition->p_disk, &matches);
		if (error != 0) {
			error = vfs_fail("inspect legacy UFS root candidate", error);
			return error;
		}

		if (!matches)
			continue;
		if (root_partition != NULL) {
			error = vfs_fail("ambiguous legacy UFS root candidates",
			    EINVAL);
			return error;
		}

		root_partition = partition->p_disk;
	}

#if defined(HAL_ARCH_ARM64)
	/* Without a UFS root, ARM tries the image overlay. */
	if (root_partition == NULL) {
		error = vfs_mount_legacy_arm_overlay(boot_partition, root_out);
		if (error == 0)
			return 0;
		if (error != ENOENT)
			return error;
	}

#endif

	/* Mounts the UFS root when one was found. */
	if (root_partition != NULL) {
		disk_ref(root_partition);
		args.fspec = root_partition->d_name;
		error = vfs_mount_root_volume(&args, root_out);
		if (error != 0) {
			disk_release(root_partition);
			error = vfs_fail("mount legacy UFS root", error);
			return error;
		}

		*root_disk_out = root_partition;
		return 0;
	}

	/* Otherwise the boot partition itself is the root. */
	args.fspec = boot_partition->d_name;
	error = mount_root_create("auto", 0, &args, root_out);
	if (error != 0) {
		error = vfs_fail("mount legacy boot partition root", error);
		return error;
	}

	disk_ref(boot_partition);
	*root_disk_out = boot_partition;
	return 0;
}
#endif

#if defined(VFS_OVERLAY_ROOT)
/* Clears an overlay setup. */
static void
vfs_overlay_setup_init(
	struct vfs_overlay_setup *setup)
{
	kern_memset(setup, 0, sizeof(*setup));
	path_init(&setup->lower_file_path);
	path_init(&setup->upper_file_path);
	path_init(&setup->lower_root);
	path_init(&setup->upper_root);
}

/* Releases everything an overlay setup holds, reporting the first error. */
static int
vfs_overlay_setup_cleanup(
	struct vfs_overlay_setup *setup)
{
	int error;
	int first_error;

	first_error = 0;

	/* Releases in the reverse order of acquisition. */
	path_release(&setup->upper_root);
	path_release(&setup->lower_root);
	if (setup->upper_mount != NULL) {
		error = unmount_private(setup->upper_mount);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->upper_mount = NULL;
	}

	if (setup->lower_mount != NULL) {
		error = unmount_private(setup->lower_mount);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->lower_mount = NULL;
	}

	if (setup->upper_loop != NULL) {
		error = loop_detach(setup->upper_loop);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->upper_loop = NULL;
	}

	if (setup->lower_loop != NULL) {
		error = loop_detach(setup->lower_loop);
		if (first_error == 0 && error != 0)
			first_error = error;
		if (error == 0)
			setup->lower_loop = NULL;
	}

	if (setup->upper_file != NULL) {
		error = file_close(setup->upper_file);
		if (first_error == 0 && error != 0)
			first_error = error;
		setup->upper_file = NULL;
	}

	if (setup->lower_file != NULL) {
		error = file_close(setup->lower_file);
		if (first_error == 0 && error != 0)
			first_error = error;
		setup->lower_file = NULL;
	}

	path_release(&setup->upper_file_path);
	path_release(&setup->lower_file_path);
	return first_error;
}

/* Releases the paths and files of a mounted overlay setup, keeping the loops and mounts. */
static void
vfs_overlay_setup_release_transient(
	struct vfs_overlay_setup *setup)
{
	path_release(&setup->upper_root);
	path_release(&setup->lower_root);
	if (setup->upper_file != NULL) {
		(void)file_close(setup->upper_file);
		setup->upper_file = NULL;
	}

	if (setup->lower_file != NULL) {
		(void)file_close(setup->lower_file);
		setup->lower_file = NULL;
	}

	path_release(&setup->upper_file_path);
	path_release(&setup->lower_file_path);
}

/* Mounts the overlay root from the image files the boot parameters name. */
static VFS_HIGH int
vfs_mount_overlay_root(
	const struct kern_boot_parameters *parameters,
	struct mount **root_out)
{
	struct vfs_overlay_setup setup;
	struct overlay_mount_args args;
	const char *lower_text;
	const char *upper_text;
	const char *stage;
	unsigned lower_slot;
	unsigned upper_slot;
	int cleanup_error;
	int error;

	lower_text = kern_boot_parameters_overlay_root(parameters);
	upper_text = kern_boot_parameters_overlay_data(parameters);
	stage = "resolve overlay-root";
	lower_slot = 0;
	upper_slot = 0;

	/* Resolves both image files in their boot slots. */
	vfs_overlay_setup_init(&setup);
	error = kern_boot_source_lookup(&boot_sources, lower_text, &lower_slot,
	    &setup.lower_file_path);
	if (error != 0)
		goto fail;
	stage = "resolve overlay-data";
	error = kern_boot_source_lookup(&boot_sources, upper_text, &upper_slot,
	    &setup.upper_file_path);
	if (error != 0)
		goto fail;

	/* Both must be distinct regular files, and the data image writable. */
	stage = "validate overlay image files";
	if (setup.lower_file_path.p_inode->i_type != INODE_REG ||
	    setup.upper_file_path.p_inode->i_type != INODE_REG) {
		error = EINVAL;
		goto fail;
	}

	if (path_equal(&setup.lower_file_path, &setup.upper_file_path) ||
	    (setup.lower_file_path.p_mount->m_disk != NULL &&
	     setup.upper_file_path.p_mount->m_disk != NULL &&
	     setup.lower_file_path.p_mount->m_disk->d_dev ==
		 setup.upper_file_path.p_mount->m_disk->d_dev &&
	     setup.lower_file_path.p_inode->i_ino ==
		 setup.upper_file_path.p_inode->i_ino)) {
		error = EEXIST;
		goto fail;
	}

	if ((setup.upper_file_path.p_mount->m_flags & MOUNT_READ_ONLY) != 0 ||
	    setup.upper_file_path.p_mount->m_disk == NULL ||
	    (setup.upper_file_path.p_mount->m_disk->d_flags &
	     DISK_READ_ONLY) != 0 ||
	    (setup.upper_file_path.p_inode->i_mode & 0222U) == 0) {
		error = EROFS;
		goto fail;
	}

	/* Opens the images and attaches them as loop disks. */
	stage = "open overlay-root";
	error = file_open_resolved(&setup.lower_file_path, O_RDONLY,
	    &setup.lower_file);
	if (error != 0)
		goto fail;
	stage = "open overlay-data";
	error = file_open_resolved(&setup.upper_file_path, O_RDWR,
	    &setup.upper_file);
	if (error != 0)
		goto fail;
	stage = "attach overlay-root loop";
	error = loop_attach_file(setup.lower_file, LOOP_READ_ONLY,
	    &setup.lower_loop);
	if (error != 0)
		goto fail;
	stage = "attach overlay-data loop";
	error = loop_attach_file(setup.upper_file, LOOP_READ_WRITE,
	    &setup.upper_loop);
	if (error != 0)
		goto fail;
	VFS_LOG_DEBUG("vfs: %s <- %s (private, read-only)\n",
	    setup.lower_loop->d_name, lower_text);
	VFS_LOG_DEBUG("vfs: %s <- %s (private, read-write)\n",
	    setup.upper_loop->d_name, upper_text);

	/* Mounts both loop disks privately. */
	stage = "mount overlay-root image";
	error = mount_private("auto", setup.lower_loop, MOUNT_READ_ONLY, NULL,
	    &setup.lower_mount);
	if (error != 0)
		goto fail;
	stage = "mount overlay-data image";
	error = mount_private("auto", setup.upper_loop, 0, NULL,
	    &setup.upper_mount);
	if (error != 0)
		goto fail;
	path_set(&setup.lower_root, setup.lower_mount,
	    setup.lower_mount->m_root);
	path_set(&setup.upper_root, setup.upper_mount,
	    setup.upper_mount->m_root);

	/*
	 * A successful loop attachment makes its boot slot a system-lifetime
	 * backing owner.  Mark both before the sole root namespace commit.
	 */
	error = kern_boot_source_retain_slot(&boot_sources, lower_slot);
	if (error == 0)
		error = kern_boot_source_retain_slot(&boot_sources, upper_slot);
	if (error != 0) {
		stage = "retain overlay boot slot";
		goto fail;
	}

	stage = "release unused boot slots";
	error = kern_boot_source_release_unused(&boot_sources);
	if (error != 0)
		goto fail;

	/* Stacks the overlay as the root. */
	kern_memset(&args, 0, sizeof(args));
	args.upper = setup.upper_root;
	args.lower = setup.lower_root;
	args.flags = OVERLAY_READ_WRITE;
	stage = "mount root overlay";
	error = mount_root_create("overlay", 0, &args, root_out);
	if (error != 0)
		goto fail;
	VFS_LOG_DEBUG("vfs: root=overlay lower=%s upper=%s\n", lower_text,
	    upper_text);
	vfs_overlay_setup_release_transient(&setup);
	return 0;

fail:
	/* Undoes the partial setup, reporting a cleanup that also failed. */
	cleanup_error = vfs_overlay_setup_cleanup(&setup);
	if (cleanup_error != 0)
		VFS_LOG("vfs: %s cleanup failed (error %d)\n", stage,
		    cleanup_error);

	/* Reports the stage that failed. */

	/* Reports the failure. */
	error = vfs_fail(stage, error);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
#else
/* Refuses an overlay root, which a kernel without OverlayFS or loop disks cannot stack. */
static VFS_HIGH int
vfs_mount_overlay_root(
	const struct kern_boot_parameters *parameters,
	struct mount **root_out)
{
	int error;

	(void)parameters;
	(void)root_out;

	/* Reports the root mode this kernel was built without. */
	error = vfs_fail("mount overlay root", EOPNOTSUPP);
	return error;
}
#endif

/* Resolves the rootpart selector to a referenced partition. */
static VFS_HIGH int
vfs_resolve_native_root(
	const char *selector,
	struct disk **root_disk_out)
{
	struct disk *disk;
	int error;

	disk = NULL;

	/* The selector must be valid and name a partition. */
	*root_disk_out = NULL;
	error = kern_boot_source_selector_validate(selector);
	if (error != 0) {
		error = vfs_fail("validate rootpart selector", error);
		return error;
	}

	error = block_identity_resolve(selector, &disk);
	if (error != 0) {
		error = vfs_fail("resolve rootpart selector", error);
		return error;
	}

	if ((disk->d_flags & DISK_PARTITION) == 0) {
		disk_release(disk);
		error = vfs_fail("validate rootpart partition", EINVAL);
		return error;
	}

	VFS_LOG_DEBUG("vfs: rootpart selector %s resolved to /dev/%s\n", selector,
	    disk->d_name);
	*root_disk_out = disk;
	return 0;
}

/* Mounts the native root, reusing a boot slot's FAT mount when it is the same disk. */
/*
 * Mounts the root volume read-write, or, when the volume refuses that but
 * can still be read, read-only: the boot goes on, the console says why,
 * and init checks the volume with fsck and reboots.  A read-write mount
 * that fails with an I/O error is tried again, up to
 * VFS_ROOT_READ_WRITE_TRIES times, before the read-only one.  When the
 * error was a flush that may have lost writes, the next try is refused with
 * EROFS and the root stays read-only until a restart.  A disk that is
 * missing or holds no file system, and a lack of memory, are not retried.
 */
static VFS_HIGH int
vfs_mount_root_volume(
	struct fat_mount_args *args,
	struct mount **root_out)
{
	unsigned attempt;
	int error;
	int retry_error;

	/* Read-write, as a root normally is; only an I/O error is worth another mount. */
	error = EIO;
	for (attempt = 0; attempt < VFS_ROOT_READ_WRITE_TRIES; attempt++) {
		/* Mounts it; a success or a refusal other than an I/O error ends the tries. */
		error = mount_root_create("auto", 0, args, root_out);
		if (error != EIO)
			break;

		/* The console says the mount met an I/O error and which try it was. */
		VFS_LOG("vfs: the root on %s met an I/O error mounting read-write, try %u of %u\n",
		    args->fspec,
		    attempt + 1U,
		    VFS_ROOT_READ_WRITE_TRIES);
	}

	/* Mounted read-write. */
	if (error == 0)
		return 0;

	/* Nothing to read, or no memory: a read-only mount fails the same way. */
	if (error == ENXIO || error == EOPNOTSUPP || error == ENOMEM || error == EBUSY)
		return error;

	/* Read-only, for fsck. */
	retry_error = mount_root_create("auto", MOUNT_READ_ONLY, args, root_out);
	if (retry_error != 0) {
		VFS_LOG("vfs: the root on %s cannot be mounted read-write (error %d) or read-only (error %d)\n", args->fspec, error, retry_error);
		return error;
	}

	/* The console says why the root is read-only. */
	VFS_LOG("vfs: the root on %s cannot be mounted read-write (error %d; the lines above say why); it is mounted READ-ONLY, and init checks it with fsck\n",
	    args->fspec,
	    error);

	/* Succeeded: a read-only root. */
	return 0;
}

static VFS_HIGH int
vfs_mount_native_root(
	struct disk *disk,
	struct mount **root_out)
{
	struct fat_mount_args args;
	unsigned boot_slot;
	int error;

	/* The mount data names only the disk. */
	kern_memset(&args, 0, sizeof(args));

	/* Rejects a missing disk or result. */
	if (disk == NULL || root_out == NULL) {
		error = vfs_fail("mount resolved rootpart", EINVAL);
		return error;
	}

	/* A root that is also a boot slot is promoted from its private mount. */
	if (kern_boot_source_find_disk(&boot_sources, disk, &boot_slot) == 0) {
		error = kern_boot_source_retain_slot(&boot_sources, boot_slot);
		if (error != 0) {
			error = vfs_fail("retain rootpart boot slot", error);
			return error;
		}

		error = kern_boot_source_release_unused(&boot_sources);
		if (error != 0) {
			error = vfs_fail("release unused boot slots", error);
			return error;
		}

		error = kern_boot_source_promote_root(&boot_sources, boot_slot,
		    root_out);
		if (error != 0) {
			error = vfs_fail("promote rootpart boot slot", error);
			return error;
		}

		VFS_LOG_DEBUG("vfs: rootpart reuses boot%u FAT mount\n", boot_slot);
	} else {
		error = kern_boot_source_release_unused(&boot_sources);
		if (error != 0) {
			error = vfs_fail("release unused boot slots", error);
			return error;
		}

		args.fspec = disk->d_name;
		error = vfs_mount_root_volume(&args, root_out);
		if (error != 0) {
			error = vfs_fail("mount rootpart", error);
			return error;
		}
	}

	return 0;
}
