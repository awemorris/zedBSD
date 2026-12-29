/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Process open-file, mapping, and record-lock collection for base utilities.
 */

#include <sys/ioctl.h>

#include "userland/base/common/procfile.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __ZEDBSD__
#include <uapi/mman.h>
#include <uapi/netinet.h>
#include <uapi/socket.h>
#endif

/* Initial record capacity before doubling on growth. */
#define PROCFILE_FIRST_CAPACITY		128U

/* Path to the kernel system inspection device. */
#define PROCFILE_SYSTEM_DEVICE		"/dev/system"

#ifdef __ZEDBSD__
_Static_assert(AF_UNIX == PROCFILE_AF_UNIX, "AF_UNIX must match");
_Static_assert(AF_INET == PROCFILE_AF_INET, "AF_INET must match");
_Static_assert(AF_INET6 == PROCFILE_AF_INET6, "AF_INET6 must match");
_Static_assert(SOCK_STREAM == PROCFILE_SOCK_STREAM, "SOCK_STREAM must match");
_Static_assert(SOCK_DGRAM == PROCFILE_SOCK_DGRAM, "SOCK_DGRAM must match");
_Static_assert(IPPROTO_TCP == PROCFILE_IPPROTO_TCP, "IPPROTO_TCP must match");
_Static_assert(IPPROTO_UDP == PROCFILE_IPPROTO_UDP, "IPPROTO_UDP must match");
_Static_assert(PROT_READ == PROCFILE_PROT_READ, "PROT_READ must match");
_Static_assert(PROT_WRITE == PROCFILE_PROT_WRITE, "PROT_WRITE must match");
_Static_assert(PROT_EXEC == PROCFILE_PROT_EXEC, "PROT_EXEC must match");
_Static_assert(O_RDONLY == PROCFILE_O_RDONLY, "O_RDONLY must match");
_Static_assert(O_WRONLY == PROCFILE_O_WRONLY, "O_WRONLY must match");
_Static_assert(O_RDWR == PROCFILE_O_RDWR, "O_RDWR must match");
_Static_assert(O_ACCMODE == PROCFILE_O_ACCMODE, "O_ACCMODE must match");
#endif

static int system_next_process(void *context, int32_t after_pid, struct process_info *out);
static int system_next_file(void *context, int32_t pid, uint32_t last_slot, int32_t last_index, struct system_process_file *out);
static int system_next_lock(void *context, int32_t pid, int32_t last_descriptor, uint32_t last_ordinal, struct system_process_lock *out);
static int filter_has_pid(const struct procfile_filter *filter, int32_t pid);
static int filter_has_uid(const struct procfile_filter *filter, uint32_t uid);
static int filter_has_command(const struct procfile_filter *filter, const char *command);
static int grow_file_list(struct procfile_file_list *list);
static int grow_lock_list(struct procfile_lock_list *list);
static size_t find_mapped_duplicate(const struct procfile_file_list *list, size_t start_index, const struct system_process_file *record);
static void merge_mapped_entry(struct procfile_file_entry *existing, const struct system_process_file *record);
static int collect_process_files(const struct procfile_source *source, const struct process_info *process, struct procfile_file_list *out);
static int collect_process_locks(const struct procfile_source *source, const struct process_info *process, struct procfile_lock_list *out);

/*
 * Binds source to an already-open /dev/system file descriptor stored at
 * system_fd.
 */
void
procfile_system_source(
	struct procfile_source *source,
	int *system_fd)
{
	/* Rejects missing pointers cleanly. */
	if (source == NULL || system_fd == NULL)
		return;

	/* Populates the system ioctl callbacks. */
	source->context = system_fd;
	source->next_process = system_next_process;
	source->next_file = system_next_file;
	source->next_lock = system_next_lock;
}

/*
 * Opens /dev/system read-only, stores the descriptor at system_fd, and binds
 * source to it.
 */
