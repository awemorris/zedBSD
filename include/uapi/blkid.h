/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block device identity ABI.
 */
#ifndef KERN_UAPI_BLKID_H
#define KERN_UAPI_BLKID_H

#include <stdint.h>
#include <uapi/ioctl.h>

#define KERN_BLKID_IOC_GROUP	'B'
#define KERN_BLKID_TEXT_MAX	64U

#define KERN_BLKID_TYPE	0x0001U
#define KERN_BLKID_UUID	0x0002U
#define KERN_BLKID_LABEL	0x0004U
#define KERN_BLKID_PARTUUID	0x0008U
#define KERN_BLKID_PARTLABEL	0x0010U
/*
 * The partition's contents could not be identified: a damaged or partly
 * overwritten filesystem or swap header, or both at once.  TYPE, UUID and
 * LABEL are then absent; PARTUUID and PARTLABEL come from the partition
 * table and do not depend on the contents.
 */
#define KERN_BLKID_CONTENT_ERROR	0x0020U

struct block_identity {
	uint32_t flags;
	uint32_t reserved;
	char type[16];
	char uuid[KERN_BLKID_TEXT_MAX];
	char label[KERN_BLKID_TEXT_MAX];
	char partuuid[KERN_BLKID_TEXT_MAX];
	char partlabel[KERN_BLKID_TEXT_MAX];
};

#define BLKGETIDENTITY	_IOR(KERN_BLKID_IOC_GROUP, 1, struct block_identity)

#endif
