/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB storage SCSI response helpers
 */

#ifndef KERN_DRIVERS_USB_STORAGE_SCSI_H
#define KERN_DRIVERS_USB_STORAGE_SCSI_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>

struct drv_usb_scsi_sense {
	uint8_t key;
	uint8_t asc;
	uint8_t ascq;
	uint8_t valid;
	uint8_t response_code;
};

enum drv_usb_scsi_recovery {
	DRV_USB_SCSI_RECOVERY_NONE,
	DRV_USB_SCSI_RECOVERY_RESET,
	DRV_USB_SCSI_RECOVERY_MODE,
	DRV_USB_SCSI_RECOVERY_MEDIA,
	DRV_USB_SCSI_RECOVERY_ABSENT,
	DRV_USB_SCSI_RECOVERY_FAILED
};

/*
 * Classifies current attention; the command owner separately authorizes retry.
 * ASC/ASCQ assignments: https://www.t10.org/lists/asc-num.txt
 * Deferred sense never authorizes resetting/reconfiguring the current command.
 */
static __inline enum drv_usb_scsi_recovery
drv_usb_scsi_recovery_action(
	const struct drv_usb_scsi_sense *sense)
{
	if (sense == NULL || !sense->valid)
		return DRV_USB_SCSI_RECOVERY_NONE;
	if (sense->key != 0x06U &&
	    !(sense->key == 0x02U && sense->asc == 0x3aU))
		return DRV_USB_SCSI_RECOVERY_NONE;
	if (sense->response_code != 0x70U && sense->response_code != 0x72U)
		return DRV_USB_SCSI_RECOVERY_FAILED;
	if (sense->key == 0x02U)
		return DRV_USB_SCSI_RECOVERY_ABSENT;
	/* Removable devices can report ejection as Unit Attention, not readiness. */
	if (sense->asc == 0x3aU && sense->ascq == 0)
		return DRV_USB_SCSI_RECOVERY_ABSENT;
	if (sense->asc == 0x29U && sense->ascq == 0)
		return DRV_USB_SCSI_RECOVERY_RESET;
	if (sense->asc == 0x2aU && sense->ascq == 0x01U)
		return DRV_USB_SCSI_RECOVERY_MODE;
	if ((sense->asc == 0x28U && sense->ascq == 0) ||
	    (sense->asc == 0x2aU && sense->ascq == 0x09U))
		return DRV_USB_SCSI_RECOVERY_MEDIA;
	return DRV_USB_SCSI_RECOVERY_FAILED;
}

/*
 * Independently validated portions of a MODE SENSE(6) response.  A valid
 * four-byte header can establish write protection even when the descriptor
 * or mode-page area is malformed.  Cache state is usable only when
 * cache_valid is set.
 */
struct drv_usb_scsi_cache_info {
	uint8_t header_valid;
	uint8_t write_protected;
	uint8_t dpofua;
	uint8_t cache_valid;
	uint8_t write_cache_enabled;
};

/*
 * How a write is made permanent.  ASSUMED is for a device that tells nothing
 * of a write cache and has no command to flush one: it is taken to have none.
 */
enum drv_usb_scsi_flush_policy {
	DRV_USB_SCSI_FLUSH_UNSAFE = 0,
	DRV_USB_SCSI_FLUSH_SYNC_CACHE,
	DRV_USB_SCSI_FLUSH_WRITE_THROUGH,
	DRV_USB_SCSI_FLUSH_FUA,
	DRV_USB_SCSI_FLUSH_ASSUMED
};

static inline int
drv_usb_scsi_parse_sense(const void *buffer, size_t length,
			 struct drv_usb_scsi_sense *sense)
{
	const uint8_t *bytes = buffer;
	uint8_t response;

	if (sense == NULL)
		return 0;
	sense->key = 0;
	sense->asc = 0;
	sense->ascq = 0;
	sense->valid = 0;
	sense->response_code = 0;
	if (bytes == NULL || length == 0)
		return 0;
	response = bytes[0] & 0x7fU;
	if ((response == 0x70U || response == 0x71U) && length >= 14U) {
		/* ASC/ASCQ are present only when Additional Sense Length >= 6. */
		if (bytes[7] < 6U)
			return 0;
		sense->key = bytes[2] & 0x0fU;
		sense->asc = bytes[12];
		sense->ascq = bytes[13];
	} else if ((response == 0x72U || response == 0x73U) && length >= 8U) {
		sense->key = bytes[1] & 0x0fU;
		sense->asc = bytes[2];
		sense->ascq = bytes[3];
	} else {
		return 0;
	}
	sense->valid = 1;
	sense->response_code = response;
	return 1;
}

