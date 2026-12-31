/* -*- mode: c; c-file-style: "linux"; tab-width: 8; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * File systems made by a program: /dev/userfs.
 *
 * A program (the daemon) opens /dev/userfs and mounts it on a directory of
 * its own with USERFS_IOC_MOUNT.  The kernel then gives it one request at a
 * time through USERFS_IOC_RECEIVE and takes the answers, in any order,
 * through USERFS_IOC_REPLY.  Any number of threads may do so.
 *
 * The bytes of a file do not pass through the requests.  The answer to
 * USERFS_OPEN is a descriptor of an ordinary local file of the full size,
 * and reads, writes and mappings work on that file.  A part of it that is
 * not there yet is asked for with USERFS_FETCH and is given with
 * USERFS_IOC_FILL.
 *
 * Every number is in the machine's own byte order, and every structure has
 * the same layout for a 32-bit and a 64-bit program.  A flag that is not
 * defined here and a reserved field that is not zero are refused.
 */

#ifndef KERN_UAPI_USERFS_H
#define KERN_UAPI_USERFS_H

#include <stdint.h>
#include <uapi/ioctl.h>

#define KERN_USERFS_IOC_GROUP	'U'

/* The version of this interface, and the node every mount starts from. */
#define USERFS_VERSION		1U
#define USERFS_ROOT_NODE	1U

/* A fetch is made of whole units of this many bytes; only the last one of a file may be short. */
#define USERFS_UNIT		65536U

/* The most bytes: a name, one request or reply, one FILL, and the list of one directory. */
#define USERFS_NAME_MAX		255U
#define USERFS_MESSAGE_MAX	8192U
#define USERFS_FILL_MAX		4194304U
#define USERFS_LIST_MAX		268435456U

/* What a node is and how it looks. */
struct userfs_attr {
	uint64_t node;		/* the daemon's number for it, never 0; st_ino */
	uint64_t size;		/* in bytes, at most INT64_MAX */
	uint64_t blocks;	/* what it takes on a disk, in 512 bytes; at most INT64_MAX / 512 */
	int64_t atime;		/* seconds since 1970 */
	int64_t mtime;
	int64_t ctime;
	uint32_t atime_nsec;	/* 0 to 999999999 */
	uint32_t mtime_nsec;
	uint32_t ctime_nsec;
	uint32_t mode;		/* S_IFREG or S_IFDIR, and the permission bits */
	uint32_t nlink;
	uint32_t flags;		/* 0 */
	uint64_t reserved;	/* 0 */
};

/* What a request asks for (kind).  An unknown one is answered with ENOSYS. */
#define USERFS_LOOKUP		1U	/* the node of a name; the name may be ".." */
#define USERFS_GETATTR		2U
#define USERFS_SETATTR		3U
#define USERFS_OPENDIR		4U	/* the list of a directory */
#define USERFS_OPEN		5U	/* the local file with a node's bytes */
#define USERFS_FETCH		6U	/* bytes the local file does not have yet */
#define USERFS_MODIFY		7U	/* the bytes are about to change */
#define USERFS_SYNC		8U	/* make what was answered survive a power failure */
#define USERFS_CREATE		9U
#define USERFS_MKDIR		10U
#define USERFS_UNLINK		11U
#define USERFS_RMDIR		12U
#define USERFS_RENAME		13U
/* A kind from here on is a notice: its id is 0 and it takes no reply. */
#define USERFS_NOTICE		64U
#define USERFS_RELEASE		64U	/* a content is no longer used */

/* The flags of USERFS_SETATTR: the fields of attr to take over. */
#define USERFS_SET_MODE		0x00000001U
#define USERFS_SET_ATIME	0x00000002U
#define USERFS_SET_MTIME	0x00000004U
/* The flags of USERFS_OPEN: nobody will read the old bytes, and the file is about to change; if ended with USERFS_RELEASE_UNUSED, keep the old bytes. */
#define USERFS_OPEN_TRUNCATE	0x00000001U
/* The flags of USERFS_RENAME: fail with EEXIST when the new name is taken. */
#define USERFS_RENAME_NOREPLACE	0x00000001U
/*
 * The flags of USERFS_RELEASE: the bytes, the size or the time may have
 * changed; the content was never used (abandoned open or refused reply).
 * Every OPEN reply with error 0 for which REPLY returned 0 is followed by
 * exactly one RELEASE; the next OPEN of the same node waits until that
 * reply and, when needed, that RELEASE have been queued.
 */
#define USERFS_RELEASE_MODIFIED	0x00000001U
#define USERFS_RELEASE_UNUSED	0x00000002U

