/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Fixed-width requests for the first GPU framework interface.
 */

#ifndef KERN_UAPI_GPU_H
#define KERN_UAPI_GPU_H

#include <stdint.h>
#include <uapi/ioctl.h>

/*
 * The group a GPU node (/dev/gpuN) belongs to while no graphical session
 * has it, the video group of /etc/group, and the node's mode then: root
 * and the group's members open it.  The number is FreeBSD's GID_VIDEO.
 */
#define GPU_NODE_GROUP			44U
#define GPU_NODE_MODE			0660U

#define GPU_ABI_VERSION			1U
#define GPU_CAP_RESOURCE		1U
#define GPU_CAP_CAPSET			2U
#define GPU_CAP_BLOB			4U
#define GPU_CAP_TRANSFER		8U
#define GPU_CAP_COMMAND			16U
#define GPU_CAP_PRESENT			32U
#define GPU_CAP_MAPPING			64U
#define GPU_CAP_SHARE			256U
#define GPU_CAP_NOTIFICATION		512U

/*
 * The device backs a blob created with GPU_BLOB_HOST in memory the CPU
 * reaches through its cache.  Without it the framework clears the flag
 * before the device sees the request, so asking for it is always safe.
 */
#define GPU_CAP_HOST_BLOB		65536U
#define GPU_COMMAND_CONTEXT_FENCE	1U
#define GPU_WAIT_CONSUME			1U
#define GPU_SUBMIT_MAX			64U
#define GPU_BLOB_MAPPABLE		1U
#define GPU_BLOB_SHAREABLE		2U
#define GPU_BLOB_CROSS_DEVICE		4U

/*
 * Only the CPU touches the blob: the process through its mapping and the
 * renderer's decoder in the kernel (a transport's command streams and
 * replies), never GPU work, a display or another device.  A device that
 * reports GPU_CAP_HOST_BLOB may then back it with cached system memory,
 * which the CPU reads far faster than a device's memory window; any other
 * device makes it as it makes every blob.
 */
#define GPU_BLOB_HOST			8U

/*
 * The core sets it in a GPU_GET_INFO reply when the device names its own
 * image layouts (GPU_IMAGE_LAYOUTS may list more than linear rows, and an
 * image of such a layout can be exported).  A backend never registers it.
 */
#define GPU_CAP_IMAGE_LAYOUTS		131072U

/*
 * An image's layout (gpu_image_descriptor.tiling): a family in the high
 * 16 bits and the family's own layout in the low 16.  Family 0 is common
 * to every device; the others are reserved for the vendors named, whose
 * layouts any driver of that family may read or write.  A device accepts
 * only the layouts its driver knows.
 */
#define GPU_IMAGE_FAMILY_SHIFT		16U
#define GPU_IMAGE_FAMILY_COMMON		0U
#define GPU_IMAGE_FAMILY_NVIDIA		1U
#define GPU_IMAGE_FAMILY_AMD		2U
#define GPU_IMAGE_FAMILY_INTEL		3U
#define GPU_IMAGE_FAMILY_IMAGINATION	4U
#define GPU_IMAGE_FAMILY_ARM		5U
#define GPU_IMAGE_FAMILY_BROADCOM	6U
#define GPU_IMAGE_FAMILY_VERISILICON	7U
#define GPU_IMAGE_FAMILY_LAST		GPU_IMAGE_FAMILY_VERISILICON

/* Rows of pixels one after another, stride bytes apart; layout_parameter is 0. */
#define GPU_IMAGE_LINEAR		1U

/*
 * NVIDIA's 2D block linear: GOBs of 64 bytes by 8 rows, in blocks one GOB
 * wide and 2^h GOBs tall, a row of blocks stride / 64 GOBs wide.  stride
 * is a multiple of 64, offset a multiple of 512, and the image takes
 * stride * (height rounded up to 8 * 2^h rows) bytes.  layout_parameter
 * holds h in bits 3:0 (0 to 5) and the page kind in bits 15:8 (0 for the
 * device's ordinary kind); its other bits are 0.
 */