static inline int
drv_usb_scsi_sense_is_invalid_opcode(
	const struct drv_usb_scsi_sense *sense)
{
	return sense != NULL && sense->valid != 0 &&
	    (sense->response_code == 0x70U ||
		sense->response_code == 0x72U) &&
	    sense->key == 0x05U && sense->asc == 0x20U &&
	    sense->ascq == 0x00U;
}

/*
 * A current NOT READY / MEDIUM NOT PRESENT is the ordinary state of an empty
 * removable reader. ASCQ refines the reason (tray open, unloaded, and so on),
 * but every value under ASC 3Ah means that no block medium can be published
 * yet. Deferred responses (71h/73h) describe an earlier command and therefore
 * cannot establish why this TEST UNIT READY failed.
 */
static inline int
drv_usb_scsi_sense_is_medium_absent(
	const struct drv_usb_scsi_sense *sense)
{
	return sense != NULL && sense->valid != 0 &&
	    (sense->response_code == 0x70U ||
	     sense->response_code == 0x72U) &&
	    sense->key == 0x02U && sense->asc == 0x3aU;
}

/*
 * Parse the current-values MODE SENSE(6) parameter list for Caching page 08h.
 * The returned boolean says whether cache_valid is set.  Declared bytes past
 * the actual transfer, invalid block/page lengths, a subpage-form caching
 * page, or duplicate caching pages make cache state unknown.
 */
static inline int
drv_usb_scsi_parse_mode_sense6_cache(const void *buffer, size_t actual,
	struct drv_usb_scsi_cache_info *info)
{
	const uint8_t *bytes = buffer;
	size_t declared, offset;
	uint8_t cache_found = 0;
	uint8_t write_cache_enabled = 0;

	if (info == NULL)
		return 0;
	info->header_valid = 0;
	info->write_protected = 0;
	info->dpofua = 0;
	info->cache_valid = 0;
	info->write_cache_enabled = 0;
	if (bytes == NULL || actual < 4U)
		return 0;
	declared = (size_t)bytes[0] + 1U;
	if (declared < 4U)
		return 0;
	info->header_valid = 1;
	info->write_protected = (bytes[2] & 0x80U) != 0;
	info->dpofua = (bytes[2] & 0x10U) != 0;
	if (declared > actual)
		return 0;
	offset = 4U + (size_t)bytes[3];
	if ((bytes[3] & 7U) != 0 || offset > declared)
		return 0;
	while (offset < declared) {
		size_t page_length;
		uint8_t page_code;
		uint8_t subpage;

		if (declared - offset < 2U)
			return 0;
		page_code = bytes[offset] & 0x3fU;
		subpage = bytes[offset] & 0x40U;
		if (subpage != 0) {
			if (declared - offset < 4U)
				return 0;
			page_length = 4U +
			    ((size_t)bytes[offset + 2U] << 8) +
			    (size_t)bytes[offset + 3U];
			/* Page 08h must use the ordinary page format here. */
			if (page_code == 0x08U)
				return 0;
		} else {
			page_length = 2U + (size_t)bytes[offset + 1U];
		}
		if (page_length > declared - offset)
			return 0;
		if (subpage == 0 && page_code == 0x08U) {
			if (cache_found != 0 || page_length < 3U)
				return 0;
			cache_found = 1;
			write_cache_enabled =
			    (bytes[offset + 2U] & 0x04U) != 0;
		}
		offset += page_length;
	}
	if (cache_found == 0)
		return 0;
	info->cache_valid = 1;
	info->write_cache_enabled = write_cache_enabled;
	return 1;
}

static inline enum drv_usb_scsi_flush_policy
drv_usb_scsi_flush_policy_after_unsupported(
	const struct drv_usb_scsi_cache_info *info)
{
	/* No cache is known, and the device has no command that flushes one. */
	if (info == NULL || info->cache_valid == 0)
		return DRV_USB_SCSI_FLUSH_ASSUMED;
	if (info->write_cache_enabled == 0)
		return DRV_USB_SCSI_FLUSH_WRITE_THROUGH;
	if (info->dpofua != 0)
		return DRV_USB_SCSI_FLUSH_FUA;
	return DRV_USB_SCSI_FLUSH_UNSAFE;
}

/*
 * Select the immutable policy before publishing the disk.  A positively
 * disabled cache is already durable and does not need an opcode probe.
 * Otherwise, a successful SYNCHRONIZE CACHE probe is preferred, and only an
 * exact invalid-opcode response may select a fallback: what the device tells
 * of its cache, or, when it tells nothing, that it has none.
 *
 * Procedure referenced: Linux drivers/scsi/sd.c (sd_read_cache_type, whose
 * default without a caching page is a write-through cache;
 * sd_sync_cache, which takes an invalid opcode for no error).
 */
