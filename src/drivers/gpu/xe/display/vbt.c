/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's Video BIOS Table (see vbt.h).
 *
 * The OpRegion the firmware names in PCI configuration (ASLS) is mapped
 * and copied; it holds the VBT in its mailbox 4, or names a larger raw VBT
 * elsewhere in memory, which is mapped and copied in turn.  The copy is
 * the caller's: the panel's light and the display's ports each read the
 * blocks they need from it and free it.
 */

#include "vbt.h"
#include "../xe.h"
#include <kern/kcrt.h>

#include <drivers/pci/pci.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/pmem.h>

#include <uapi/errno.h>

/*
 * The OpRegion: where PCI configuration names it, its size, its
 * signature, its version and mailbox words, the ASLE mailbox's raw VBT
 * address and size, and the VBT copy in mailbox 4.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_opregion.c (ASLS, OPREGION_SIZE,
 * OPREGION_SIGNATURE, struct opregion_header, struct opregion_asle (rvda,
 * rvds), OPREGION_VBT_OFFSET, MBOX_ASLE, intel_opregion_setup(): the RVDA
 * an offset from the OpRegion from version 2.1).
 */
#define XE_OPREGION_ASLS		0xfcU
#define XE_OPREGION_BYTES		8192U
#define XE_OPREGION_SIGNATURE_BYTES	16U
#define XE_OPREGION_VERSION_MINOR	22U
#define XE_OPREGION_VERSION_MAJOR	23U
#define XE_OPREGION_MAILBOXES		0x58U
#define XE_OPREGION_MAILBOX_ASLE	0x4U
#define XE_OPREGION_RVDA		(0x300U + 186U)
#define XE_OPREGION_RVDS		(0x300U + 194U)
#define XE_OPREGION_VBT_OFFSET		0x400U
#define XE_OPREGION_VBT_BYTES		(6U * 1024U)

/* The largest raw VBT the driver reads. */
#define XE_VBT_MAX_BYTES		(64U * 1024U)


/*
 * The VBT: its header (signature, size, the BDB's offset), the BDB header
 * (signature, version, header size, size) and a block's header (id and
 * size; the MIPI sequence block from version 3 keeps a 32-bit size after
 * its version byte).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (struct vbt_header,
 * struct bdb_header, BDB_MIPI_SEQUENCE) and intel_bios.c
 * (_get_blocksize()).
 */
#define XE_VBT_HEADER_BYTES		32U
#define XE_VBT_SIZE			24U
#define XE_VBT_BDB_OFFSET		28U
#define XE_BDB_HEADER_BYTES		22U
#define XE_BDB_VERSION			16U
#define XE_BDB_HEADER_SIZE		18U
#define XE_BDB_SIZE			20U
#define XE_BDB_BLOCK_HEADER		3U
#define XE_BDB_MIPI_SEQUENCE		53U

static uint32_t xe_vbt_le16(const uint8_t *bytes);
static uint32_t xe_vbt_le32(const uint8_t *bytes);

/*
 * Reads the VBT: ASLS, the OpRegion mapped and copied, the VBT it names
 * mapped and copied.
 */