#define GPU_IMAGE_NV_BLOCK_LINEAR	0x00010001U
#define GPU_IMAGE_NV_BLOCK_HEIGHT_MASK	0x0000000fU
#define GPU_IMAGE_NV_KIND_SHIFT		8U
#define GPU_IMAGE_NV_KIND_MASK		0x0000ff00U

/*
 * Intel's legacy Y tiles: tiles of 4 KiB, 128 bytes by 32 rows, each tile
 * eight columns of 16 bytes by 32 rows, the tiles in rows stride bytes
 * apart; stride is a multiple of 128, offset a multiple of 4 KiB, and an
 * image takes stride * (height rounded up to 32) bytes.  An RGB image has
 * layout_parameter 0.  An NV12 picture's layout_parameter is the linear
 * NV12's (the CbCr offset in 64-byte units, the colour space, the full
 * range): its CbCr half lies a multiple of stride * 32 bytes after the
 * Y half and takes stride * (height / 2 rounded up to 32) bytes.
 */
#define GPU_IMAGE_INTEL_TILE_Y		0x00030001U

/*
 * Intel's Tile4 (Xe-HPG and later): tiles of 4 KiB, 128 bytes by 32 rows,
 * the tiles in rows stride bytes apart; stride is a multiple of 128,
 * offset a multiple of 4 KiB, and an image takes stride * (height rounded
 * up to 32) bytes.  Within a tile, byte x of row y (x below 128, y below
 * 32) is at
 *   (y / 8) * 1024 + (x / 64) * 512 + ((y / 4) % 2) * 256
 *   + ((x / 16) % 4) * 64 + (y % 4) * 16 + x % 16:
 * blocks of 64 bytes by 8 rows, two across and four down; in a block,
 * cells of 16 bytes by 4 rows, four across and two down; in a cell, rows
 * of 16 bytes one after another.  layout_parameter as for
 * GPU_IMAGE_INTEL_TILE_Y.
 */
#define GPU_IMAGE_INTEL_TILE_4		0x00030002U
#define GPU_HANDLE_CLOEXEC		1U
#define GPU_HANDLE_CLOFORK		2U
#define GPU_COPY_MAX			65536U
#define GPU_COMMAND_MAX			65536U
#define GPU_CAPSET_MAX			256U
#define GPU_PIXEL_BGRA8888		1U
#define GPU_PIXEL_RGBA8888		2U
#define GPU_PIXEL_NV12			3U
#define GPU_RESOURCE_USAGE_STORAGE	1U

/*
 * Layout variant for GPU_PIXEL_NV12 linear images (gpu_image_descriptor.layout_parameter):
 *   bits [23:0]:  UV plane offset relative to the Y plane in 64-byte units
 *                 (0 means tightly packed at stride * height)
 *   bits [27:24]: YUV color space (GPU_IMAGE_NV12_BT*)
 *   bit  [28]:    full-range flag (GPU_IMAGE_NV12_FULL_RANGE)
 */
#define GPU_IMAGE_NV12_UV_OFFSET_MASK	0x00ffffffU
#define GPU_IMAGE_NV12_UV_OFFSET_SHIFT	6U
#define GPU_IMAGE_NV12_COLORSPACE_SHIFT	24U
#define GPU_IMAGE_NV12_COLORSPACE_MASK	0x0f000000U
#define GPU_IMAGE_NV12_BT601		0U
#define GPU_IMAGE_NV12_BT709		1U
#define GPU_IMAGE_NV12_BT2020		2U
#define GPU_IMAGE_NV12_FULL_RANGE	0x10000000U
#define GPU_IMAGE_NV12_KNOWN_MASK	0x1fffffffU

