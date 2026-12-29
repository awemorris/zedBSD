/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for userland/base/common/procfile.c.
 */

#include <sys/ioctl.h>

#include "userland/base/common/procfile.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Synthetic process descriptor table used by the fake source. */
struct fake_process_data {
	struct process_info info;
	int file_error_after;
	int file_error_code;
	int lock_error_after;
	int lock_error_code;
	size_t file_count;
	const struct system_process_file *files;
	size_t lock_count;
	const struct system_process_lock *locks;
};

/* Fake source state backing normal, sparse, error, and limit-testing walks. */
struct fake_source_state {
	size_t process_count;
	const struct fake_process_data *processes;
	int flood_fds_mode;
	int flood_total_mode;
	int32_t flood_process_count;
};

/* Number of failed assertions. */
static unsigned failures;

static void check_true(const char *what, int cond);
static void check_eq_u64(const char *what, uint64_t actual, uint64_t expected);
static void check_eq_i64(const char *what, int64_t actual, int64_t expected);
static int fake_next_process(void *context, int32_t after_pid, struct process_info *out);
static int fake_next_file(void *context, int32_t pid, uint32_t last_slot, int32_t last_index, struct system_process_file *out);
static int fake_next_lock(void *context, int32_t pid, int32_t last_descriptor, uint32_t last_ordinal, struct system_process_lock *out);
static void test_collection_features(void);
static void test_filters(void);
static void test_locks(void);
static void test_limits(void);

/*
 * Runs all procfile host tests and prints PASS or FAIL.
 */
int
main(
	void)
{
	test_collection_features();
	test_filters();
	test_locks();
	test_limits();

	if (failures != 0U) {
		printf("procfile-host-test: FAIL (%u failures)\n", failures);
		return 1;
	}

	printf("procfile-host-test: PASS\n");

	/* Succeeded. */
	return 0;
}

/* Records a failure when cond is zero. */
static void
check_true(
	const char *what,
	int cond)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Records a failure when two unsigned 64-bit numbers differ. */
static void
check_eq_u64(
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	if (actual != expected) {
		fprintf(stderr,
			"FAIL: %s: got %llu, expected %llu\n",
			what,
			(unsigned long long)actual,
			(unsigned long long)expected);
		failures++;
	}
}

/* Records a failure when two signed 64-bit numbers differ. */
static void
check_eq_i64(
	const char *what,
	int64_t actual,
	int64_t expected)
{
	if (actual != expected) {
		fprintf(stderr,
			"FAIL: %s: got %lld, expected %lld\n",
			what,
			(long long)actual,
			(long long)expected);
		failures++;
	}
}

/* Returns the next synthetic process after after_pid. */
static int
fake_next_process(
	void *context,
	int32_t after_pid,
	struct process_info *out)
{
	const struct fake_source_state *state;
	size_t index;

	state = (const struct fake_source_state *)context;

	if (state->flood_fds_mode != 0) {
		if (after_pid < 0) {
			memset(out, 0, sizeof(*out));
			out->version = KERN_SYSTEM_PROCESS_INFO_VERSION;
			out->struct_size = sizeof(*out);
			out->pid = 10;
			out->uid = 1000U;
			snprintf(out->command, sizeof(out->command), "floodfd");
			return 0;
		}
		return ENOENT;
	}

	if (state->flood_total_mode != 0) {
		int32_t next_pid;

		next_pid = after_pid < 0 ? 1 : after_pid + 1;
		if (next_pid <= state->flood_process_count) {
			memset(out, 0, sizeof(*out));
			out->version = KERN_SYSTEM_PROCESS_INFO_VERSION;
			out->struct_size = sizeof(*out);
			out->pid = next_pid;
			out->uid = 1000U;
			snprintf(out->command, sizeof(out->command), "flood");
			return 0;
		}
		return ENOENT;
	}

	for (index = 0U; index < state->process_count; index++) {
		if (state->processes[index].info.pid > after_pid) {
			*out = state->processes[index].info;
			return 0;
		}
	}

	return ENOENT;
}