int
drv_xe_vbt_read(
	struct xe_device *device,
	uint8_t **copy,
	uint32_t *copy_size)
{
	const volatile uint8_t *mapped;
	uint8_t *opregion;
	uint8_t *vbt;
	uint64_t address;
	uint32_t asls;
	uint32_t size;
	uint32_t index;
	void *mapping;
	int in_mailbox;
	int error;

	/* ASLS names the OpRegion; 0 is none. */
	asls = 0U;
	error = drv_pci_device_config_read32(device->pci, XE_OPREGION_ASLS, &asls);
	if (error != 0 || asls == 0U) {
		kern_logf("xe: vbt: no OpRegion (ASLS 0x%08x)\n", (unsigned)asls);
		return ENOENT;
	}

	/* The OpRegion copied. */
	opregion = kern_calloc(1U, XE_OPREGION_BYTES);
	if (opregion == NULL)
		return ENOENT;
	mapping = NULL;
	error = kern_device_map(asls, XE_OPREGION_BYTES, KERN_DEVICE_UNCACHED | KERN_DEVICE_READONLY, &mapping);
	if (error != 0 || mapping == NULL) {
		kern_free(opregion);
		kern_logf("xe: vbt: the OpRegion at 0x%08x could not be mapped\n", (unsigned)asls);
		return ENOENT;
	}
	mapped = mapping;
	for (index = 0U; index < XE_OPREGION_BYTES; index++)
		opregion[index] = mapped[index];
	(void)kern_device_unmap(mapping, XE_OPREGION_BYTES);

	/* Where it keeps the VBT. */
	error = drv_xe_vbt_locate(opregion, XE_OPREGION_BYTES, asls, &address, &size, &in_mailbox);
	if (error != 0 || size > XE_VBT_MAX_BYTES) {
		kern_free(opregion);
		kern_logf("xe: vbt: the OpRegion holds no VBT\n");
		return ENOENT;
	}

	/* The VBT: the mailbox's copy from the OpRegion, or the raw one mapped and copied. */
	vbt = kern_calloc(1U, size);
	if (vbt == NULL) {
		kern_free(opregion);
		return ENOENT;
	}
	if (in_mailbox) {
		kern_memcpy(vbt, opregion + XE_OPREGION_VBT_OFFSET, size);
	} else {
		mapping = NULL;
		error = kern_device_map(address, size, KERN_DEVICE_UNCACHED | KERN_DEVICE_READONLY, &mapping);
		if (error != 0 || mapping == NULL) {
			kern_free(vbt);
			kern_free(opregion);
			kern_logf("xe: vbt: the VBT at 0x%llx could not be mapped\n", (unsigned long long)address);
			return ENOENT;
		}
		mapped = mapping;
		for (index = 0U; index < size; index++)
			vbt[index] = mapped[index];
		(void)kern_device_unmap(mapping, size);
	}
	kern_free(opregion);

	/* Succeeded: the caller owns the copy. */
	*copy = vbt;
	*copy_size = size;
	return 0;
}

/*
 * Finds the VBT in an OpRegion: the raw VBT of a version 2 OpRegion with
 * the ASLE mailbox (an offset from the OpRegion from version 2.1, a
 * physical address before), else the copy in mailbox 4.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_opregion.c (intel_opregion_setup()).
 */
int
drv_xe_vbt_locate(
	const uint8_t *opregion,
	size_t size,
	uint64_t asls,
	uint64_t *address,
	uint32_t *vbt_size,
	int *in_mailbox)
{
	static const char signature[XE_OPREGION_SIGNATURE_BYTES] = {
		'I', 'n', 't', 'e', 'l', 'G', 'r', 'a', 'p', 'h', 'i', 'c', 's', 'M', 'e', 'm'
	};
	uint64_t rvda;
	uint32_t rvds;
	uint32_t mailboxes;
	unsigned index;

	/* A whole OpRegion with its signature. */
	if (size < XE_OPREGION_BYTES)
		return EINVAL;
	for (index = 0U; index < XE_OPREGION_SIGNATURE_BYTES; index++) {
		if (opregion[index] != (uint8_t)signature[index])
			return EINVAL;
	}

	/* The raw VBT a version 2 OpRegion with the ASLE mailbox names. */
	mailboxes = xe_vbt_le32(opregion + XE_OPREGION_MAILBOXES);
	rvda = (uint64_t)xe_vbt_le32(opregion + XE_OPREGION_RVDA) | ((uint64_t)xe_vbt_le32(opregion + XE_OPREGION_RVDA + 4U) << 32);
	rvds = xe_vbt_le32(opregion + XE_OPREGION_RVDS);
	if (opregion[XE_OPREGION_VERSION_MAJOR] >= 2U && (mailboxes & XE_OPREGION_MAILBOX_ASLE) != 0U && rvda != 0U && rvds != 0U) {
		/* From version 2.1 the address is an offset from the OpRegion. */
		if (opregion[XE_OPREGION_VERSION_MAJOR] > 2U || opregion[XE_OPREGION_VERSION_MINOR] >= 1U)
			rvda += asls;
		*address = rvda;
		*vbt_size = rvds;
		*in_mailbox = 0;
		return 0;
	}

	/* Succeeded: the copy in mailbox 4. */
	*address = asls + XE_OPREGION_VBT_OFFSET;
	*vbt_size = XE_OPREGION_VBT_BYTES;
	*in_mailbox = 1;
	return 0;
}

