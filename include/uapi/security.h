/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security chips' nodes: /dev/securityN, for root only
 * (docs/architecture/security.md).
 *
 * A node relays the chip's own commands and responses as bytes, and does
 * not read what is in them beyond the header and the handles.  Any number
 * of opens may ask what the chip is.  SECURITY_CLAIM gives the chip to one
 * open file, which alone may then send commands, until SECURITY_RELEASE or
 * its last close.  Every claim begins and ends with no key and no session
 * loaded in the chip.
 *
 * read(), write() and poll() are refused.  A response code of the chip is
 * never an errno: it stays in the response.
 *
 * errno values of the requests:
 *
 *   open               EACCES (the node's mode), ENODEV
 *   SECURITY_GET_INFO  EFAULT
 *   SECURITY_CLAIM     EPERM (the effective user is not root, whatever the
 *                      node's mode became), EBUSY (another open holds it),
 *                      EALREADY (this open holds it), EINVAL (reserved is
 *                      not zero), EAGAIN (SECURITY_STATE_SUSPENDED), EIO (a
 *                      stuck chip did not come back), ENXIO
 *                      (SECURITY_STATE_FAILED, SECURITY_STATE_DOWN)
 *   SECURITY_RELEASE   EPERM (this open does not hold it)
 *   SECURITY_TRANSMIT  EPERM (this open does not hold it, or the command or
 *                      a handle in it is not allowed), EINVAL (a size, the
 *                      header, reserved, or fewer than 10 bytes of room for
 *                      the response), ESTALE (the chip lost its state since
 *                      the claim), ETIMEDOUT, EINTR (the process is being
 *                      killed), EMSGSIZE (the response is larger than its
 *                      room; the command was carried out), EIO, EAGAIN and
 *                      ENXIO (the state, as for SECURITY_CLAIM)
 *
 * The request numbers and the structures are zedBSD's own.
 */

#ifndef KERN_UAPI_SECURITY_H
#define KERN_UAPI_SECURITY_H

#include <stdint.h>
#include <uapi/ioctl.h>

#define KERN_SECURITY_IOC_GROUP		'K'

/* What the chip speaks (security_info kind).  Zero is never reported. */
#define SECURITY_KIND_TPM2		1U

/* How the chip is reached (security_info link). */
#define SECURITY_LINK_FIFO		1U
#define SECURITY_LINK_CRB		2U

/*
 * What the chip can do now (security_info state).
 *
 *   READY      takes commands
 *   SUSPENDED  the system is going to sleep or coming back
 *   STUCK      did not answer in time; the next claim tries to free it
 *   FAILED     reported its own failure; nothing helps before a restart
 *   DOWN       was told that the power goes away
 */
#define SECURITY_STATE_READY		1U
#define SECURITY_STATE_SUSPENDED	2U
#define SECURITY_STATE_STUCK		3U
#define SECURITY_STATE_FAILED		4U
#define SECURITY_STATE_DOWN		5U

/* security_info flags: this open holds the claim. */
#define SECURITY_INFO_CLAIMED		0x0001U

/* The largest command and response, and the default and the longest wait of SECURITY_TRANSMIT in milliseconds. */
#define SECURITY_MESSAGE_MAX		4096U
#define SECURITY_TRANSMIT_DEFAULT_MS	30000U
#define SECURITY_TRANSMIT_MAX_MS	60000U

/*
 * What a chip is.  Read without touching the chip: the values are the ones
 * found when the driver attached, except state, flags and generation.
 * manufacturer and firmware are numbers in the machine's byte order;
 * start_method is the firmware table's.  max_command and max_response are
 * the smaller of the chip's and SECURITY_MESSAGE_MAX.  generation grows
 * whenever the chip lost its loaded keys and sessions.
 */
struct security_info {
	uint32_t kind;
	uint32_t link;
	uint32_t start_method;
	uint32_t state;
	uint32_t flags;
	uint32_t generation;
	uint32_t manufacturer;
	uint32_t firmware[2];
	uint32_t max_command;
	uint32_t max_response;
	uint32_t reserved[5];
};

/*
 * Taking the chip.  generation is filled by the kernel and goes into every
 * security_transmit of this claim; reserved must be zero.
 */
struct security_claim {
	uint32_t generation;
	uint32_t reserved[3];
};

/*
 * One command (command_size bytes at command) and where its response goes
 * (response_capacity bytes at response).  timeout_ms is the wait, 0 for
 * SECURITY_TRANSMIT_DEFAULT_MS.  generation is the one the claim gave: a
 * chip that lost its state since then answers ESTALE and gets nothing.
 * response_size is filled by the kernel; reserved must be zero.  The
 * pointers are 64 bits wide so every program passes the same structure.
 */
struct security_transmit {
	uint64_t command;
	uint64_t response;
	uint32_t command_size;
	uint32_t response_capacity;
	uint32_t response_size;
	uint32_t timeout_ms;
	uint32_t generation;
	uint32_t reserved[3];
};

#define SECURITY_GET_INFO	_IOR(KERN_SECURITY_IOC_GROUP, 0, struct security_info)
#define SECURITY_CLAIM		_IOWR(KERN_SECURITY_IOC_GROUP, 1, struct security_claim)
#define SECURITY_RELEASE	_IO(KERN_SECURITY_IOC_GROUP, 2)
#define SECURITY_TRANSMIT	_IOWR(KERN_SECURITY_IOC_GROUP, 3, struct security_transmit)

#endif