/* Returns the next synthetic file record for pid after (last_slot, last_index). */
static int
fake_next_file(
	void *context,
	int32_t pid,
	uint32_t last_slot,
	int32_t last_index,
	struct system_process_file *out)
{
	const struct fake_source_state *state;
	const struct fake_process_data *proc;
	size_t index;
	size_t seen;

	state = (const struct fake_source_state *)context;

	if (state->flood_fds_mode != 0) {
		int32_t next_fd;

		if (pid != 10)
			return ESRCH;
		next_fd = last_slot == KERN_SYSTEM_PROCESS_FILE_START ? 0 : last_index + 1;
		if ((unsigned int)next_fd > PROCFILE_PROCESS_FD_MAX)
			return ENOENT;
		memset(out, 0, sizeof(*out));
		out->version = KERN_SYSTEM_PROCESS_FILE_VERSION;
		out->struct_size = sizeof(*out);
		out->pid = pid;
		out->slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
		out->index = next_fd;
		out->kind = KERN_SYSTEM_FILE_KIND_REGULAR;
		out->device = 1ULL;
		out->inode = (uint64_t)(next_fd + 1);
		return 0;
	}

	if (state->flood_total_mode != 0) {
		int32_t next_fd;

		next_fd = last_slot == KERN_SYSTEM_PROCESS_FILE_START ? 0 : last_index + 1;
		if (next_fd >= 1001)
			return ENOENT;
		memset(out, 0, sizeof(*out));
		out->version = KERN_SYSTEM_PROCESS_FILE_VERSION;
		out->struct_size = sizeof(*out);
		out->pid = pid;
		out->slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
		out->index = next_fd;
		out->kind = KERN_SYSTEM_FILE_KIND_REGULAR;
		out->device = 1ULL;
		out->inode = (uint64_t)(next_fd + 1);
		return 0;
	}

	proc = NULL;
	for (index = 0U; index < state->process_count; index++) {
		if (state->processes[index].info.pid == pid) {
			proc = &state->processes[index];
			break;
		}
	}
	if (proc == NULL)
		return ESRCH;

	seen = 0U;
	for (index = 0U; index < proc->file_count; index++) {
		const struct system_process_file *rec;

		rec = &proc->files[index];
		if (last_slot == KERN_SYSTEM_PROCESS_FILE_START ||
		    rec->slot > last_slot ||
		    (rec->slot == last_slot && rec->index > last_index)) {
			if (proc->file_error_code != 0 &&
			    seen >= (size_t)proc->file_error_after &&
			    index == (size_t)proc->file_error_after)
				return proc->file_error_code;
			*out = *rec;
			return 0;
		}
		seen++;
	}

	if (proc->file_error_code != 0 &&
	    proc->file_count == (size_t)proc->file_error_after)
		return proc->file_error_code;

	return ENOENT;
}

/* Returns the next synthetic record lock for pid after (last_descriptor, last_ordinal). */
static int
fake_next_lock(
	void *context,
	int32_t pid,
	int32_t last_descriptor,
	uint32_t last_ordinal,
	struct system_process_lock *out)
{
	const struct fake_source_state *state;
	const struct fake_process_data *proc;
	size_t index;

	state = (const struct fake_source_state *)context;
	proc = NULL;
	for (index = 0U; index < state->process_count; index++) {
		if (state->processes[index].info.pid == pid) {
			proc = &state->processes[index];
			break;
		}
	}
	if (proc == NULL)
		return ESRCH;

	for (index = 0U; index < proc->lock_count; index++) {
		const struct system_process_lock *rec;

		rec = &proc->locks[index];
		if (last_descriptor < 0 ||
		    rec->descriptor > last_descriptor ||
		    (rec->descriptor == last_descriptor &&
		     rec->ordinal > last_ordinal)) {
			if (proc->lock_error_code != 0 &&
			    index == (size_t)proc->lock_error_after)
				return proc->lock_error_code;
			*out = *rec;
			return 0;
		}
	}

	if (proc->lock_error_code != 0 &&
	    proc->lock_count == (size_t)proc->lock_error_after)
		return proc->lock_error_code;

	return ENOENT;
}