int
procfile_open_system_source(
	struct procfile_source *source,
	int *system_fd)
{
	int descriptor;
	int error;

	/* Rejects missing output pointers. */
	if (source == NULL || system_fd == NULL)
		return EINVAL;

	/* Opens the system inspection device. */
	*system_fd = -1;
	descriptor = open(PROCFILE_SYSTEM_DEVICE, O_RDONLY);
	if (descriptor < 0) {
		error = errno;
		return error;
	}

	/* Binds the source structure to the opened descriptor. */
	*system_fd = descriptor;
	procfile_system_source(source, system_fd);

	/* Succeeded: caller holds an open system source. */
	return 0;
}

/*
 * Closes the descriptor previously opened by procfile_open_system_source.
 */
void
procfile_close_system_source(
	int *system_fd)
{
	/* Ignores a missing or already closed descriptor. */
	if (system_fd == NULL || *system_fd < 0)
		return;

	(void)close(*system_fd);
	*system_fd = -1;
}

/*
 * Tests whether process matches the criteria in filter.
 *
 * Returns 1 if the process is selected, 0 otherwise.
 */
int
procfile_filter_matches_process(
	const struct procfile_filter *filter,
	const struct process_info *process)
{
	int has_pid;
	int has_uid;
	int has_command;
	int matched_pid;
	int matched_uid;
	int matched_command;

	/* Matches every process when no process filter is supplied. */
	if (process == NULL)
		return 0;
	if (filter == NULL)
		return 1;

	has_pid = filter->pid_count != 0 && filter->pids != NULL;
	has_uid = filter->uid_count != 0 && filter->uids != NULL;
	has_command = filter->command_count != 0 && filter->commands != NULL;

	/* Matches everything when every criterion list is empty. */
	if (!has_pid && !has_uid && !has_command)
		return 1;

	matched_pid = has_pid ? filter_has_pid(filter, process->pid) : 0;
	matched_uid = has_uid ? filter_has_uid(filter, process->uid) : 0;
	matched_command = has_command ? filter_has_command(filter, process->command) : 0;

	/* Applies AND across active lists when match_all is set. */
	if (filter->match_all != 0) {
		if (has_pid && !matched_pid)
			return 0;
		if (has_uid && !matched_uid)
			return 0;
		if (has_command && !matched_command)
			return 0;

		/* Succeeded: all active criteria matched. */
		return 1;
	}

	/* Applies OR across active lists by default. */
	if (matched_pid || matched_uid || matched_command)
		return 1;

	/* Reports no match. */
	return 0;
}

/*
 * Walks processes matching filter via source and collects their open files,
 * directories, and collapsed mappings into out.
 */
int
procfile_collect_files(
	const struct procfile_source *source,
	const struct procfile_filter *filter,
	struct procfile_file_list *out)
{
	struct process_info process;
	int32_t after_pid;
	int matched;
	int error;

	/* Validates required source and output pointers. */
	if (source == NULL ||
	    source->next_process == NULL ||
	    source->next_file == NULL ||
	    out == NULL)
		return EINVAL;

	/* Starts with an empty list. */
	memset(out, 0, sizeof(*out));

	/* Walks every process in ascending pid order until ENOENT. */
	after_pid = -1;
	for (;;) {
		memset(&process, 0, sizeof(process));
		error = source->next_process(source->context, after_pid, &process);
		if (error == ENOENT)
			break;
		if (error != 0)
			goto failed;

		/* Ensures the process cursor strictly advances. */
		if (after_pid >= 0 && process.pid <= after_pid) {
			error = EINVAL;
			goto failed;
		}
		process.command[sizeof(process.command) - 1U] = '\0';
		after_pid = process.pid;

		/* Skips processes excluded by the caller's process filter. */
		matched = procfile_filter_matches_process(filter, &process);
		if (!matched)
			continue;

		/* Collects all open files and collapsed mappings for this process. */
		error = collect_process_files(source, &process, out);
		if (error != 0)
			goto failed;
	}

	/* Succeeded: out holds every collected entry. */
	return 0;

failed:
	/* Frees any partial array while preserving unreadable and limit diagnostics. */
	free(out->entries);
	out->entries = NULL;
	out->count = 0;
	out->capacity = 0;
	return error;
}

