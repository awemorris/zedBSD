/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Process open-file, mapping, and record-lock collection for base utilities.
 *
 * Walks processes, their open-file/mapping cursors, and their record-lock
 * cursors through a replaceable source interface (real /dev/system ioctls
 * or a host test source), enforces per-process and total limits, collapses
 * duplicate file mappings per process, and resolves pipe peers.
 */

#ifndef USERLAND_BASE_COMMON_PROCFILE_H
#define USERLAND_BASE_COMMON_PROCFILE_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/system.h>

/* Maximum open descriptors accepted from one process before refusing. */
#define PROCFILE_PROCESS_FD_MAX		65536U

/* Maximum records accepted in one collection before refusing. */
#define PROCFILE_RECORDS_MAX		1000000U

/* Maximum mapped regions accepted from one process as a walk safety bound. */
#define PROCFILE_PROCESS_MAPPED_MAX	65536U

/* Maximum lock entries accepted from one process as a walk safety bound. */
#define PROCFILE_PROCESS_LOCK_MAX	65536U

/*
 * Target socket, protection, and access-mode numbers matching UAPI so host
 * fixtures do not confuse host libc AF_INET6 with zedBSD AF_INET6.
 */
#define PROCFILE_AF_UNIX		1U
#define PROCFILE_AF_INET		2U
#define PROCFILE_AF_INET6		24U
#define PROCFILE_SOCK_STREAM		1U
#define PROCFILE_SOCK_DGRAM		2U
#define PROCFILE_IPPROTO_TCP		6U
#define PROCFILE_IPPROTO_UDP		17U
#define PROCFILE_PROT_READ		0x01U
#define PROCFILE_PROT_WRITE		0x02U
#define PROCFILE_PROT_EXEC		0x04U
#define PROCFILE_O_RDONLY		0x0000U
#define PROCFILE_O_WRONLY		0x0001U
#define PROCFILE_O_RDWR			0x0002U
#define PROCFILE_O_ACCMODE		0x0003U

/* TCP socket state constants matching enum tcp_state in the kernel. */
#define PROCFILE_TCP_CLOSED		0U
#define PROCFILE_TCP_LISTEN		1U
#define PROCFILE_TCP_SYN_SENT		2U
#define PROCFILE_TCP_SYN_RECEIVED	3U
#define PROCFILE_TCP_ESTABLISHED	4U
#define PROCFILE_TCP_FIN_WAIT_1		5U
#define PROCFILE_TCP_FIN_WAIT_2		6U
#define PROCFILE_TCP_CLOSE_WAIT		7U
#define PROCFILE_TCP_LAST_ACK		8U
#define PROCFILE_TCP_TIME_WAIT		9U
#define PROCFILE_TCP_CLOSING		10U

/* Limit reason codes stored in a list's limit_exceeded field. */
#define PROCFILE_LIMIT_NONE		0
#define PROCFILE_LIMIT_PROCESS_FDS	1
#define PROCFILE_LIMIT_TOTAL_RECORDS	2

/*
 * Reads the next process whose pid follows after_pid (-1 for the first).
 * Returns 0 on success, ENOENT after the last process, or an errno value.
 */
typedef int (*procfile_next_process_fn)(void *context, int32_t after_pid, struct process_info *out);

/*
 * Reads the next open-file, directory, or mapping entry for pid after
 * (last_slot, last_index), starting from KERN_SYSTEM_PROCESS_FILE_START.
 * Returns 0, ENOENT at end, EACCES if denied, ESRCH if vanished, or errno.
 */
typedef int (*procfile_next_file_fn)(void *context, int32_t pid, uint32_t last_slot, int32_t last_index, struct system_process_file *out);

/*
 * Reads the next record lock for pid after (last_descriptor, last_ordinal),
 * starting from (-1, 0).  Returns 0, ENOENT, EACCES, ESRCH, or errno.
 */