#define GPU_GET_INFO			_IOWR('G', 0, struct gpu_info)
#define GPU_RESOURCE_CREATE		_IOWR('G', 1, struct gpu_resource_create)
#define GPU_RESOURCE_DESTROY		_IOW('G', 2, struct gpu_resource_destroy)
#define GPU_GET_CAPSET			_IOWR('G', 3, struct gpu_capset)
#define GPU_BLOB_CREATE			_IOWR('G', 4, struct gpu_blob_create)
#define GPU_RESOURCE_READ		_IOW('G', 5, struct gpu_transfer)
#define GPU_RESOURCE_WRITE		_IOW('G', 6, struct gpu_transfer)
#define GPU_COMMAND			_IOW('G', 7, struct gpu_command)
#define GPU_PRESENT			_IOW('G', 8, struct gpu_present)
#define GPU_RESOURCE_MAP		_IOWR('G', 9, struct gpu_resource_map)
#define GPU_RESOURCE_EXPORT		_IOWR('G', 10, struct gpu_resource_export)
#define GPU_RESOURCE_IMPORT		_IOWR('G', 11, struct gpu_resource_import)
#define GPU_COMMAND_SUBMIT		_IOWR('G', 12, struct gpu_command_submit)
#define GPU_COMMAND_WAIT			_IOWR('G', 13, struct gpu_command_wait)
#define GPU_IMAGE_LAYOUTS		_IOWR('G', 46, struct gpu_image_layouts)
#define GPU_DEVICE_RESET		_IOWR('G', 56, struct gpu_device_reset)
#define GPU_DIAGNOSE			_IOWR('G', 57, struct gpu_diagnose)

/*
 * How long GPU_DEVICE_RESET waits for the other opens of the device to
 * close after it told them the device was lost, when the request names
 * no time (wait_ms 0), and the longest time it may name, in milliseconds.
 */
#define GPU_DEVICE_RESET_WAIT_MS	10000U
#define GPU_DEVICE_RESET_WAIT_MAX_MS	600000U

/*
 * Resets the device and sets it up again (GPU_DEVICE_RESET, root only).
 *
 * The open that asks holds nothing on the device (no resource, display
 * claim, fence or command ever sent).  Every other open of the device is
 * told the device was lost (its requests fail with ECANCELED, a poll sees
 * POLLERR) and the reset waits for all of them to close, at most wait_ms
 * (0: GPU_DEVICE_RESET_WAIT_MS); opens made meanwhile wait for the reset.
 * The asking open stays usable.  The request fails only when it is
 * refused (EINVAL, EPERM, ENOTSUP for a device that cannot reset, or that
 * cannot stop the other opens' work, EBUSY while another reset runs or
 * when the asking open holds something); otherwise result is the reset's
 * own result (0 when the device runs again, ETIMEDOUT when the other
 * opens did not close in time, which leaves them lost and the device
 * failed), milliseconds how long the driver took, resets the checked
 * resets since the device was registered and lost the opens told of the
 * loss.  Inputs: version, size and wait_ms; the rest is zero.
 */
struct gpu_device_reset {
	uint32_t version;
	uint32_t size;
	int32_t result;
	uint32_t milliseconds;
	uint32_t resets;
	uint32_t wait_ms;
	uint32_t lost;
	uint32_t reserved;
};

/* A kind of report only root may ask for (gpu_diagnose.kind). */
#define GPU_DIAGNOSE_ROOT		0x80000000U

/*
 * Reads one of the driver's reports (GPU_DIAGNOSE): its state, a firmware
 * image, a picture of the screen, or the answer of a test's action.
 *
 * The driver numbers its reports (kind) and lays each out; its own UAPI
 * header names them, so a caller checks the driver's name (GPU_GET_INFO)
 * first.  A kind with GPU_DIAGNOSE_ROOT is root's only.  The driver
 * copies the report from offset into the caller's buffer (address,
 * capacity bytes), as a read of a file does, and answers the bytes copied
 * and the report's whole length (total).  argument is the kind's own word
 * (0 when it takes none).  Inputs: version, size, kind, argument, offset,
 * address and capacity; bytes, total and reserved are zero.  The request
 * also answers on a device that failed.  ENOTSUP: the driver has no
 * reports, or not this kind.
 */