/* Exercises ESRCH, EACCES, sparse FDs, duplicate mappings, and pipe peers. */
static void
test_collection_features(
	void)
{
	struct system_process_file p10_files[8];
	struct system_process_file p20_files[2];
	struct system_process_file p40_files[3];
	struct fake_process_data procs[4];
	struct fake_source_state state;
	struct procfile_source source;
	struct procfile_file_list list;
	size_t peers[4];
	size_t peer_count;
	int error;

	memset(p10_files, 0, sizeof(p10_files));
	memset(p20_files, 0, sizeof(p20_files));
	memset(p40_files, 0, sizeof(p40_files));
	memset(procs, 0, sizeof(procs));

	/* pid 10: CWD, fd 0, fd 17 (hole), pipe inode 999, 3 duplicate mappings + 1 distinct. */
	p10_files[0].slot = KERN_SYSTEM_PROCESS_FILE_CWD;
	p10_files[0].kind = KERN_SYSTEM_FILE_KIND_DIRECTORY;
	p10_files[0].device = 10ULL;
	p10_files[0].inode = 2ULL;
	snprintf(p10_files[0].path, sizeof(p10_files[0].path), "/work");

	p10_files[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	p10_files[1].index = 0;
	p10_files[1].kind = KERN_SYSTEM_FILE_KIND_CHARACTER;
	p10_files[1].open_flags = PROCFILE_O_RDWR;

	p10_files[2].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	p10_files[2].index = 17;
	p10_files[2].kind = KERN_SYSTEM_FILE_KIND_PIPE;
	p10_files[2].inode = 999ULL;

	/* Duplicate mappings for (10, 500): PROT_READ, then PROT_READ|PROT_EXEC, then PROT_WRITE. */
	p10_files[3].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	p10_files[3].index = 0;
	p10_files[3].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p10_files[3].device = 10ULL;
	p10_files[3].inode = 500ULL;
	p10_files[3].map_start = 0x1000ULL;
	p10_files[3].map_end = 0x2000ULL;
	p10_files[3].map_prot = PROCFILE_PROT_READ;
	snprintf(p10_files[3].path, sizeof(p10_files[3].path), "/bin/app");

	p10_files[4].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	p10_files[4].index = 1;
	p10_files[4].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p10_files[4].device = 10ULL;
	p10_files[4].inode = 500ULL;
	p10_files[4].map_start = 0x2000ULL;
	p10_files[4].map_end = 0x5000ULL;
	p10_files[4].map_prot = PROCFILE_PROT_READ | PROCFILE_PROT_EXEC;

	p10_files[5].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	p10_files[5].index = 2;
	p10_files[5].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p10_files[5].device = 10ULL;
	p10_files[5].inode = 500ULL;
	p10_files[5].map_start = 0x5000ULL;
	p10_files[5].map_end = 0x6000ULL;
	p10_files[5].map_prot = PROCFILE_PROT_READ | PROCFILE_PROT_WRITE;

	/* Distinct mapping (10, 501) without PROT_EXEC. */
	p10_files[6].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	p10_files[6].index = 3;
	p10_files[6].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p10_files[6].device = 10ULL;
	p10_files[6].inode = 501ULL;
	p10_files[6].map_start = 0x7000ULL;
	p10_files[6].map_end = 0x8000ULL;
	p10_files[6].map_prot = PROCFILE_PROT_READ;
	snprintf(p10_files[6].path, sizeof(p10_files[6].path), "/lib/data");

	/* pid 20: vanishes mid-walk with ESRCH after entry 0. */
	p20_files[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	p20_files[0].index = 3;
	p20_files[0].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p20_files[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	p20_files[1].index = 4;
	p20_files[1].kind = KERN_SYSTEM_FILE_KIND_REGULAR;

	/* pid 40: same (10, 500) mapping (must NOT merge across processes) + pipe peer 999 + non-pipe 999. */
	p40_files[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	p40_files[0].index = 5;
	p40_files[0].kind = KERN_SYSTEM_FILE_KIND_PIPE;
	p40_files[0].inode = 999ULL;

	p40_files[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	p40_files[1].index = 8;
	p40_files[1].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p40_files[1].device = 10ULL;
	p40_files[1].inode = 999ULL;

	p40_files[2].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	p40_files[2].index = 0;
	p40_files[2].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	p40_files[2].device = 10ULL;
	p40_files[2].inode = 500ULL;
	p40_files[2].map_start = 0x1000ULL;
	p40_files[2].map_end = 0x2000ULL;
	p40_files[2].map_prot = PROCFILE_PROT_READ;

	procs[0].info.pid = 10;
	procs[0].info.uid = 1000U;
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "worker");
	procs[0].file_count = 7U;
	procs[0].files = p10_files;

	procs[1].info.pid = 20;
	procs[1].info.uid = 1000U;
	snprintf(procs[1].info.command, sizeof(procs[1].info.command), "dying");
	procs[1].file_count = 2U;
	procs[1].files = p20_files;
	procs[1].file_error_after = 1;
	procs[1].file_error_code = ESRCH;

	procs[2].info.pid = 30;
	procs[2].info.uid = 0U;
	snprintf(procs[2].info.command, sizeof(procs[2].info.command), "secret");
	procs[2].file_error_after = 0;
	procs[2].file_error_code = EACCES;

	procs[3].info.pid = 40;
	procs[3].info.uid = 1000U;
	snprintf(procs[3].info.command, sizeof(procs[3].info.command), "peer");
	procs[3].file_count = 3U;
	procs[3].files = p40_files;

	memset(&state, 0, sizeof(state));
	state.process_count = 4U;
	state.processes = procs;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	error = procfile_collect_files(&source, NULL, &list);
	check_eq_u64("collect_files status", (uint64_t)error, 0ULL);
	check_eq_u64("unreadable EACCES count", (uint64_t)list.unreadable_processes, 1ULL);
	/* pid 10 (5 entries after collapsing 3->1) + pid 20 (1 before ESRCH) + pid 40 (3 entries) = 9 */
	check_eq_u64("collected entry count", (uint64_t)list.count, 9ULL);

	/* Verify collapsed mapping at index 3 of pid 10. */
	check_eq_i64("collapsed mapping pid", list.entries[3].process.pid, 10);
	check_eq_u64("collapsed mapping prot has EXEC",
		     (uint64_t)(list.entries[3].file.map_prot & PROCFILE_PROT_EXEC),
		     (uint64_t)PROCFILE_PROT_EXEC);
	check_eq_u64("collapsed mapping prot has WRITE",
		     (uint64_t)(list.entries[3].file.map_prot & PROCFILE_PROT_WRITE),
		     (uint64_t)PROCFILE_PROT_WRITE);
	check_eq_u64("collapsed mapping length", list.entries[3].map_length, 0x5000ULL);
	check_eq_u64("collapsed mapping start", list.entries[3].file.map_start, 0x1000ULL);
	check_eq_u64("collapsed mapping end", list.entries[3].file.map_end, 0x6000ULL);

	/* Verify distinct mapping at index 4 has no EXEC. */
	check_eq_u64("mem mapping no EXEC",
		     (uint64_t)(list.entries[4].file.map_prot & PROCFILE_PROT_EXEC),
		     0ULL);

	/* Verify sparse fd 17 preserved at index 2. */
	check_eq_i64("sparse fd 17 index", list.entries[2].file.index, 17);

	/* Verify pipe peer matching between index 2 (pid 10 fd 17) and index 6 (pid 40 fd 5). */
	peer_count = procfile_find_pipe_peers(&list, 2U, peers, 4U);
	check_eq_u64("pipe peer count", (uint64_t)peer_count, 1ULL);
	check_eq_u64("pipe peer index", (uint64_t)peers[0], 6ULL);

	/* Non-pipe regular file sharing inode 999 (index 7) has 0 pipe peers. */
	peer_count = procfile_find_pipe_peers(&list, 7U, peers, 4U);
	check_eq_u64("non-pipe peer count", (uint64_t)peer_count, 0ULL);

	procfile_file_list_free(&list);
}

/* Exercises PID, UID, and command prefix filters in OR and AND modes. */
static void
test_filters(
	void)
{
	struct process_info p;
	struct procfile_filter filter;
	int32_t pids[2];
	uint32_t uids[1];
	const char *commands[1];

	pids[0] = 10;
	pids[1] = 20;
	uids[0] = 1000U;
	commands[0] = "sh";

	memset(&p, 0, sizeof(p));
	p.pid = 10;
	p.uid = 2000U;
	snprintf(p.command, sizeof(p.command), "shell");

	memset(&filter, 0, sizeof(filter));
	filter.pids = pids;
	filter.pid_count = 2U;
	filter.uids = uids;
	filter.uid_count = 1U;
	filter.commands = commands;
	filter.command_count = 1U;
	filter.match_all = 0;

	check_true("OR filter matches pid=10", procfile_filter_matches_process(&filter, &p) == 1);

	filter.match_all = 1;
	check_true("AND filter rejects uid mismatch", procfile_filter_matches_process(&filter, &p) == 0);

	p.uid = 1000U;
	check_true("AND filter matches pid+uid+prefix", procfile_filter_matches_process(&filter, &p) == 1);

	snprintf(p.command, sizeof(p.command), "cat");
	check_true("AND filter rejects command mismatch", procfile_filter_matches_process(&filter, &p) == 0);
}

/* Exercises procfile_collect_locks with EACCES and ESRCH. */
static void
test_locks(
	void)
{
	struct system_process_lock locks[2];
	struct fake_process_data procs[3];
	struct fake_source_state state;
	struct procfile_source source;
	struct procfile_lock_list list;
	int error;

	memset(locks, 0, sizeof(locks));
	memset(procs, 0, sizeof(procs));

	locks[0].descriptor = 3;
	locks[0].ordinal = 0U;
	locks[0].kind = KERN_SYSTEM_LOCK_POSIX;
	locks[0].type = KERN_SYSTEM_LOCK_WRITE;
	locks[0].inode = 42ULL;

	locks[1].descriptor = 7;
	locks[1].ordinal = 0U;
	locks[1].kind = KERN_SYSTEM_LOCK_OFD;
	locks[1].type = KERN_SYSTEM_LOCK_READ;
	locks[1].inode = 43ULL;

	procs[0].info.pid = 5;
	procs[0].lock_count = 1U;
	procs[0].locks = &locks[0];

	procs[1].info.pid = 6;
	procs[1].lock_error_after = 0;
	procs[1].lock_error_code = EACCES;

	procs[2].info.pid = 7;
	procs[2].lock_count = 1U;
	procs[2].locks = &locks[1];

	memset(&state, 0, sizeof(state));
	state.process_count = 3U;
	state.processes = procs;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	error = procfile_collect_locks(&source, NULL, &list);
	check_eq_u64("collect_locks status", (uint64_t)error, 0ULL);
	check_eq_u64("collect_locks unreadable", (uint64_t)list.unreadable_processes, 1ULL);
	check_eq_u64("collect_locks count", (uint64_t)list.count, 2ULL);
	check_eq_u64("lock 0 inode", list.entries[0].lock.inode, 42ULL);
	check_eq_u64("lock 1 inode", list.entries[1].lock.inode, 43ULL);

	procfile_lock_list_free(&list);
}

/* Verifies the 65,536 per-process FD bound and 1,000,000 total record bound. */
static void
test_limits(
	void)
{
	struct fake_source_state state;
	struct procfile_source source;
	struct procfile_file_list list;
	int error;

	memset(&state, 0, sizeof(state));
	state.flood_fds_mode = 1;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	error = procfile_collect_files(&source, NULL, &list);
	check_eq_u64("per-process fd limit error", (uint64_t)error, (uint64_t)EOVERFLOW);
	check_eq_i64("per-process fd limit reason", (int64_t)list.limit_exceeded, (int64_t)PROCFILE_LIMIT_PROCESS_FDS);
	check_true("failed collection leaves entries NULL", list.entries == NULL);
	procfile_file_list_free(&list);

	memset(&state, 0, sizeof(state));
	state.flood_total_mode = 1;
	state.flood_process_count = 1001;

	error = procfile_collect_files(&source, NULL, &list);
	check_eq_u64("total record limit error", (uint64_t)error, (uint64_t)EOVERFLOW);
	check_eq_i64("total record limit reason", (int64_t)list.limit_exceeded, (int64_t)PROCFILE_LIMIT_TOTAL_RECORDS);
	check_true("failed total collection leaves entries NULL", list.entries == NULL);
	procfile_file_list_free(&list);
}
