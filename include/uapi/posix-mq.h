/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_POSIX_MQ_H
#define KERN_UAPI_POSIX_MQ_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/*
 * The operation, the first argument of KERN_SYS_posix_mq.
 *
 * OPEN(name, oflag, mode, attr) returns a descriptor; attr is the address
 * of a struct kern_posix_mq_attr, 0 for the defaults.
 * UNLINK(name) returns 0.
 * SEND(fd, xfer) returns 0; RECEIVE(fd, xfer) returns the length of the
 * message and writes its priority to xfer.
 * GETATTR(fd, attr) and SETATTR(fd, attr, old attr or 0) return 0.
 * NOTIFY(fd, notify) returns 0; notify 0 removes the caller's
 * registration.
 */
#define KERN_POSIX_MQ_OPEN	0U
#define KERN_POSIX_MQ_UNLINK	1U
#define KERN_POSIX_MQ_SEND	2U
#define KERN_POSIX_MQ_RECEIVE	3U
#define KERN_POSIX_MQ_GETATTR	4U
#define KERN_POSIX_MQ_SETATTR	5U
#define KERN_POSIX_MQ_NOTIFY	6U

/* Flags of struct kern_posix_mq_xfer. */
#define KERN_POSIX_MQ_CANCELABLE	0x0001U
#define KERN_POSIX_MQ_TIMED		0x0002U

/* Kinds of notification. */
#define KERN_POSIX_MQ_NOTIFY_NONE	0U
#define KERN_POSIX_MQ_NOTIFY_SIGNAL	1U
#define KERN_POSIX_MQ_NOTIFY_THREAD	2U

/* Limits. */
#define KERN_POSIX_MQ_NAME_MAX		255U
#define KERN_POSIX_MQ_PRIO_MAX		32U
#define KERN_POSIX_MQ_DEFAULT_MAXMSG	10
#define KERN_POSIX_MQ_DEFAULT_MSGSIZE	8192
#define KERN_POSIX_MQ_MAXMSG_MAX	1024
#define KERN_POSIX_MQ_MSGSIZE_MAX	65536
#define KERN_POSIX_MQ_QUEUE_BYTES_MAX	4194304U
#define KERN_POSIX_MQ_TOTAL_BYTES_MAX	16777216U
#define KERN_POSIX_MQ_SLOTS		256U

struct kern_posix_mq_attr {
	int64_t flags, maxmsg, msgsize, curmsgs;
};

/*
 * buffer and length describe the message; the timeout, an absolute
 * CLOCK_REALTIME time, is read only with KERN_POSIX_MQ_TIMED.
 */
struct kern_posix_mq_xfer {
	uint64_t buffer, length;
	int64_t timeout_sec, timeout_nsec;
	uint32_t priority, flags;
};

/* value carries the sigev_value bits, or libc's token for THREAD. */
struct kern_posix_mq_notify {
	uint32_t kind;
	int32_t signo;
	uint64_t value;
};

_Static_assert(sizeof(struct kern_posix_mq_attr) == 32U, "mq attr ABI");
_Static_assert(sizeof(struct kern_posix_mq_xfer) == 40U, "mq xfer ABI");
_Static_assert(sizeof(struct kern_posix_mq_notify) == 16U, "mq notify ABI");

#ifdef __cplusplus
}
#endif

#endif