struct gpu_diagnose {
	uint32_t version;
	uint32_t size;
	uint32_t kind;
	uint32_t argument;
	uint64_t offset;
	uint64_t address;
	uint64_t capacity;
	uint64_t bytes;
	uint64_t total;
	uint32_t reserved[2];
};

/*
 * One independently retained command and its session-owned completion identity.
 * Context fences select a backend-defined completion domain.
 * Submission success means acceptance; it never substitutes for a Vulkan result.
 * The sequence is copied out before the driver sees the command, so a
 * refused submission leaves a number in it that names no work (a wait on it
 * fails with ENOENT); only a successful return makes it a completion.
 */
struct gpu_command_submit {
	uint32_t version;
	uint32_t size;
	uint64_t address;
	uint32_t bytes;
	uint32_t flags;
	uint32_t timeline;
	uint32_t reserved;
	uint64_t sequence;
};

/*
 * One completion observation; status is a positive transport errno or zero.
 * Zero timeout only observes; UINT64_MAX waits until completion or interruption.
 * CONSUME retires a terminal record only after its complete output is copied.
 */
struct gpu_command_wait {
	uint32_t version;
	uint32_t size;
	uint64_t sequence;
	uint64_t timeout_ns;
	uint32_t flags;
	uint32_t status;
};


/*
 * One immutable image description retained with a shared allocation.
 * Version and size describe this 64-byte record. Device identity is assigned
 * by K on export; import returns the authoritative stored description.
 * tiling names the layout (GPU_IMAGE_*) and layout_parameter the variant
 * the layout's definition gives it; a linear image has 0 there.
 * An NV12 picture exported with tiling 0 asks the device for the layout
 * the picture bound to the allocation has: the export's reply names it,
 * with the stride, the offset and the CbCr offset of that picture (the
 * colour space and range bits stay the exporter's).  A device that names no
 * layouts of its own takes the exporter's stride and offsets as linear
 * rows; one that names layouts refuses the export (EOPNOTSUPP, or ENOENT
 * without a picture bound) when it cannot say.
 */
struct gpu_image_descriptor {
	uint32_t version;
	uint32_t size;
	uint32_t width;
	uint32_t height;
	uint32_t format;
	uint32_t stride;
	uint64_t offset;
	uint64_t allocation_bytes;
	uint32_t memory_type;
	uint32_t usage;
	uint32_t tiling;
	uint32_t layout_parameter;
	uint64_t device_id;
};

/* The uses of a listed layout (gpu_image_layout.flags, gpu_image_layouts.uses). */
#define GPU_LAYOUT_RENDER		1U
#define GPU_LAYOUT_SAMPLE		2U
#define GPU_LAYOUT_SCANOUT		4U
#define GPU_LAYOUT_SHARE		8U
#define GPU_IMAGE_LAYOUTS_MAX		16U

/*
 * One layout a device offers: tiling and parameter as an image description
 * names them (tiling, layout_parameter), and its uses.  RENDER: the
 * renderer draws to it as a colour attachment.  SAMPLE: the renderer
 * samples it.  SCANOUT: the display the request names shows it.  SHARE: an
 * image of it is exported from one open of the device and imported into
 * another.  reserved is zero.
 */
struct gpu_image_layout {
	uint32_t tiling;
	uint32_t parameter;
	uint32_t flags;
	uint32_t reserved;
};

/*
 * One question about the layouts of an image of a format and size, and its
 * answer, fastest first.  Inputs: version, size, format (GPU_PIXEL_*),
 * width, height, the uses every listed layout must have, and display_id
 * (0 when no display is asked about; SCANOUT needs one).  count and the
 * entries are zero on input.  No listed layout loses colour depth.  A
 * device that names no layouts of its own answers linear rows with the
 * uses its operations give it; which display generations take an image is
 * still GPU_DISPLAY_CONSTRAINTS's answer.
 */