static inline enum drv_usb_scsi_flush_policy
drv_usb_scsi_select_flush_policy(const struct drv_usb_scsi_cache_info *info,
	int sync_succeeded, const struct drv_usb_scsi_sense *sync_sense)
{
	if (info != NULL && info->cache_valid != 0 &&
	    info->write_cache_enabled == 0)
		return DRV_USB_SCSI_FLUSH_WRITE_THROUGH;
	if (sync_succeeded != 0)
		return DRV_USB_SCSI_FLUSH_SYNC_CACHE;
	if (drv_usb_scsi_sense_is_invalid_opcode(sync_sense))
		return drv_usb_scsi_flush_policy_after_unsupported(info);
	return DRV_USB_SCSI_FLUSH_UNSAFE;
}

static inline int
drv_usb_scsi_flush_policy_allows_write(
	enum drv_usb_scsi_flush_policy policy)
{
	return policy == DRV_USB_SCSI_FLUSH_SYNC_CACHE ||
	    policy == DRV_USB_SCSI_FLUSH_WRITE_THROUGH ||
	    policy == DRV_USB_SCSI_FLUSH_FUA ||
	    policy == DRV_USB_SCSI_FLUSH_ASSUMED;
}

static inline int
drv_usb_scsi_flush_policy_requires_read_only(
	enum drv_usb_scsi_flush_policy policy, int write_protected)
{
	return write_protected != 0 ||
	    !drv_usb_scsi_flush_policy_allows_write(policy);
}

static inline int
drv_usb_scsi_flush_policy_uses_fua(enum drv_usb_scsi_flush_policy policy)
{
	return policy == DRV_USB_SCSI_FLUSH_FUA;
}

static inline int
drv_usb_scsi_flush_policy_uses_sync_cache(
	enum drv_usb_scsi_flush_policy policy)
{
	return policy == DRV_USB_SCSI_FLUSH_SYNC_CACHE;
}

static inline int
drv_usb_scsi_make_mode_sense6_cache_cdb(void *cdb, size_t length,
	uint8_t allocation_length)
{
	uint8_t *bytes = cdb;

	if (bytes == NULL || length < 6U || allocation_length < 4U)
		return 0;
	bytes[0] = 0x1aU;
	bytes[1] = 0x08U; /* Disable block descriptors. */
	bytes[2] = 0x08U; /* Current values, Caching mode page. */
	bytes[3] = 0;
	bytes[4] = allocation_length;
	bytes[5] = 0;
	return 1;
}

/* The reply that is asked for with all the mode pages, in bytes. */
#define DRV_USB_SCSI_ALL_PAGES_BYTES	192U

/*
 * Makes a MODE SENSE(6) command for the current values of every mode page,
 * with the block descriptors, for a device that refuses the caching page
 * alone.  Its header tells the write protection, and the caching page is used
 * when it is among the pages.  The length is the one that USB storage devices
 * are known to answer.
 *
 * Procedure referenced: Linux drivers/scsi/sd.c (sd_read_write_protect_flag)
 * and drivers/usb/storage/scsiglue.c (use_192_bytes_for_3f).
 */
static inline int
drv_usb_scsi_make_mode_sense6_all_cdb(
	void *cdb,
	size_t length)
{
	uint8_t *bytes;

	/* Refuses a buffer that cannot hold the command. */
	bytes = cdb;
	if (bytes == NULL || length < 6U)
		return 0;

	/* The command: every page (3Fh), and how much of the reply is taken. */
	bytes[0] = 0x1aU;
	bytes[1] = 0;
	bytes[2] = 0x3fU;
	bytes[3] = 0;
	bytes[4] = DRV_USB_SCSI_ALL_PAGES_BYTES;
	bytes[5] = 0;

	/* Succeeded: the command is made. */
	return 1;
}

/*
 * The error a disk refuses writes and flushes with, given the error of the
 * write or flush it could not prove (0: none, and nothing is refused).
 *
 * The answer is EROFS: the disk takes no more writes, and the file system
 * stops its volume.  The error that was kept is not answered again:
 * ETIMEDOUT, say, tells the caller that another try may succeed, and the
 * writeback keeps such a page and writes it again without an end.
 */
static inline int
drv_usb_scsi_refused_error(
	int sticky_error)
{
	/* Nothing failed, so nothing is refused. */
	if (sticky_error == 0)
		return 0;

	/* Every later write and flush is refused the same way. */
	return EROFS;
}

/* Keeps the error of the first cache flush that failed. */
static inline void
drv_usb_scsi_record_flush_result(enum drv_usb_scsi_flush_policy policy,
	int error, int *sticky_error)
{
	if (sticky_error != NULL && *sticky_error == 0 &&
	    policy == DRV_USB_SCSI_FLUSH_SYNC_CACHE && error != 0)
		*sticky_error = error;
}