/*
 * Releases memory held by list and resets its fields to empty.
 */
void
procfile_file_list_free(
	struct procfile_file_list *list)
{
	/* Ignores a NULL list pointer. */
	if (list == NULL)
		return;

	free(list->entries);
	memset(list, 0, sizeof(*list));
}

/*
 * Walks processes matching filter via source and collects their held record
 * locks into out.
 */
int
procfile_collect_locks(
	const struct procfile_source *source,
	const struct procfile_filter *filter,
	struct procfile_lock_list *out)
{
	struct process_info process;
	int32_t after_pid;
	int matched;
	int error;

	/* Validates required source and output pointers. */
	if (source == NULL ||
	    source->next_process == NULL ||
	    source->next_lock == NULL ||
	    out == NULL)
		return EINVAL;

	/* Starts with an empty list. */
	memset(out, 0, sizeof(*out));

	/* Walks every process in ascending pid order until ENOENT. */
	after_pid = -1;
	for (;;) {
		memset(&process, 0, sizeof(process));
		error = source->next_process(source->context, after_pid, &process);
		if (error == ENOENT)
			break;
		if (error != 0)
			goto failed;

		/* Ensures the process cursor strictly advances. */
		if (after_pid >= 0 && process.pid <= after_pid) {
			error = EINVAL;
			goto failed;
		}
		process.command[sizeof(process.command) - 1U] = '\0';
		after_pid = process.pid;

		/* Skips processes excluded by the caller's process filter. */
		matched = procfile_filter_matches_process(filter, &process);
		if (!matched)
			continue;

		/* Collects all held record locks for this process. */
		error = collect_process_locks(source, &process, out);
		if (error != 0)
			goto failed;
	}

	/* Succeeded: out holds every collected lock entry. */
	return 0;

failed:
	/* Frees any partial array while preserving unreadable and limit diagnostics. */
	free(out->entries);
	out->entries = NULL;
	out->count = 0;
	out->capacity = 0;
	return error;
}

/*
 * Releases memory held by list and resets its fields to empty.
 */
void
procfile_lock_list_free(
	struct procfile_lock_list *list)
{
	/* Ignores a NULL list pointer. */
	if (list == NULL)
		return;

	free(list->entries);
	memset(list, 0, sizeof(*list));
}

/*
 * Finds other pipe entries in list sharing the same pipe inode as entry_index.
 */
size_t
procfile_find_pipe_peers(
	const struct procfile_file_list *list,
	size_t entry_index,
	size_t *peer_indices,
	size_t capacity)
{
	const struct procfile_file_entry *target;
	size_t index;
	size_t found;

	/* Rejects missing lists, out-of-range indices, and non-pipe entries. */
	if (list == NULL || entry_index >= list->count)
		return 0;

	target = &list->entries[entry_index];
	if (target->file.kind != KERN_SYSTEM_FILE_KIND_PIPE ||
	    target->file.inode == 0ULL)
		return 0;

	/* Scans for other pipe records carrying the same inode number. */
	found = 0;
	for (index = 0; index < list->count; index++) {
		if (index == entry_index)
			continue;
		if (list->entries[index].file.kind != KERN_SYSTEM_FILE_KIND_PIPE)
			continue;
		if (list->entries[index].file.inode != target->file.inode)
			continue;

		if (peer_indices != NULL && found < capacity)
			peer_indices[found] = index;
		found++;
	}

	/* Succeeded: returns total peer count. */
	return found;
}

/* Queries /dev/system for the process after after_pid. */
static int
system_next_process(
	void *context,
	int32_t after_pid,
	struct process_info *out)
{
	int descriptor;
	int status;
	int error;

	descriptor = *(int *)context;
	memset(out, 0, sizeof(*out));
	out->version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	out->struct_size = (uint32_t)sizeof(*out);
	out->pid = after_pid;