struct gpu_image_layouts {
	uint32_t version;
	uint32_t size;
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t uses;
	uint32_t display_id;
	uint32_t count;
	struct gpu_image_layout entry[GPU_IMAGE_LAYOUTS_MAX];
};

/*
 * One allocation capability exported without exposing its rendering session.
 * Input fd is -1 and image.device_id is zero; successful fd installation
 * follows copyout of the complete output, including the device identity.
 */
struct gpu_resource_export {
	uint32_t version;
	uint32_t size;
	uint64_t handle;
	uint32_t flags;
	int32_t fd;
	struct gpu_image_descriptor image;
};

/*
 * One capability imported into this open's independent renderer context.
 * Version, size, fd and flags are inputs. Flags zero selects renderer import;
 * GPU_IMPORT_SCANOUT selects checked native display import. Success returns
 * an owned resource handle and immutable image metadata. A native-only import
 * returns resource_id zero and cannot be used as a renderer resource identity.
 */
struct gpu_resource_import {
	uint32_t version;
	uint32_t size;
	int32_t fd;
	uint32_t flags;
	uint64_t handle;
	uint32_t resource_id;
	uint32_t reserved;
	struct gpu_image_descriptor image;
};

/*
 * One capability snapshot describing supported operations and allocation limits.
 */
struct gpu_info {
	uint32_t version;
	uint32_t size;
	uint32_t capabilities;
	uint32_t max_resources;
	uint64_t max_resource_bytes;
	char driver_name[32];
};

/*
 * One storage allocation whose returned handle belongs to the open session.
 */
struct gpu_resource_create {
	uint32_t version;
	uint32_t size;
	uint64_t bytes;
	uint32_t usage;
	uint32_t flags;
	uint64_t handle;
};

/*
 * One release request, stale or foreign handles never identify a resource.
 */
struct gpu_resource_destroy {
	uint32_t version;
	uint32_t size;
	uint64_t handle;
};

/* A bounded backend capability payload copied inline without user pointers. */
struct gpu_capset {
	uint32_t version;
	uint32_t size;
	uint32_t capset_id;
	uint32_t capset_version;
	uint32_t capacity;
	uint32_t bytes;
	uint8_t data[GPU_CAPSET_MAX];
};

/*
 * One backend allocation whose optional map and independent sharing are
 * selected by flags.  flags is written back on success: a node without
 * GPU_CAP_HOST_BLOB clears GPU_BLOB_HOST, which the reply then lacks.
 */
struct gpu_blob_create {
	uint32_t version;
	uint32_t size;
	uint64_t bytes;
	uint64_t blob_id;
	uint64_t handle;
	uint32_t flags;
	uint32_t resource_id;
};

/* One bounded copy between a session-owned resource and an encoded user address. */
struct gpu_transfer {
	uint32_t version;
	uint32_t size;
	uint64_t handle;
	uint64_t offset;
	uint64_t address;
	uint32_t bytes;
	uint32_t reserved;
};

/* One backend command stream; receipt does not imply rendering completion. */
struct gpu_command {
	uint32_t version;
	uint32_t size;
	uint64_t address;
	uint32_t bytes;
	uint32_t flags;
};

/* One packed four-byte pixel image in an owned storage resource, not a blob. */
struct gpu_present {
	uint32_t version;
	uint32_t size;
	uint64_t handle;
	uint64_t offset;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	uint64_t frame;
};

/*
 * A session-local mmap offset, never a physical address. The caller supplies
 * a live resource handle and zero output fields; mmap uses the returned offset.
 */
struct gpu_resource_map {
	uint32_t version;
	uint32_t size;
	uint64_t handle;
	uint64_t offset;
	uint64_t bytes;
};

#endif