/*
 * Keeps EIO when a sense tells that a write the device had taken was lost.
 *
 * That is a deferred error (71h, 73h), which any later command may bring.  A
 * RECOVERED ERROR is none: the write was saved after all.  Returns 1 when the
 * error was kept now, and 0 when nothing was lost or an error was kept before.
 */
static inline int
drv_usb_scsi_record_lost_write(
	const struct drv_usb_scsi_sense *sense,
	int *sticky_error)
{
	/* A current error is of the command that brought it. */
	if (sense->response_code != 0x71U && sense->response_code != 0x73U)
		return 0;

	/* Nothing was lost, or the disk refuses writes already. */
	if (sense->key == 0x01U || *sticky_error != 0)
		return 0;

	/* No later flush can make up for the write. */
	*sticky_error = EIO;
	return 1;
}

/*
 * Reports whether a command may be sent once more after a deferred sense
 * (71h or 73h).  A deferred sense describes an earlier command, not the one
 * that carried it:
 *
 *  - Read and metadata commands may be retried once after any deferred sense
 *    (after the caller records any lost write).
 *  - Write and cache-flush commands may be retried once only after a deferred
 *    RECOVERED ERROR, where nothing was lost; after any other deferred error
 *    they must not be sent again.
 *  - Current sense, invalid sense, recovery-action sense, and unlisted
 *    opcodes are never retried here.
 */
static inline int
drv_usb_scsi_deferred_retry_allowed(
	const struct drv_usb_scsi_sense *sense,
	uint8_t opcode)
{
	enum drv_usb_scsi_recovery action;
	int is_write_or_sync;
	int is_read_or_meta;

	/* Only a valid deferred sense authorizes a deferred retry. */
	if (sense == NULL || !sense->valid)
		return 0;
	if (sense->response_code != 0x71U && sense->response_code != 0x73U)
		return 0;

	/* Recovery actions take precedence over deferred retries. */
	action = drv_usb_scsi_recovery_action(sense);
	if (action != DRV_USB_SCSI_RECOVERY_NONE)
		return 0;

	/* Classifies the opcode into the allowed retry groups. */
	is_read_or_meta = 0;
	is_write_or_sync = 0;
	switch (opcode) {
	case 0x00U: /* TEST UNIT READY */
	case 0x12U: /* INQUIRY */
	case 0x1aU: /* MODE SENSE(6) */
	case 0x25U: /* READ CAPACITY(10) */
	case 0x28U: /* READ(10) */
	case 0x5aU: /* MODE SENSE(10) */
	case 0x88U: /* READ(16) */
	case 0x9eU: /* READ CAPACITY(16) / SERVICE ACTION IN(16) */
		is_read_or_meta = 1;
		break;
	case 0x2aU: /* WRITE(10) */
	case 0x35U: /* SYNCHRONIZE CACHE(10) */
	case 0x8aU: /* WRITE(16) */
	case 0x91U: /* SYNCHRONIZE CACHE(16) */
		is_write_or_sync = 1;
		break;
	default:
		break;
	}

	/* Read and metadata commands may always retry once on deferred sense. */
	if (is_read_or_meta)
		return 1;

	/* Write and sync commands may retry only when nothing was lost. */
	if (is_write_or_sync && sense->key == 0x01U)
		return 1;

	/* All other opcodes and lost-write deferred errors are not retried. */
	return 0;
}

static inline int
drv_usb_scsi_write10_set_fua(void *cdb, size_t length)
{
	uint8_t *bytes = cdb;

	if (bytes == NULL || length < 10U || bytes[0] != 0x2aU)
		return 0;
	bytes[1] |= 0x08U;
	return 1;
}

static inline int
drv_usb_scsi_make_rw10_cdb(void *cdb, size_t length, int write,
	enum drv_usb_scsi_flush_policy policy)
{
	uint8_t *bytes = cdb;
	size_t i;

	if (bytes == NULL || length < 10U ||
	    (write != 0 && !drv_usb_scsi_flush_policy_allows_write(policy)))
		return 0;
	for (i = 0; i < 10U; i++)
		bytes[i] = 0;
	bytes[0] = write != 0 ? 0x2aU : 0x28U;
	if (write != 0 && drv_usb_scsi_flush_policy_uses_fua(policy))
		return drv_usb_scsi_write10_set_fua(bytes, 10U);
	return 1;
}

static inline int
drv_usb_scsi_mode_sense6_read_only(const void *buffer, size_t length)
{
	const uint8_t *bytes = buffer;

	return bytes != NULL && length >= 3U && (bytes[2] & 0x80U) != 0;
}

#endif