	/* Queries the kernel for the next process. */
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, out);
	if (status != 0) {
		error = errno;
		return error;
	}

	/* Rejects incompatible response versions or sizes. */
	if (out->version != KERN_SYSTEM_PROCESS_INFO_VERSION ||
	    out->struct_size != sizeof(*out))
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Queries /dev/system for the next file, directory, or mapping of pid. */
static int
system_next_file(
	void *context,
	int32_t pid,
	uint32_t last_slot,
	int32_t last_index,
	struct system_process_file *out)
{
	int descriptor;
	int status;
	int error;

	descriptor = *(int *)context;
	memset(out, 0, sizeof(*out));
	out->version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	out->struct_size = (uint32_t)sizeof(*out);
	out->pid = pid;
	out->slot = last_slot;
	out->index = last_index;

	/* Queries the kernel for the next entry after the cursor. */
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS_FILE, out);
	if (status != 0) {
		error = errno;
		return error;
	}

	/* Rejects incompatible response versions or sizes. */
	if (out->version != KERN_SYSTEM_PROCESS_FILE_VERSION ||
	    out->struct_size != sizeof(*out))
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Queries /dev/system for the next record lock held by pid. */
static int
system_next_lock(
	void *context,
	int32_t pid,
	int32_t last_descriptor,
	uint32_t last_ordinal,
	struct system_process_lock *out)
{
	int descriptor;
	int status;
	int error;

	descriptor = *(int *)context;
	memset(out, 0, sizeof(*out));
	out->version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	out->struct_size = (uint32_t)sizeof(*out);
	out->pid = pid;
	out->descriptor = last_descriptor;
	out->ordinal = last_ordinal;

	/* Queries the kernel for the next lock after the cursor. */
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS_LOCK, out);
	if (status != 0) {
		error = errno;
		return error;
	}

	/* Rejects incompatible response versions or sizes. */
	if (out->version != KERN_SYSTEM_PROCESS_LOCK_VERSION ||
	    out->struct_size != sizeof(*out))
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Tests whether pid appears in filter->pids. */
static int
filter_has_pid(
	const struct procfile_filter *filter,
	int32_t pid)
{
	size_t index;

	/* Scans the configured PID list. */
	for (index = 0; index < filter->pid_count; index++) {
		if (filter->pids[index] == pid)
			return 1;
	}

	/* Reports no matching PID. */
	return 0;
}

/* Tests whether uid appears in filter->uids. */
static int
filter_has_uid(
	const struct procfile_filter *filter,
	uint32_t uid)
{
	size_t index;

	/* Scans the configured UID list. */
	for (index = 0; index < filter->uid_count; index++) {
		if (filter->uids[index] == uid)
			return 1;
	}

	/* Reports no matching UID. */
	return 0;
}

/* Tests whether command starts with any prefix in filter->commands. */
static int
filter_has_command(
	const struct procfile_filter *filter,
	const char *command)
{
	size_t index;
	size_t length;
	const char *prefix;

	/* Scans the configured command prefix list. */
	for (index = 0; index < filter->command_count; index++) {
		prefix = filter->commands[index];
		if (prefix == NULL)
			continue;

		length = strlen(prefix);
		if (strncmp(command, prefix, length) == 0)
			return 1;
	}

	/* Reports no matching command prefix. */
	return 0;
}

/* Doubles the capacity of a file entry list. */
static int
grow_file_list(
	struct procfile_file_list *list)
{
	struct procfile_file_entry *grown;
	size_t capacity;

	/* Computes the next allocation capacity safely. */
	if (list->capacity == 0) {
		capacity = PROCFILE_FIRST_CAPACITY;
	} else {
		if (list->capacity > SIZE_MAX / 2U)
			return EOVERFLOW;
		capacity = list->capacity * 2U;
	}

	if (capacity > SIZE_MAX / sizeof(*grown))
		return EOVERFLOW;

