/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_RECORD_LOCK_H
#define KERN_KERN_RECORD_LOCK_H

#include <stdint.h>

struct file;
struct inode;
struct process;
struct flock_record;

#define RECORD_LOCK_KIND_POSIX		1U
#define RECORD_LOCK_KIND_OFD		2U
#define RECORD_LOCK_KIND_FLOCK		3U

#define RECORD_LOCK_TYPE_READ		1U
#define RECORD_LOCK_TYPE_WRITE		2U

#define RECORD_LOCK_FLAG_WAITERS	0x1U

#define RECORD_LOCK_SUMMARY_READ	0x01U
#define RECORD_LOCK_SUMMARY_WRITE	0x02U
#define RECORD_LOCK_SUMMARY_WHOLE	0x04U

/*
 * Snapshot of one record lock held on an inode.
 */
struct record_lock_view {
	unsigned kind;
	unsigned type;
	unsigned flags;
	int64_t start;
	int64_t end;
};

int
record_lock_fcntl(
	struct process *owner,
	struct file *file,
	int command,
	struct flock_record *request);

int
record_lock_flock(
	struct process *owner,
	struct file *file,
	int operation);

void
record_lock_release_process_inode(
	struct process *owner,
	struct inode *inode);

void
record_lock_release_file(
	struct file *file);

void
record_lock_inode_destroy(
	struct inode *inode);

int
record_lock_report(
	struct inode *inode,
	struct process *process,
	struct file *file,
	unsigned ordinal,
	struct record_lock_view *view);

unsigned
record_lock_summary(
	struct inode *inode,
	struct process *process,
	struct file *file);

#endif