/*
 * Finds a block of a VBT that checks: "$VBT", its size inside the buffer,
 * the BDB's header and size inside the VBT, "BIOS_DATA_BLOCK".
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_bios.c (intel_bios_is_valid_vbt(),
 * find_raw_section(), _get_blocksize()).
 */
int
drv_xe_vbt_block(
	const uint8_t *vbt,
	size_t size,
	unsigned id,
	const uint8_t **block,
	uint32_t *block_size,
	uint32_t *version)
{
	static const char bdb_signature[16] = {
		'B', 'I', 'O', 'S', '_', 'D', 'A', 'T', 'A', '_', 'B', 'L', 'O', 'C', 'K', ' '
	};
	uint32_t vbt_size;
	uint32_t bdb;
	uint32_t bdb_end;
	uint32_t at;
	uint32_t length;
	unsigned index;

	/* The VBT's header and its size. */
	if (size < XE_VBT_HEADER_BYTES || vbt[0] != '$' || vbt[1] != 'V' || vbt[2] != 'B' || vbt[3] != 'T')
		return EINVAL;
	vbt_size = xe_vbt_le16(vbt + XE_VBT_SIZE);
	if (vbt_size > size)
		return EINVAL;

	/* The BDB's header inside the VBT, with its signature. */
	bdb = xe_vbt_le32(vbt + XE_VBT_BDB_OFFSET);
	if (bdb > vbt_size || vbt_size - bdb < XE_BDB_HEADER_BYTES)
		return EINVAL;
	for (index = 0U; index < 16U; index++) {
		if (vbt[bdb + index] != (uint8_t)bdb_signature[index])
			return EINVAL;
	}
	*version = xe_vbt_le16(vbt + bdb + XE_BDB_VERSION);
	bdb_end = bdb + xe_vbt_le16(vbt + bdb + XE_BDB_SIZE);
	if (bdb_end > vbt_size)
		return EINVAL;

	/* Walks the blocks after the BDB's header. */
	at = bdb + xe_vbt_le16(vbt + bdb + XE_BDB_HEADER_SIZE);
	while (at + XE_BDB_BLOCK_HEADER <= bdb_end) {
		length = xe_vbt_le16(vbt + at + 1U);
		if (vbt[at] == XE_BDB_MIPI_SEQUENCE && at + 8U <= bdb_end && vbt[at + 3U] >= 3U)
			length = xe_vbt_le32(vbt + at + 4U);
		if (length > bdb_end - at - XE_BDB_BLOCK_HEADER)
			return EINVAL;

		/* The block asked for. */
		if (vbt[at] == id) {
			*block = vbt + at + XE_BDB_BLOCK_HEADER;
			*block_size = length;
			return 0;
		}
		at += XE_BDB_BLOCK_HEADER + length;
	}

	/* The VBT lacks the block. */
	return EINVAL;
}

/* Reads a little-endian 16-bit value. */
static uint32_t
xe_vbt_le16(
	const uint8_t *bytes)
{
	/* Succeeded: the value. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}

/* Reads a little-endian 32-bit value. */
static uint32_t
xe_vbt_le32(
	const uint8_t *bytes)
{
	/* Succeeded: the value. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}