	/* Reallocates the backing array. */
	grown = realloc(list->entries, capacity * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	list->entries = grown;
	list->capacity = capacity;

	/* Succeeded. */
	return 0;
}

/* Doubles the capacity of a lock entry list. */
static int
grow_lock_list(
	struct procfile_lock_list *list)
{
	struct procfile_lock_entry *grown;
	size_t capacity;

	/* Computes the next allocation capacity safely. */
	if (list->capacity == 0) {
		capacity = PROCFILE_FIRST_CAPACITY;
	} else {
		if (list->capacity > SIZE_MAX / 2U)
			return EOVERFLOW;
		capacity = list->capacity * 2U;
	}

	if (capacity > SIZE_MAX / sizeof(*grown))
		return EOVERFLOW;

	/* Reallocates the backing array. */
	grown = realloc(list->entries, capacity * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	list->entries = grown;
	list->capacity = capacity;

	/* Succeeded. */
	return 0;
}

/* Searches the current process's mappings for an existing (device, inode). */
static size_t
find_mapped_duplicate(
	const struct procfile_file_list *list,
	size_t start_index,
	const struct system_process_file *record)
{
	size_t index;
	const struct system_process_file *existing;

	/* Scans mapped entries belonging to the current process only. */
	for (index = start_index; index < list->count; index++) {
		existing = &list->entries[index].file;
		if (existing->slot != KERN_SYSTEM_PROCESS_FILE_MAPPED)
			continue;
		if (existing->device == record->device &&
		    existing->inode == record->inode)
			return index;
	}

	/* Reports no duplicate mapping found. */
	return SIZE_MAX;
}

/* Merges a subsequent mapping of the same (device, inode) into existing. */
static void
merge_mapped_entry(
	struct procfile_file_entry *existing,
	const struct system_process_file *record)
{
	uint64_t span;

	/* Combines protection bits so any PROT_EXEC classifies the file as txt. */
	existing->file.map_prot |= record->map_prot;

	/* Expands the recorded address span and accumulates mapped byte length. */
	if (record->map_start < existing->file.map_start)
		existing->file.map_start = record->map_start;
	if (record->map_end > existing->file.map_end)
		existing->file.map_end = record->map_end;

	span = 0ULL;
	if (record->map_end >= record->map_start)
		span = record->map_end - record->map_start;
	existing->map_length += span;

	/* Keeps a path and status flags if the earlier entry lacked one. */
	if (existing->file.path[0] == '\0' && record->path[0] != '\0') {
		memcpy(existing->file.path, record->path, sizeof(existing->file.path));
		existing->file.path[sizeof(existing->file.path) - 1U] = '\0';
	}
	existing->file.flags |= (record->flags & (KERN_SYSTEM_PROCESS_FILE_DELETED |
						  KERN_SYSTEM_PROCESS_FILE_PATH_CUT));
}

/* Walks all file, directory, and mapping records of one process. */
static int
collect_process_files(
	const struct procfile_source *source,
	const struct process_info *process,
	struct procfile_file_list *out)
{
	struct system_process_file record;
	struct procfile_file_entry *entry;
	size_t process_start;
	size_t duplicate;
	uint32_t last_slot;
	int32_t last_index;
	unsigned int fd_count;
	unsigned int mapped_count;
	int error;

	process_start = out->count;
	last_slot = KERN_SYSTEM_PROCESS_FILE_START;
	last_index = 0;
	fd_count = 0U;
	mapped_count = 0U;