struct userfs_request {
	uint32_t size;		/* of this record and the names behind it */
	uint32_t kind;
	uint64_t id;		/* for the reply; 0 for a notice */
	uint64_t node;		/* what it is about; for a name, the directory */
	uint64_t node2;		/* RENAME: the new directory */
	uint64_t content;	/* one use of a local file, from OPEN to RELEASE */
	uint64_t offset;	/* FETCH */
	uint64_t length;	/* FETCH */
	uint32_t flags;		/* of the kind */
	uint32_t mode;		/* CREATE, MKDIR: the permission bits */
	uint32_t name_offset;	/* from the start of this record; 0 for no name */
	uint32_t name_length;	/* without the NUL that follows the name */
	uint32_t name2_offset;	/* RENAME: the new name */
	uint32_t name2_length;
	struct userfs_attr attr;	/* SETATTR; RELEASE: size, mtime and ctime */
};

/* The flags of a reply: every byte is in the local file already (OPEN). */
#define USERFS_REPLY_PRESENT	0x00000001U

struct userfs_reply {
	uint32_t size;		/* of this record */
	uint32_t error;		/* 0, or why it failed (an errno) */
	uint64_t id;		/* of the request */
	int32_t descriptor;	/* OPEN, OPENDIR; -1 for the others */
	uint32_t flags;
	uint64_t reserved;	/* 0 */
	struct userfs_attr attr;	/* the node the request found, made or changed */
	uint64_t replaced;	/* RENAME: the node that lost its name; 0 for none */
	uint32_t replaced_nlink;	/* the links it still has */
	uint32_t reserved2;	/* 0 */
};

/*
 * One name of a directory's list, which is an ordinary file of these
 * records.  A record starts on 8 bytes; the name and zeroes up to the next
 * 8 bytes follow it.  "." and ".." are not listed.
 */
struct userfs_entry {
	uint64_t position;	/* the byte of the file this record starts at */
	uint64_t node;
	uint32_t size;		/* of this record, its name and the zeroes */
	uint32_t type;		/* S_IFREG or S_IFDIR */
	uint32_t name_offset;	/* from the start of this record */
	uint32_t name_length;
};

/* The flags of a mount. */
#define USERFS_MOUNT_READONLY	0x00000001U
#define USERFS_MOUNT_NOEXEC	0x00000002U

struct userfs_mount {
	uint32_t version;	/* USERFS_VERSION; on EPROTONOSUPPORT, the newest one the kernel has */
	uint32_t flags;
	int32_t directory;	/* an open descriptor of the directory to mount on */
	uint32_t reserved;	/* 0 */
	uint64_t features;	/* in: the options the daemon knows; out: those of them in use */
	char name[32];		/* the source shown by mount(8), 1 to 31 bytes of 0x21..0x7e, not starting with '/', with a NUL */
	uint64_t reserved2[5];	/* 0 */
};

/* Memory of the daemon that holds a request or a reply. */
struct userfs_buffer {
	uint64_t address;	/* must fit in a pointer */
	uint32_t length;	/* RECEIVE: the room, at least USERFS_MESSAGE_MAX; out: the bytes given */
	uint32_t reserved;	/* 0 */
};

/* Bytes that arrived for a content. */
struct userfs_fill {
	uint64_t content;
	uint64_t offset;	/* on a unit */
	uint64_t length;	/* 1 to USERFS_FILL_MAX when address != 0 (no cap when address == 0); whole units, or up to EOF; offset + length must not overflow */
	uint64_t address;	/* where they are (must fit in a pointer); 0 when they are in the local file already */
};

/* What statvfs(2) shows.  Counts are zero (block size defaults to USERFS_UNIT) until set. */
struct userfs_space {
	uint64_t block_size;	/* a power of two, 512 to 1048576 */
	uint64_t blocks;	/* blocks * block_size at most INT64_MAX */
	uint64_t blocks_free;	/* at most blocks */
	uint64_t nodes;
	uint64_t nodes_free;	/* at most nodes */
};

#define USERFS_IOC_MOUNT	_IOWR(KERN_USERFS_IOC_GROUP, 1, struct userfs_mount)
#define USERFS_IOC_RECEIVE	_IOWR(KERN_USERFS_IOC_GROUP, 2, struct userfs_buffer)
#define USERFS_IOC_REPLY	_IOW(KERN_USERFS_IOC_GROUP, 3, struct userfs_buffer)
#define USERFS_IOC_FILL		_IOW(KERN_USERFS_IOC_GROUP, 4, struct userfs_fill)
#define USERFS_IOC_SPACE	_IOW(KERN_USERFS_IOC_GROUP, 5, struct userfs_space)

_Static_assert(sizeof(struct userfs_attr) == 80U, "userfs attributes ABI");
_Static_assert(sizeof(struct userfs_request) == 160U, "userfs request ABI");
_Static_assert(sizeof(struct userfs_reply) == 128U, "userfs reply ABI");
_Static_assert(sizeof(struct userfs_entry) == 32U, "userfs entry ABI");
_Static_assert(sizeof(struct userfs_mount) == 96U, "userfs mount ABI");
_Static_assert(sizeof(struct userfs_buffer) == 16U, "userfs buffer ABI");
_Static_assert(sizeof(struct userfs_fill) == 32U, "userfs fill ABI");
_Static_assert(sizeof(struct userfs_space) == 40U, "userfs space ABI");

#endif