typedef int (*procfile_next_lock_fn)(void *context, int32_t pid, int32_t last_descriptor, uint32_t last_ordinal, struct system_process_lock *out);

/*
 * Virtual table of system query callbacks.  Tests populate all fields with
 * fake callbacks; production callers bind it to /dev/system.
 */
struct procfile_source {
	void *context;
	procfile_next_process_fn next_process;
	procfile_next_file_fn next_file;
	procfile_next_lock_fn next_lock;
};

/*
 * Process selection criteria applied while walking processes.
 *
 * When match_all is zero, a process matches if it satisfies any non-empty
 * list; when match_all is nonzero, it must satisfy every non-empty list.
 * When all three counts are zero, every process matches.
 */
struct procfile_filter {
	const int32_t *pids;
	size_t pid_count;
	const uint32_t *uids;
	size_t uid_count;
	const char *const *commands;
	size_t command_count;
	int match_all;
};

/*
 * One collected process-file record paired with its owning process summary.
 *
 * Duplicate MAPPED regions sharing (device, inode) within one process are
 * collapsed into one entry whose map_prot is the bitwise OR of all regions
 * and whose map_length holds the sum of their byte spans.
 */
struct procfile_file_entry {
	struct process_info process;
	struct system_process_file file;
	uint64_t map_length;
};

/*
 * Growable collection of process-file records plus counts of skipped
 * processes and whether a safety limit stopped collection.
 */
struct procfile_file_list {
	struct procfile_file_entry *entries;
	size_t count;
	size_t capacity;
	size_t unreadable_processes;
	int limit_exceeded;
};

/*
 * One collected record-lock entry paired with its owning process summary.
 */
struct procfile_lock_entry {
	struct process_info process;
	struct system_process_lock lock;
};

/*
 * Growable collection of record-lock entries plus counts of skipped
 * processes and whether a safety limit stopped collection.
 */
struct procfile_lock_list {
	struct procfile_lock_entry *entries;
	size_t count;
	size_t capacity;
	size_t unreadable_processes;
	int limit_exceeded;
};

/*
 * Binds source to an already-open /dev/system file descriptor stored at
 * system_fd (which must outlive every collection call on source).
 */
void procfile_system_source(struct procfile_source *source, int *system_fd);

/*
 * Opens /dev/system read-only, stores the descriptor at system_fd, and binds
 * source to it.  Returns 0 or an errno value.
 */
int procfile_open_system_source(struct procfile_source *source, int *system_fd);

/*
 * Closes the descriptor previously opened by procfile_open_system_source.
 */
void procfile_close_system_source(int *system_fd);

/*
 * Tests whether process matches the criteria in filter.  Returns 1 if it
 * matches, 0 otherwise.
 */
int procfile_filter_matches_process(const struct procfile_filter *filter, const struct process_info *process);

/*
 * Walks processes matching filter via source and collects their open files,
 * directories, and collapsed mappings into out.  Returns 0 or an errno value
 * (EOVERFLOW when a per-process or total limit is exceeded).
 */
int procfile_collect_files(const struct procfile_source *source, const struct procfile_filter *filter, struct procfile_file_list *out);

/*
 * Releases memory held by list and resets its fields to empty.
 */
void procfile_file_list_free(struct procfile_file_list *list);

/*
 * Walks processes matching filter via source and collects their held record
 * locks into out.  Returns 0 or an errno value.
 */
int procfile_collect_locks(const struct procfile_source *source, const struct procfile_filter *filter, struct procfile_lock_list *out);

/*
 * Releases memory held by list and resets its fields to empty.
 */
void procfile_lock_list_free(struct procfile_lock_list *list);

/*
 * Finds other pipe entries in list sharing the same pipe inode as the entry
 * at entry_index.  Stores up to capacity matching indices in peer_indices
 * and returns the total number of peers found.
 */
size_t procfile_find_pipe_peers(const struct procfile_file_list *list, size_t entry_index, size_t *peer_indices, size_t capacity);

#endif