	/* Advances the cursor across CWD, ROOT, DESCRIPTOR, and MAPPED slots. */
	for (;;) {
		memset(&record, 0, sizeof(record));
		error = source->next_file(source->context,
					  process->pid,
					  last_slot,
					  last_index,
					  &record);
		if (error == ENOENT)
			break;
		if (error == EACCES) {
			out->unreadable_processes++;
			break;
		}
		if (error == ESRCH)
			break;
		if (error != 0)
			return error;

		/* Verifies cursor progression to prevent infinite loops. */
		if (last_slot != KERN_SYSTEM_PROCESS_FILE_START) {
			if (record.slot < last_slot ||
			    (record.slot == last_slot && record.index <= last_index))
				return EINVAL;
		}
		record.path[sizeof(record.path) - 1U] = '\0';
		last_slot = record.slot;
		last_index = record.index;

		/* Enforces per-process descriptor and safety mapping limits. */
		if (record.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
			if (fd_count >= PROCFILE_PROCESS_FD_MAX) {
				out->limit_exceeded = PROCFILE_LIMIT_PROCESS_FDS;
				return EOVERFLOW;
			}
			fd_count++;
		} else if (record.slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
			if (mapped_count >= PROCFILE_PROCESS_MAPPED_MAX) {
				out->limit_exceeded = PROCFILE_LIMIT_PROCESS_FDS;
				return EOVERFLOW;
			}
			mapped_count++;

			/* Collapses duplicate (device, inode) mappings within this process. */
			duplicate = find_mapped_duplicate(out, process_start, &record);
			if (duplicate != SIZE_MAX) {
				merge_mapped_entry(&out->entries[duplicate], &record);
				continue;
			}
		}

		/* Enforces the total collected record limit across all processes. */
		if (out->count >= PROCFILE_RECORDS_MAX) {
			out->limit_exceeded = PROCFILE_LIMIT_TOTAL_RECORDS;
			return EOVERFLOW;
		}

		/* Grows the output array when full and appends the new entry. */
		if (out->count == out->capacity) {
			error = grow_file_list(out);
			if (error != 0)
				return error;
		}

		entry = &out->entries[out->count];
		entry->process = *process;
		entry->file = record;
		if (record.slot == KERN_SYSTEM_PROCESS_FILE_MAPPED &&
		    record.map_end >= record.map_start) {
			entry->map_length = record.map_end - record.map_start;
		} else {
			entry->map_length = 0ULL;
		}
		out->count++;
	}

	/* Succeeded. */
	return 0;
}

/* Walks all record locks held through one process's descriptor table. */
static int
collect_process_locks(
	const struct procfile_source *source,
	const struct process_info *process,
	struct procfile_lock_list *out)
{
	struct system_process_lock record;
	struct procfile_lock_entry *entry;
	int32_t last_descriptor;
	uint32_t last_ordinal;
	unsigned int lock_count;
	int error;

	last_descriptor = -1;
	last_ordinal = 0U;
	lock_count = 0U;

	/* Advances the lock cursor until ENOENT, EACCES, or ESRCH. */
	for (;;) {
		memset(&record, 0, sizeof(record));
		error = source->next_lock(source->context,
					  process->pid,
					  last_descriptor,
					  last_ordinal,
					  &record);
		if (error == ENOENT)
			break;
		if (error == EACCES) {
			out->unreadable_processes++;
			break;
		}
		if (error == ESRCH)
			break;
		if (error != 0)
			return error;

		/* Verifies cursor progression to prevent infinite loops. */
		if (last_descriptor >= 0) {
			if (record.descriptor < last_descriptor ||
			    (record.descriptor == last_descriptor &&
			     record.ordinal <= last_ordinal))
				return EINVAL;
		}
		record.path[sizeof(record.path) - 1U] = '\0';
		last_descriptor = record.descriptor;
		last_ordinal = record.ordinal;

		/* Enforces per-process and total record safety limits. */
		if (lock_count >= PROCFILE_PROCESS_LOCK_MAX) {
			out->limit_exceeded = PROCFILE_LIMIT_PROCESS_FDS;
			return EOVERFLOW;
		}
		lock_count++;

		if (out->count >= PROCFILE_RECORDS_MAX) {
			out->limit_exceeded = PROCFILE_LIMIT_TOTAL_RECORDS;
			return EOVERFLOW;
		}

		/* Grows the output array when full and appends the new lock. */
		if (out->count == out->capacity) {
			error = grow_lock_list(out);
			if (error != 0)
				return error;
		}

		entry = &out->entries[out->count];
		entry->process = *process;
		entry->lock = record;
		out->count++;
	}

	/* Succeeded. */
	return 0;
}
