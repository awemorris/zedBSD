/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Power-loss and crash-recovery host test suite for userland/desktop/libonline/db.[ch].
 *
 * Models a disk where only file bytes flushed via fsync(file) and directory
 * entries flushed via fsync(dir) survive power loss.  Scenarios are invoked by
 * name from tests/online-db-crash-host-test.sh:
 *   p1_create        - kill and power loss at every step of initial creation
 *   p1_commit        - kill and power loss around pwrite and fsync of a commit
 *   p1_compact       - kill and power loss at every compaction stage, pwrite and fsync
 *   p2_repair_kill   - kill and power loss across damaged open and repair
 *   p2_repair_faults - ENOSPC and EIO across .damaged creation, backup and repair
 *   p2_damage_done   - kill, EIO and power loss during ol_db_damage_done
 */

#include "userland/desktop/libonline/db.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Capacity limits of the shared power-loss disk image. */
#define CRASH_FILES_MAX		2048U
#define CRASH_ENTRIES_MAX	128U
#define CRASH_HEAP_BYTES	(256U * 1024U * 1024U)
#define CRASH_SNAP_KEYS_MAX	128U

/*
 * One durable file image indexed by inode number in the power-loss model.
 */
struct crash_file_img {
	ino_t ino;
	size_t len;
	size_t off;
};

/*
 * One durable directory entry recorded when the parent directory is fsynced.
 */
struct crash_dir_entry {
	char name[256];
	ino_t ino;
};

/*
 * Shared power-loss model and fault-injection controls mapped across fork().
 */
struct crash_disk {
	dev_t target_dev;
	ino_t target_ino;
	int pwrite_calls;
	int fsync_calls;
	int dir_fsync_calls;
	int kill_pwrite_after;
	int kill_fsync_before;
	int kill_fsync_after;
	int kill_compact_stage;
	int kill_open_dmg_before;
	int kill_open_dmg_after;
	int fail_pwrite_at;
	int fail_pwrite_errno;
	int fail_fsync_at;
	int fail_fsync_errno;
	int fail_dir_fsync_at;
	int fail_dir_fsync_errno;
	int fail_open_dmg_errno;
	size_t file_count;
	struct crash_file_img files[CRASH_FILES_MAX];
	size_t entry_count;
	struct crash_dir_entry entries[CRASH_ENTRIES_MAX];
	size_t heap_used;
	unsigned char heap[CRASH_HEAP_BYTES];
};

/*
 * Snapshot of visible key-value pairs captured after a clean or restarted open.
 */
struct kv_snapshot {
	char keys[CRASH_SNAP_KEYS_MAX][64];
	unsigned char *vals[CRASH_SNAP_KEYS_MAX];
	size_t lens[CRASH_SNAP_KEYS_MAX];
	size_t count;
	uint64_t serial;
};

/*
 * Shared power-loss disk image mapped anonymously so child processes update it.
 *
 * Initialized once in main() before any scenario runs.
 */
static struct crash_disk *g_disk;

static int path_ends_with(const char *path, const char *suffix);
static void disk_reset_controls(void);
static void disk_reset_all(const char *dir_path);
static void disk_snap_file(int fd);
static void disk_snap_dir(int fd);
static int disk_sync_existing_dir(const char *dir_path);
static int disk_materialize(const char *dst_dir);
static int db_put_one(struct ol_db *db, const char *key, const void *val, size_t len);
static int read_all_bytes(const char *path, unsigned char **buf_out, size_t *len_out);
static int write_all_bytes(const char *path, const unsigned char *buf, size_t len);
static int copy_file_raw(const char *src, const char *dst);
static int count_bad_files(const char *dir_path, const char *base_name);
static void snapshot_free(struct kv_snapshot *snap);
static int snapshot_capture(struct ol_db *db, struct kv_snapshot *snap);
static int snapshot_add_or_replace(struct kv_snapshot *snap, const char *key, const void *val, size_t len);
static int snapshot_verify(struct ol_db *db, const struct kv_snapshot *snap, const char *label);
static int verify_restart_and_power_loss(const char *live_dir, const char *crash_dir, const char *tag, int extra_commits, const struct kv_snapshot *min_snap);
static int build_precompact_db(const char *path);
static int build_damaged_3frame_db(const char *path, size_t *corrupt_off_out);
static int scenario_p1_create(const char *dir);
static int scenario_p1_commit(const char *dir);
static int scenario_p1_compact(const char *dir);
static int verify_damaged_lifecycle(const char *work_dir, const char *crash_dir, const char *tag, int expect_two_q);
static int scenario_p2_repair_kill(const char *dir);
static int scenario_p2_repair_faults(const char *dir);
static int scenario_p2_damage_done(const char *dir);

/*
 * Fault-injecting open replacement for ".damaged" marker creation tests.
 */
int
ol_db_test_open(
	const char *path,
	int flags,
	mode_t mode)
{
	int is_dmg;
	int fd;

	/* Applies marker-specific kills and ENOSPC injection only to ".damaged". */
	is_dmg = path_ends_with(path, ".damaged");
	if (g_disk != NULL && is_dmg != 0) {
		if (g_disk->kill_open_dmg_before != 0)
			(void)kill(getpid(), SIGKILL);
		if (g_disk->fail_open_dmg_errno != 0) {
			errno = g_disk->fail_open_dmg_errno;
			return -1;
		}
	}

	/* Opens the requested path with the real syscall. */
	fd = open(path, flags, mode);
	if (fd >= 0 && g_disk != NULL && is_dmg != 0 && g_disk->kill_open_dmg_after != 0)
		(void)kill(getpid(), SIGKILL);

	/* Reports the opened descriptor or -1 on error. */
	return fd;
}

/*
 * Fault-injecting and kill-injecting replacement for pwrite.
 */
ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	ssize_t written;

	/* Counts calls and injects configured write failures before writing. */
	if (g_disk != NULL) {
		g_disk->pwrite_calls++;
		if (g_disk->fail_pwrite_at > 0 && g_disk->pwrite_calls == g_disk->fail_pwrite_at) {
			errno = g_disk->fail_pwrite_errno;
			return -1;
		}
	}

	/* Performs the write to page cache. */
	written = pwrite(fd, buf, count, offset);

	/* Kills immediately after pwrite when configured to simulate crash before fsync. */
	if (g_disk != NULL &&
	    g_disk->kill_pwrite_after > 0 &&
	    g_disk->pwrite_calls == g_disk->kill_pwrite_after)
		(void)kill(getpid(), SIGKILL);

	/* Reports bytes written or -1 on error. */
	return written;
}

/*
 * Power-loss modeling and fault-injecting replacement for fsync.
 *
 * Snapshots file contents or directory entries into the shared disk image so
 * later crash_materialize() reproduces exactly what reached durable storage.
 */
int
ol_db_test_fsync(
	int fd)
{
	struct stat st;
	int stat_res;
	int is_dir;

	/* Passes through if the disk model is not active. */
	if (g_disk == NULL)
		return 0;

	/* Increments call count and fires pre-fsync kill or failure hooks. */
	g_disk->fsync_calls++;
	if (g_disk->kill_fsync_before > 0 && g_disk->fsync_calls == g_disk->kill_fsync_before)
		(void)kill(getpid(), SIGKILL);
	if (g_disk->fail_fsync_at > 0 && g_disk->fsync_calls == g_disk->fail_fsync_at) {
		errno = g_disk->fail_fsync_errno;
		return -1;
	}

	/* Distinguishes directory fsyncs from regular file fsyncs. */
	stat_res = fstat(fd, &st);
	if (stat_res != 0)
		return -1;
	is_dir = 0;
	if (S_ISDIR(st.st_mode))
		is_dir = 1;

	/* Applies directory-specific fault injection and captures the durable state. */
	if (is_dir != 0) {
		g_disk->dir_fsync_calls++;
		if (g_disk->fail_dir_fsync_at > 0 &&
		    g_disk->dir_fsync_calls == g_disk->fail_dir_fsync_at) {
			errno = g_disk->fail_dir_fsync_errno;
			return -1;
		}
		if (st.st_dev == g_disk->target_dev && st.st_ino == g_disk->target_ino)
			disk_snap_dir(fd);
	} else {
		disk_snap_file(fd);
	}

	/* Fires post-fsync kill hook after the durable snapshot is recorded. */
	if (g_disk->kill_fsync_after > 0 && g_disk->fsync_calls == g_disk->kill_fsync_after)
		(void)kill(getpid(), SIGKILL);

	/* Succeeded: durable snapshot updated. */
	return 0;
}

/*
 * Passthrough replacement for ftruncate in the crash-test build.
 */
int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	int res;

	/* Adjusts the page-cache length; only becomes durable on fsync. */
	res = ftruncate(fd, length);
	return res;
}

/*
 * Passthrough replacement for rename in the crash-test build.
 */
int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	int res;

	/* Moves the directory entry; only becomes durable on directory fsync. */
	res = rename(old_path, new_path);
	return res;
}

/*
 * Kills the child process when compaction reaches the targeted stage.
 */
void
ol_db_test_compact_stage(
	int stage)
{
	if (g_disk != NULL &&
	    g_disk->kill_compact_stage > 0 &&
	    stage == g_disk->kill_compact_stage)
		(void)kill(getpid(), SIGKILL);
}

/*
 * Maps the shared power-loss disk image and dispatches one crash scenario.
 */
int
main(
	int argc,
	char **argv)
{
	const char *name;
	const char *dir;
	void *mapped;
	int cmp;
	int result;

	/* Requires scenario name and working directory arguments. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s <scenario> <dir>\n", argv[0]);
		return 2;
	}
	name = argv[1];
	dir = argv[2];

	/* Maps the shared power-loss disk image across fork(). */
	mapped = mmap(NULL,
		      sizeof(*g_disk),
		      PROT_READ | PROT_WRITE,
		      MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE,
		      -1,
		      0);
	if (mapped == MAP_FAILED) {
		fprintf(stderr, "crash: mmap failed errno=%d\n", errno);
		return 1;
	}
	g_disk = mapped;

	/* Dispatches the named crash scenario. */
	result = 2;
	cmp = strcmp(name, "p1_create");
	if (cmp == 0)
		result = scenario_p1_create(dir);
	cmp = strcmp(name, "p1_commit");
	if (cmp == 0)
		result = scenario_p1_commit(dir);
	cmp = strcmp(name, "p1_compact");
	if (cmp == 0)
		result = scenario_p1_compact(dir);
	cmp = strcmp(name, "p2_repair_kill");
	if (cmp == 0)
		result = scenario_p2_repair_kill(dir);
	cmp = strcmp(name, "p2_repair_faults");
	if (cmp == 0)
		result = scenario_p2_repair_faults(dir);
	cmp = strcmp(name, "p2_damage_done");
	if (cmp == 0)
		result = scenario_p2_damage_done(dir);

	(void)munmap(g_disk, sizeof(*g_disk));
	g_disk = NULL;

	/* Reports scenario pass or failure. */
	if (result != 0)
		return result;

	/* Succeeded: all crash cases in this scenario passed. */
	return 0;
}

/* Tells whether path ends with suffix. */
static int
path_ends_with(
	const char *path,
	const char *suffix)
{
	size_t plen;
	size_t slen;
	int cmp;

	/* Checks lengths before comparing the trailing bytes. */
	plen = strlen(path);
	slen = strlen(suffix);
	if (plen < slen)
		return 0;
	cmp = memcmp(path + (plen - slen), suffix, slen);
	if (cmp == 0)
		return 1;

	/* Suffix did not match. */
	return 0;
}

/* Clears all kill and fault-injection triggers without clearing durable snapshots. */
static void
disk_reset_controls(void)
{
	g_disk->pwrite_calls = 0;
	g_disk->fsync_calls = 0;
	g_disk->dir_fsync_calls = 0;
	g_disk->kill_pwrite_after = 0;
	g_disk->kill_fsync_before = 0;
	g_disk->kill_fsync_after = 0;
	g_disk->kill_compact_stage = 0;
	g_disk->kill_open_dmg_before = 0;
	g_disk->kill_open_dmg_after = 0;
	g_disk->fail_pwrite_at = 0;
	g_disk->fail_pwrite_errno = 0;
	g_disk->fail_fsync_at = 0;
	g_disk->fail_fsync_errno = 0;
	g_disk->fail_dir_fsync_at = 0;
	g_disk->fail_dir_fsync_errno = 0;
	g_disk->fail_open_dmg_errno = 0;
}

/* Resets the entire power-loss disk model and binds it to dir_path. */
static void
disk_reset_all(
	const char *dir_path)
{
	struct stat st;

	/* Clears metadata and heap cursor without faulting the large backing buffer. */
	memset(g_disk, 0, offsetof(struct crash_disk, heap));
	if (stat(dir_path, &st) == 0) {
		g_disk->target_dev = st.st_dev;
		g_disk->target_ino = st.st_ino;
	}
}

/* Snapshots the full byte contents of fd into the shared durable file table. */
static void
disk_snap_file(
	int fd)
{
	struct stat st;
	char proc_path[64];
	size_t off;
	size_t len;
	size_t done;
	size_t idx;
	ssize_t got;
	int rfd;

	/* Queries inode number and current byte length. */
	if (fstat(fd, &st) != 0)
		abort();
	len = (size_t)st.st_size;
	if (len > CRASH_HEAP_BYTES - g_disk->heap_used)
		abort();
	off = g_disk->heap_used;

	/* Reopens via /proc/self/fd so O_WRONLY descriptors can still be read. */
	if (len > 0U) {
		(void)snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
		rfd = open(proc_path, O_RDONLY | O_CLOEXEC);
		if (rfd < 0)
			abort();
		done = 0U;
		while (done < len) {
			got = pread(rfd, g_disk->heap + off + done, len - done, (off_t)done);
			if (got <= 0)
				abort();
			done += (size_t)got;
		}
		(void)close(rfd);
		g_disk->heap_used += len;
	}

	/* Updates the existing inode slot or appends a new slot. */
	for (idx = 0U; idx < g_disk->file_count; idx++) {
		if (g_disk->files[idx].ino == st.st_ino)
			break;
	}
	if (idx == g_disk->file_count) {
		if (g_disk->file_count >= CRASH_FILES_MAX)
			abort();
		g_disk->file_count++;
	}
	g_disk->files[idx].ino = st.st_ino;
	g_disk->files[idx].len = len;
	g_disk->files[idx].off = off;
}

/* Snapshots all non-dot directory entries from an open directory descriptor. */
static void
disk_snap_dir(
	int fd)
{
	DIR *dir;
	struct dirent *ent;
	int dup_fd;
	int is_dot;
	int is_dotdot;

	/* Duplicates the descriptor so closedir does not close the caller's fd. */
	dup_fd = dup(fd);
	if (dup_fd < 0)
		abort();
	dir = fdopendir(dup_fd);
	if (dir == NULL) {
		(void)close(dup_fd);
		abort();
	}
	rewinddir(dir);

	/* Records every visible filename and its target inode number. */
	g_disk->entry_count = 0U;
	for (;;) {
		ent = readdir(dir);
		if (ent == NULL)
			break;
		is_dot = strcmp(ent->d_name, ".");
		is_dotdot = strcmp(ent->d_name, "..");
		if (is_dot == 0 || is_dotdot == 0)
			continue;
		if (g_disk->entry_count >= CRASH_ENTRIES_MAX)
			abort();
		(void)snprintf(g_disk->entries[g_disk->entry_count].name,
			       sizeof(g_disk->entries[g_disk->entry_count].name),
			       "%s",
			       ent->d_name);
		g_disk->entries[g_disk->entry_count].ino = ent->d_ino;
		g_disk->entry_count++;
	}
	(void)closedir(dir);
}

/* Marks all current files and entries in dir_path as durable baseline state. */
static int
disk_sync_existing_dir(
	const char *dir_path)
{
	DIR *dir;
	struct dirent *ent;
	char full[1024];
	int dfd;
	int ffd;
	int is_dot;
	int is_dotdot;

	/* Resets the model and binds it to dir_path. */
	disk_reset_all(dir_path);

	/* Snapshots every regular file currently inside dir_path. */
	dir = opendir(dir_path);
	if (dir == NULL)
		return errno;
	for (;;) {
		ent = readdir(dir);
		if (ent == NULL)
			break;
		is_dot = strcmp(ent->d_name, ".");
		is_dotdot = strcmp(ent->d_name, "..");
		if (is_dot == 0 || is_dotdot == 0)
			continue;
		(void)snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
		ffd = open(full, O_RDONLY | O_CLOEXEC);
		if (ffd >= 0) {
			disk_snap_file(ffd);
			(void)close(ffd);
		}
	}
	(void)closedir(dir);

	/* Snapshots the directory entries themselves. */
	dfd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return errno;
	disk_snap_dir(dfd);
	(void)close(dfd);

	/* Succeeded: baseline directory state is recorded as durable. */
	return 0;
}

/* Materializes a fresh directory containing only durable entries and file data. */
static int
disk_materialize(
	const char *dst_dir)
{
	char path[1024];
	size_t i;
	size_t j;
	size_t done;
	ssize_t put;
	int fd;

	/* Creates the post-power-loss recovery directory. */
	if (mkdir(dst_dir, 0700) != 0 && errno != EEXIST)
		return errno;

	/* Recreates every durable directory entry using only its fsynced inode data. */
	for (i = 0U; i < g_disk->entry_count; i++) {
		(void)snprintf(path, sizeof(path), "%s/%s", dst_dir, g_disk->entries[i].name);
		fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd < 0)
			return errno;
		for (j = 0U; j < g_disk->file_count; j++) {
			if (g_disk->files[j].ino == g_disk->entries[i].ino) {
				done = 0U;
				while (done < g_disk->files[j].len) {
					put = write(fd,
						    g_disk->heap + g_disk->files[j].off + done,
						    g_disk->files[j].len - done);
					if (put <= 0) {
						(void)close(fd);
						return EIO;
					}
					done += (size_t)put;
				}
				break;
			}
		}
		(void)close(fd);
	}

	/* Succeeded: dst_dir reflects only durable post-power-loss bytes. */
	return 0;
}

/* Commits a single key/value put to db. */
static int
db_put_one(
	struct ol_db *db,
	const char *key,
	const void *val,
	size_t len)
{
	struct ol_batch *batch;
	int error;

	/* Builds and commits a one-item batch. */
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_put(batch, key, val, len);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);

	/* Reports commit failure. */
	if (error != 0)
		return error;

	/* Succeeded: key/value committed. */
	return 0;
}

/* Reads an entire file into a malloc'd buffer. */
static int
read_all_bytes(
	const char *path,
	unsigned char **buf_out,
	size_t *len_out)
{
	struct stat st;
	unsigned char *buf;
	size_t total;
	size_t done;
	ssize_t got;
	int fd;

	/* Opens and stats the file. */
	*buf_out = NULL;
	*len_out = 0U;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0) {
		(void)close(fd);
		return errno;
	}
	total = (size_t)st.st_size;
	buf = malloc(total > 0U ? total : 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}

	/* Loops until every byte is read. */
	done = 0U;
	while (done < total) {
		got = read(fd, buf + done, total - done);
		if (got <= 0) {
			free(buf);
			(void)close(fd);
			return EIO;
		}
		done += (size_t)got;
	}
	(void)close(fd);
	*buf_out = buf;
	*len_out = total;

	/* Succeeded: caller owns *buf_out. */
	return 0;
}

/* Writes a complete buffer to path, replacing existing contents. */
static int
write_all_bytes(
	const char *path,
	const unsigned char *buf,
	size_t len)
{
	size_t done;
	ssize_t put;
	int fd;

	/* Creates or truncates the destination file. */
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;

	/* Writes every byte. */
	done = 0U;
	while (done < len) {
		put = write(fd, buf + done, len - done);
		if (put <= 0) {
			(void)close(fd);
			return EIO;
		}
		done += (size_t)put;
	}
	(void)close(fd);

	/* Succeeded: file written. */
	return 0;
}

/* Copies one file byte-for-byte to another path. */
static int
copy_file_raw(
	const char *src,
	const char *dst)
{
	unsigned char *buf;
	size_t len;
	int error;

	/* Reads src and writes dst. */
	error = read_all_bytes(src, &buf, &len);
	if (error != 0)
		return error;
	error = write_all_bytes(dst, buf, len);
	free(buf);
	if (error != 0)
		return error;

	/* Succeeded: file copied. */
	return 0;
}

/* Counts "<base_name>.bad-*" files present in dir_path. */
static int
count_bad_files(
	const char *dir_path,
	const char *base_name)
{
	DIR *dir;
	struct dirent *ent;
	char prefix[256];
	size_t plen;
	int count;

	/* Enumerates matching backup names in dir_path. */
	(void)snprintf(prefix, sizeof(prefix), "%s.bad-", base_name);
	plen = strlen(prefix);
	dir = opendir(dir_path);
	if (dir == NULL)
		return -1;
	count = 0;
	for (;;) {
		ent = readdir(dir);
		if (ent == NULL)
			break;
		if (strncmp(ent->d_name, prefix, plen) == 0)
			count++;
	}
	(void)closedir(dir);

	/* Returns total backup count. */
	return count;
}

/* Releases every value buffer owned by a kv_snapshot. */
static void
snapshot_free(
	struct kv_snapshot *snap)
{
	size_t i;

	/* Frees each stored value copy and resets count. */
	for (i = 0U; i < snap->count; i++) {
		free(snap->vals[i]);
		snap->vals[i] = NULL;
	}
	snap->count = 0U;
	snap->serial = 0U;
}

/* Captures every key and value currently visible in db into snap. */
static int
snapshot_capture(
	struct ol_db *db,
	struct kv_snapshot *snap)
{
	char key[64];
	const char *after;
	void *val;
	size_t vlen;
	int error;

	/* Iterates all keys in sorted order and reads their values. */
	memset(snap, 0, sizeof(*snap));
	snap->serial = ol_db_serial(db);
	after = NULL;
	for (;;) {
		error = ol_db_next(db, NULL, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0) {
			snapshot_free(snap);
			return error;
		}
		if (snap->count >= CRASH_SNAP_KEYS_MAX) {
			snapshot_free(snap);
			return ENOSPC;
		}
		val = NULL;
		vlen = 0U;
		error = ol_db_get(db, key, &val, &vlen);
		if (error != 0) {
			snapshot_free(snap);
			return error;
		}
		(void)snprintf(snap->keys[snap->count], sizeof(snap->keys[snap->count]), "%s", key);
		snap->vals[snap->count] = val;
		snap->lens[snap->count] = vlen;
		snap->count++;
		after = snap->keys[snap->count - 1U];
	}

	/* Succeeded: snap mirrors the database. */
	return 0;
}

/* Inserts or updates one key/value entry inside snap. */
static int
snapshot_add_or_replace(
	struct kv_snapshot *snap,
	const char *key,
	const void *val,
	size_t len)
{
	unsigned char *copy;
	size_t i;
	int cmp;

	/* Copies the value bytes first so failure leaves snap unchanged. */
	copy = malloc(len + 1U);
	if (copy == NULL)
		return ENOMEM;
	if (len > 0U)
		memcpy(copy, val, len);
	copy[len] = '\0';

	/* Updates an existing key if present. */
	for (i = 0U; i < snap->count; i++) {
		cmp = strcmp(snap->keys[i], key);
		if (cmp == 0) {
			free(snap->vals[i]);
			snap->vals[i] = copy;
			snap->lens[i] = len;
			return 0;
		}
	}

	/* Appends a new key entry. */
	if (snap->count >= CRASH_SNAP_KEYS_MAX) {
		free(copy);
		return ENOSPC;
	}
	(void)snprintf(snap->keys[snap->count], sizeof(snap->keys[snap->count]), "%s", key);
	snap->vals[snap->count] = copy;
	snap->lens[snap->count] = len;
	snap->count++;

	/* Succeeded: key recorded in snapshot. */
	return 0;
}

/* Verifies that db contains every key and exact value recorded in snap. */
static int
snapshot_verify(
	struct ol_db *db,
	const struct kv_snapshot *snap,
	const char *label)
{
	void *got;
	size_t got_len;
	size_t i;
	int cmp;
	int error;

	/* Checks total count and every individual key/value pair. */
	if (ol_db_count(db, NULL) != snap->count) {
		fprintf(stderr, "crash [%s]: count=%zu expected=%zu\n",
			label, ol_db_count(db, NULL), snap->count);
		return 1;
	}
	for (i = 0U; i < snap->count; i++) {
		got = NULL;
		got_len = 0U;
		error = ol_db_get(db, snap->keys[i], &got, &got_len);
		if (error != 0) {
			fprintf(stderr, "crash [%s]: missing key %s err=%d\n", label, snap->keys[i], error);
			return 1;
		}
		if (got_len != snap->lens[i]) {
			fprintf(stderr, "crash [%s]: len mismatch on %s\n", label, snap->keys[i]);
			free(got);
			return 1;
		}
		if (got_len > 0U) {
			cmp = memcmp(got, snap->vals[i], got_len);
			if (cmp != 0) {
				fprintf(stderr, "crash [%s]: value mismatch on %s\n", label, snap->keys[i]);
				free(got);
				return 1;
			}
		}
		free(got);
	}

	/* Succeeded: database matches snapshot exactly. */
	return 0;
}

/*
 * Reopens live_dir after a child kill, records what became visible, optionally
 * commits extra_commits keys, simulates power loss into crash_dir, and verifies
 * every visible and acknowledged key survived cleanly.
 */
static int
verify_restart_and_power_loss(
	const char *live_dir,
	const char *crash_dir,
	const char *tag,
	int extra_commits,
	const struct kv_snapshot *min_snap)
{
	char live_path[1024];
	char crash_path[1024];
	char key[32];
	char val[32];
	struct kv_snapshot seen;
	struct ol_db *db;
	void *got;
	size_t got_len;
	size_t i;
	unsigned damaged;
	int c;
	int error;

	/* Reopens the live database cleanly after the child died. */
	disk_reset_controls();
	(void)snprintf(live_path, sizeof(live_path), "%s/data.db", live_dir);
	(void)snprintf(crash_path, sizeof(crash_path), "%s/data.db", crash_dir);
	db = NULL;
	damaged = 99U;
	error = ol_db_open(live_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "crash [%s]: restart open err=%d damaged=%u\n", tag, error, damaged);
		ol_db_close(db);
		return 1;
	}

	/* Captures everything shown by the restarted open. */
	error = snapshot_capture(db, &seen);
	if (error != 0) {
		fprintf(stderr, "crash [%s]: capture failed err=%d\n", tag, error);
		ol_db_close(db);
		return 1;
	}

	/* Verifies every previously durable baseline key is present on restart. */
	if (min_snap != NULL) {
		for (i = 0U; i < min_snap->count; i++) {
			got = NULL;
			got_len = 0U;
			error = ol_db_get(db, min_snap->keys[i], &got, &got_len);
			if (error != 0 || got_len != min_snap->lens[i] ||
			    (got_len > 0U && memcmp(got, min_snap->vals[i], got_len) != 0)) {
				fprintf(stderr, "crash [%s]: lost baseline key %s on restart\n",
					tag, min_snap->keys[i]);
				free(got);
				snapshot_free(&seen);
				ol_db_close(db);
				return 1;
			}
			free(got);
		}
	}

	/* Optionally commits extra_commits acknowledged transactions before power loss. */
	for (c = 0; c < extra_commits; c++) {
		(void)snprintf(key, sizeof(key), "ext/%02d", c);
		(void)snprintf(val, sizeof(val), "v%02d", c);
		error = db_put_one(db, key, val, strlen(val));
		if (error != 0) {
			fprintf(stderr, "crash [%s]: extra commit %d err=%d\n", tag, c, error);
			snapshot_free(&seen);
			ol_db_close(db);
			return 1;
		}
		error = snapshot_add_or_replace(&seen, key, val, strlen(val));
		if (error != 0) {
			snapshot_free(&seen);
			ol_db_close(db);
			return 1;
		}
	}
	ol_db_close(db);

	/* Materializes the post-power-loss directory strictly from fsynced snapshots. */
	error = disk_materialize(crash_dir);
	if (error != 0) {
		fprintf(stderr, "crash [%s]: materialize err=%d\n", tag, error);
		snapshot_free(&seen);
		return 1;
	}

	/* Opens the post-power-loss database and checks every seen and committed key survived. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(crash_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "crash [%s]: power-loss open err=%d damaged=%u\n", tag, error, damaged);
		snapshot_free(&seen);
		ol_db_close(db);
		return 1;
	}
	error = snapshot_verify(db, &seen, tag);
	ol_db_close(db);
	snapshot_free(&seen);
	if (error != 0)
		return 1;

	/* Succeeded: restart and power loss preserved every visible and committed key. */
	return 0;
}

/* Builds a ~5 MiB database poised just before the compaction threshold. */
static int
build_precompact_db(
	const char *path)
{
	unsigned char *block;
	char key[32];
	struct ol_db *db;
	struct ol_batch *batch;
	unsigned damaged;
	int i;
	int error;

	/* Allocates one 128 KiB payload buffer. */
	block = malloc(128U * 1024U);
	if (block == NULL)
		return ENOMEM;

	/* Opens the new database and inserts 20 live 128 KiB keys. */
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(block);
		return error;
	}
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		free(block);
		return error;
	}
	for (i = 0; i < 20; i++) {
		(void)snprintf(key, sizeof(key), "live/%02d", i);
		memset(block, (int)('A' + i), 128U * 1024U);
		error = ol_batch_put(batch, key, block, 128U * 1024U);
		if (error != 0)
			break;
	}
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		free(block);
		return error;
	}

	/* Appends 19 overwrites of churn so the next commit crosses 50% dead bytes. */
	for (i = 0; i < 19; i++) {
		memset(block, (int)('0' + (i % 10)), 128U * 1024U);
		error = db_put_one(db, "churn", block, 128U * 1024U);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return error;
		}
	}
	ol_db_close(db);
	free(block);

	/* Succeeded: pre-compaction fixture is ready. */
	return 0;
}

/* Creates a 3-commit database with one byte flipped in frame 2 (mid-file damage). */
static int
build_damaged_3frame_db(
	const char *path,
	size_t *corrupt_off_out)
{
	struct stat st;
	struct ol_db *db;
	unsigned char *bytes;
	size_t size;
	size_t frame2_off;
	unsigned damaged;
	int error;

	/* Commits q/1=waiting, q/1=sending and q/2=waiting. */
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return error;
	error = db_put_one(db, "q/1", "waiting", 7U);
	if (error == 0 && stat(path, &st) == 0)
		frame2_off = (size_t)st.st_size;
	else
		frame2_off = 0U;
	if (error == 0)
		error = db_put_one(db, "q/1", "sending", 7U);
	if (error == 0)
		error = db_put_one(db, "q/2", "waiting", 7U);
	ol_db_close(db);
	if (error != 0 || frame2_off == 0U)
		return EIO;

	/* Flips one byte inside frame 2's payload while keeping frame 3 valid. */
	error = read_all_bytes(path, &bytes, &size);
	if (error != 0)
		return error;
	bytes[frame2_off + 30U] ^= 0x5aU;
	error = write_all_bytes(path, bytes, size);
	free(bytes);
	if (error != 0)
		return error;
	if (corrupt_off_out != NULL)
		*corrupt_off_out = frame2_off + 30U;

	/* Succeeded: damaged 3-frame fixture written. */
	return 0;
}

/* Exercises P1 kills and power loss during initial database creation. */
static int
scenario_p1_create(
	const char *dir)
{
	char live_dir[512];
	char crash_dir[512];
	char path[1024];
	char tag[64];
	struct ol_db *db;
	unsigned damaged;
	pid_t child;
	int status;
	int mode;
	int extra;
	int error;

	/* Tests kill after pwrite and before/after each of the two creation fsyncs. */
	for (mode = 0; mode < 5; mode++) {
		for (extra = 0; extra <= 10; extra += 10) {
			(void)snprintf(tag, sizeof(tag), "p1_create_m%d_e%d", mode, extra);
			(void)snprintf(live_dir, sizeof(live_dir), "%s/%s_live", dir, tag);
			(void)snprintf(crash_dir, sizeof(crash_dir), "%s/%s_crash", dir, tag);
			(void)mkdir(live_dir, 0700);
			(void)snprintf(path, sizeof(path), "%s/data.db", live_dir);
			disk_reset_all(live_dir);

			child = fork();
			if (child < 0)
				return 1;
			if (child == 0) {
				if (mode == 0)
					g_disk->kill_pwrite_after = 1;
				else if (mode == 1)
					g_disk->kill_fsync_before = 1;
				else if (mode == 2)
					g_disk->kill_fsync_after = 1;
				else if (mode == 3)
					g_disk->kill_fsync_before = 2;
				else
					g_disk->kill_fsync_after = 2;
				(void)ol_db_open(path, OL_DB_WRITE, &db, &damaged);
				_exit(3);
			}
			if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
				fprintf(stderr, "crash [%s]: child did not die as expected\n", tag);
				return 1;
			}
			error = verify_restart_and_power_loss(live_dir, crash_dir, tag, extra, NULL);
			if (error != 0)
				return 1;
		}
	}

	/* Succeeded: all creation crash points survived restart and power loss. */
	return 0;
}

/* Exercises P1 kills and power loss around pwrite and fsync of an appended commit. */
static int
scenario_p1_commit(
	const char *dir)
{
	char live_dir[512];
	char crash_dir[512];
	char path[1024];
	char key[32];
	char tag[64];
	struct kv_snapshot base;
	struct ol_db *db;
	unsigned damaged;
	pid_t child;
	int status;
	int mode;
	int extra;
	int i;
	int error;

	/* Tests kill after pwrite, before fsync, and after fsync on commit #6. */
	for (mode = 0; mode < 3; mode++) {
		for (extra = 0; extra <= 10; extra += 10) {
			(void)snprintf(tag, sizeof(tag), "p1_commit_m%d_e%d", mode, extra);
			(void)snprintf(live_dir, sizeof(live_dir), "%s/%s_live", dir, tag);
			(void)snprintf(crash_dir, sizeof(crash_dir), "%s/%s_crash", dir, tag);
			(void)mkdir(live_dir, 0700);
			(void)snprintf(path, sizeof(path), "%s/data.db", live_dir);
			disk_reset_all(live_dir);

			/* Commits 5 durable keys first and snapshots them as the baseline. */
			db = NULL;
			error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
			if (error != 0)
				return 1;
			for (i = 0; i < 5; i++) {
				(void)snprintf(key, sizeof(key), "q/%d", i);
				error = db_put_one(db, key, "x", 1U);
				if (error != 0) {
					ol_db_close(db);
					return 1;
				}
			}
			error = snapshot_capture(db, &base);
			ol_db_close(db);
			if (error != 0)
				return 1;

			/* Forks child to commit u/uuid and kill around pwrite/fsync. */
			child = fork();
			if (child < 0) {
				snapshot_free(&base);
				return 1;
			}
			if (child == 0) {
				disk_reset_controls();
				error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
				if (error != 0)
					_exit(2);
				disk_reset_controls();
				if (mode == 0)
					g_disk->kill_pwrite_after = 1;
				else if (mode == 1)
					g_disk->kill_fsync_before = 1;
				else
					g_disk->kill_fsync_after = 1;
				(void)db_put_one(db, "u/uuid", "queued", 6U);
				_exit(3);
			}
			if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
				fprintf(stderr, "crash [%s]: child did not die as expected\n", tag);
				snapshot_free(&base);
				return 1;
			}
			error = verify_restart_and_power_loss(live_dir, crash_dir, tag, extra, &base);
			snapshot_free(&base);
			if (error != 0)
				return 1;
		}
	}

	/* Succeeded: all commit crash points survived restart and power loss. */
	return 0;
}

/* Exercises P1 kills and power loss across every compaction stage, pwrite and fsync. */
static int
scenario_p1_compact(
	const char *dir)
{
	char base_dir[512];
	char base_path[1024];
	char dry_dir[512];
	char dry_path[1024];
	char dry_pl_dir[512];
	char dry_pl_path[1024];
	char live_dir[512];
	char crash_dir[512];
	char path[1024];
	char tag[64];
	struct stat st_before;
	struct stat st_after;
	unsigned char *block;
	struct ol_db *db;
	unsigned damaged;
	pid_t child;
	int status;
	int total_pw;
	int total_fs;
	int stage;
	int point;
	int extra;
	int i;
	int error;

	/* Builds the shared pre-compaction fixture once. */
	(void)snprintf(base_dir, sizeof(base_dir), "%s/base", dir);
	(void)mkdir(base_dir, 0700);
	(void)snprintf(base_path, sizeof(base_path), "%s/data.db", base_dir);
	disk_reset_all(base_dir);
	error = build_precompact_db(base_path);
	if (error != 0)
		return 1;

	/* Allocates the 128 KiB churn block used to trigger compaction. */
	block = malloc(128U * 1024U);
	if (block == NULL)
		return 1;

	/* Measures exact pwrite and fsync counts during the triggering commits. */
	(void)snprintf(dry_dir, sizeof(dry_dir), "%s/dry", dir);
	(void)mkdir(dry_dir, 0700);
	(void)snprintf(dry_path, sizeof(dry_path), "%s/data.db", dry_dir);
	(void)snprintf(dry_pl_dir, sizeof(dry_pl_dir), "%s/dry_pl", dir);
	(void)snprintf(dry_pl_path, sizeof(dry_pl_path), "%s/data.db", dry_pl_dir);
	error = copy_file_raw(base_path, dry_path);
	if (error != 0) {
		free(block);
		return 1;
	}
	error = disk_sync_existing_dir(dry_dir);
	if (error != 0 || stat(dry_path, &st_before) != 0) {
		free(block);
		return 1;
	}
	db = NULL;
	error = ol_db_open(dry_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(block);
		return 1;
	}
	disk_reset_controls();
	st_after = st_before;
	for (i = 0; i < 3; i++) {
		memset(block, (int)('a' + i), 128U * 1024U);
		error = db_put_one(db, "churn", block, 128U * 1024U);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
		if (stat(dry_path, &st_after) == 0 && st_after.st_ino != st_before.st_ino)
			break;
	}
	total_pw = g_disk->pwrite_calls;
	total_fs = g_disk->fsync_calls;
	ol_db_close(db);
	if (st_after.st_ino == st_before.st_ino) {
		fprintf(stderr, "crash [p1_compact]: compaction did not trigger (pw=%d fs=%d)\n",
			total_pw, total_fs);
		free(block);
		return 1;
	}

	/* Immediate power loss right after compaction must keep all 21 keys durable. */
	if (disk_materialize(dry_pl_dir) != 0) {
		free(block);
		return 1;
	}
	disk_reset_controls();
	db = NULL;
	damaged = 99U;
	error = ol_db_open(dry_pl_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U || ol_db_count(db, NULL) != 21U) {
		fprintf(stderr, "crash [p1_compact_immediate_pl]: err=%d dm=%u count=%zu expected 21\n",
			error, damaged, db != NULL ? ol_db_count(db, NULL) : 0U);
		ol_db_close(db);
		free(block);
		return 1;
	}
	ol_db_close(db);

	/* Tests kill at every compaction stage 1..6 (including after rename and after dir fsync). */
	for (stage = 1; stage <= 6; stage++) {
		for (extra = 0; extra <= 10; extra += 10) {
			(void)snprintf(tag, sizeof(tag), "p1_comp_st%d_e%d", stage, extra);
			(void)snprintf(live_dir, sizeof(live_dir), "%s/%s_live", dir, tag);
			(void)snprintf(crash_dir, sizeof(crash_dir), "%s/%s_crash", dir, tag);
			(void)mkdir(live_dir, 0700);
			(void)snprintf(path, sizeof(path), "%s/data.db", live_dir);
			if (copy_file_raw(base_path, path) != 0 || disk_sync_existing_dir(live_dir) != 0) {
				free(block);
				return 1;
			}
			child = fork();
			if (child < 0) {
				free(block);
				return 1;
			}
			if (child == 0) {
				disk_reset_controls();
				if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
					_exit(2);
				disk_reset_controls();
				g_disk->kill_compact_stage = stage;
				for (i = 0; i < 3; i++) {
					memset(block, (int)('a' + i), 128U * 1024U);
					(void)db_put_one(db, "churn", block, 128U * 1024U);
				}
				_exit(3);
			}
			if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
				fprintf(stderr, "crash [%s]: child did not die at stage %d\n", tag, stage);
				free(block);
				return 1;
			}
			error = verify_restart_and_power_loss(live_dir, crash_dir, tag, extra, NULL);
			if (error != 0) {
				free(block);
				return 1;
			}
		}
	}

	/* Tests kill before and after every fsync during the compaction commits. */
	for (point = 1; point <= total_fs; point++) {
		for (stage = 0; stage < 2; stage++) {
			(void)snprintf(tag, sizeof(tag), "p1_comp_fs%d_%s", point, stage == 0 ? "pre" : "post");
			(void)snprintf(live_dir, sizeof(live_dir), "%s/%s_live", dir, tag);
			(void)snprintf(crash_dir, sizeof(crash_dir), "%s/%s_crash", dir, tag);
			(void)mkdir(live_dir, 0700);
			(void)snprintf(path, sizeof(path), "%s/data.db", live_dir);
			if (copy_file_raw(base_path, path) != 0 || disk_sync_existing_dir(live_dir) != 0) {
				free(block);
				return 1;
			}
			child = fork();
			if (child < 0) {
				free(block);
				return 1;
			}
			if (child == 0) {
				disk_reset_controls();
				if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
					_exit(2);
				disk_reset_controls();
				if (stage == 0)
					g_disk->kill_fsync_before = point;
				else
					g_disk->kill_fsync_after = point;
				for (i = 0; i < 3; i++) {
					memset(block, (int)('a' + i), 128U * 1024U);
					(void)db_put_one(db, "churn", block, 128U * 1024U);
				}
				_exit(3);
			}
			if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
				fprintf(stderr, "crash [%s]: child did not die at fsync %d\n", tag, point);
				free(block);
				return 1;
			}
			error = verify_restart_and_power_loss(live_dir, crash_dir, tag, 10, NULL);
			if (error != 0) {
				free(block);
				return 1;
			}
		}
	}

	/* Tests kill after every pwrite during the compaction commits. */
	for (point = 1; point <= total_pw; point++) {
		(void)snprintf(tag, sizeof(tag), "p1_comp_pw%d", point);
		(void)snprintf(live_dir, sizeof(live_dir), "%s/%s_live", dir, tag);
		(void)snprintf(crash_dir, sizeof(crash_dir), "%s/%s_crash", dir, tag);
		(void)mkdir(live_dir, 0700);
		(void)snprintf(path, sizeof(path), "%s/data.db", live_dir);
		if (copy_file_raw(base_path, path) != 0 || disk_sync_existing_dir(live_dir) != 0) {
			free(block);
			return 1;
		}
		child = fork();
		if (child < 0) {
			free(block);
			return 1;
		}
		if (child == 0) {
			disk_reset_controls();
			if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
				_exit(2);
			disk_reset_controls();
			g_disk->kill_pwrite_after = point;
			for (i = 0; i < 3; i++) {
				memset(block, (int)('a' + i), 128U * 1024U);
				(void)db_put_one(db, "churn", block, 128U * 1024U);
			}
			_exit(3);
		}
		if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
			fprintf(stderr, "crash [%s]: child did not die at pwrite %d\n", tag, point);
			free(block);
			return 1;
		}
		error = verify_restart_and_power_loss(live_dir, crash_dir, tag, 0, NULL);
		if (error != 0) {
			free(block);
			return 1;
		}
	}

	free(block);

	/* Succeeded: all compaction crash points survived restart and power loss. */
	return 0;
}

/*
 * Verifies the full post-damage contract on work_dir: first open reports
 * damaged=1, second open stays damaged=1 without adding .bad- files, and
 * ol_db_damage_done clears it to 0 across both reopen and power loss.
 */
static int
verify_damaged_lifecycle(
	const char *work_dir,
	const char *crash_dir,
	const char *tag,
	int expect_two_q)
{
	char work_path[1024];
	char crash_path[1024];
	struct ol_db *db;
	void *val;
	size_t vlen;
	unsigned damaged;
	int bad_after_first;
	int bad_after_second;
	int error;

	/* First open must report damaged = 1 and recover surviving frames. */
	(void)snprintf(work_path, sizeof(work_path), "%s/data.db", work_dir);
	(void)snprintf(crash_path, sizeof(crash_path), "%s/data.db", crash_dir);
	disk_reset_controls();
	db = NULL;
	damaged = 99U;
	error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 1U) {
		fprintf(stderr, "crash [%s]: first open err=%d damaged=%u expected 1\n", tag, error, damaged);
		ol_db_close(db);
		return 1;
	}
	if (expect_two_q != 0) {
		val = NULL;
		vlen = 0U;
		if (ol_db_count(db, NULL) != 2U ||
		    ol_db_get(db, "q/1", &val, &vlen) != 0 ||
		    strcmp((char *)val, "waiting") != 0) {
			fprintf(stderr, "crash [%s]: recovered content mismatch\n", tag);
			free(val);
			ol_db_close(db);
			return 1;
		}
		free(val);
	}
	ol_db_close(db);
	bad_after_first = count_bad_files(work_dir, "data.db");

	/* Second open before ol_db_damage_done must still report damaged = 1 with no new .bad-. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 1U) {
		fprintf(stderr, "crash [%s]: second open err=%d damaged=%u expected 1\n", tag, error, damaged);
		ol_db_close(db);
		return 1;
	}
	bad_after_second = count_bad_files(work_dir, "data.db");
	if (bad_after_second != bad_after_first) {
		fprintf(stderr, "crash [%s]: .bad- grew from %d to %d on second open\n",
			tag, bad_after_first, bad_after_second);
		ol_db_close(db);
		return 1;
	}

	/* Calls ol_db_damage_done to clear the marker durably. */
	error = ol_db_damage_done(db);
	ol_db_close(db);
	if (error != 0) {
		fprintf(stderr, "crash [%s]: ol_db_damage_done err=%d\n", tag, error);
		return 1;
	}

	/* Power loss immediately after ol_db_damage_done (before any reopen) must see damaged = 0. */
	error = disk_materialize(crash_dir);
	if (error != 0) {
		fprintf(stderr, "crash [%s]: post-done materialize err=%d\n", tag, error);
		return 1;
	}
	db = NULL;
	damaged = 99U;
	error = ol_db_open(crash_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "crash [%s]: post-done crash open err=%d damaged=%u expected 0\n",
			tag, error, damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Reopen on live directory must also report damaged = 0. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "crash [%s]: post-done open err=%d damaged=%u expected 0\n", tag, error, damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Succeeded: full damage persistence and clear lifecycle verified. */
	return 0;
}

/* Exercises P2 kills and power loss at every step of damaged-file repair. */
static int
scenario_p2_repair_kill(
	const char *dir)
{
	char src_dir[512];
	char src_path[1024];
	char short_path[1024];
	char dry_dir[512];
	char dry_path[1024];
	char live_dir[512];
	char pl_dir[512];
	char done_dir[512];
	char path[1024];
	char tag[64];
	struct ol_db *db;
	unsigned damaged;
	pid_t child;
	int status;
	int total_fs;
	int step;
	int use_power_loss;
	int is_short;
	int error;

	/* Builds both the 3-frame mid-damaged DB and a 16-byte short-garbage file. */
	(void)snprintf(src_dir, sizeof(src_dir), "%s/src", dir);
	(void)mkdir(src_dir, 0700);
	(void)snprintf(src_path, sizeof(src_path), "%s/damaged.db", src_dir);
	(void)snprintf(short_path, sizeof(short_path), "%s/short.db", src_dir);
	disk_reset_all(src_dir);
	error = build_damaged_3frame_db(src_path, NULL);
	if (error != 0)
		return 1;
	error = write_all_bytes(short_path, (const unsigned char *)"GARBAGE_SHORT_16", 16U);
	if (error != 0)
		return 1;

	/* Counts total fsync calls made during a full damaged repair. */
	(void)snprintf(dry_dir, sizeof(dry_dir), "%s/dry", dir);
	(void)mkdir(dry_dir, 0700);
	(void)snprintf(dry_path, sizeof(dry_path), "%s/data.db", dry_dir);
	if (copy_file_raw(src_path, dry_path) != 0 || disk_sync_existing_dir(dry_dir) != 0)
		return 1;
	disk_reset_controls();
	db = NULL;
	error = ol_db_open(dry_path, OL_DB_WRITE, &db, &damaged);
	total_fs = g_disk->fsync_calls;
	ol_db_close(db);
	if (error != 0 || damaged != 1U || total_fs < 6) {
		fprintf(stderr, "crash [p2_repair_kill]: dry repair err=%d dm=%u fs=%d\n",
			error, damaged, total_fs);
		return 1;
	}

	/*
	 * Tests kill points:
	 *   0: before creating .damaged
	 *   1: right after creating .damaged
	 *   2: after .bad- copy (compact stage 1)
	 *   3: right after rename (compact stage 5)
	 *   4: right after ol_db_open returns damaged = 1
	 *   5..(5 + 2*total_fs - 1): before and after every fsync in repair
	 */
	for (is_short = 0; is_short < 2; is_short++) {
		for (step = 0; step < 5 + (is_short == 0 ? total_fs * 2 : 0); step++) {
			for (use_power_loss = 0; use_power_loss < 2; use_power_loss++) {
				(void)snprintf(tag,
					       sizeof(tag),
					       "p2_%s_s%d_%s",
					       is_short != 0 ? "short" : "mid",
					       step,
					       use_power_loss != 0 ? "pl" : "live");
				(void)snprintf(live_dir, sizeof(live_dir), "%s/%s_live", dir, tag);
				(void)snprintf(pl_dir, sizeof(pl_dir), "%s/%s_pl", dir, tag);
				(void)snprintf(done_dir, sizeof(done_dir), "%s/%s_done", dir, tag);
				(void)mkdir(live_dir, 0700);
				(void)snprintf(path, sizeof(path), "%s/data.db", live_dir);
				if (copy_file_raw(is_short != 0 ? short_path : src_path, path) != 0 ||
				    disk_sync_existing_dir(live_dir) != 0)
					return 1;

				child = fork();
				if (child < 0)
					return 1;
				if (child == 0) {
					disk_reset_controls();
					if (step == 0)
						g_disk->kill_open_dmg_before = 1;
					else if (step == 1)
						g_disk->kill_open_dmg_after = 1;
					else if (step == 2)
						g_disk->kill_compact_stage = 1;
					else if (step == 3)
						g_disk->kill_compact_stage = 5;
					else if (step >= 5) {
						if ((step - 5) % 2 == 0)
							g_disk->kill_fsync_before = (step - 5) / 2 + 1;
						else
							g_disk->kill_fsync_after = (step - 5) / 2 + 1;
					}
					error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
					if (step == 4) {
						if (error != 0 || damaged != 1U)
							_exit(4);
						(void)kill(getpid(), SIGKILL);
					}
					_exit(3);
				}
				if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
					fprintf(stderr, "crash [%s]: child did not die as expected\n", tag);
					return 1;
				}

				if (use_power_loss != 0) {
					if (disk_materialize(pl_dir) != 0 ||
					    disk_sync_existing_dir(pl_dir) != 0)
						return 1;
					error = verify_damaged_lifecycle(pl_dir, done_dir, tag, is_short == 0);
				} else {
					error = verify_damaged_lifecycle(live_dir, done_dir, tag, is_short == 0);
				}
				if (error != 0)
					return 1;
			}
		}
	}

	/* Succeeded: damage was never forgotten across any kill or power loss. */
	return 0;
}

/* Exercises P2 ENOSPC and EIO across .damaged creation, backup and repair. */
static int
scenario_p2_repair_faults(
	const char *dir)
{
	char src_dir[512];
	char src_path[1024];
	char work_dir[512];
	char done_dir[512];
	char path[1024];
	char tag[64];
	unsigned char *orig_bytes;
	unsigned char *after_bytes;
	size_t orig_len;
	size_t after_len;
	struct ol_db *db;
	unsigned damaged;
	int total_pw;
	int total_fs;
	int total_dir_fs;
	int n;
	int error;

	/* Builds the damaged fixture and keeps a byte copy for ENOSPC comparison. */
	(void)snprintf(src_dir, sizeof(src_dir), "%s/src", dir);
	(void)mkdir(src_dir, 0700);
	(void)snprintf(src_path, sizeof(src_path), "%s/damaged.db", src_dir);
	disk_reset_all(src_dir);
	if (build_damaged_3frame_db(src_path, NULL) != 0 ||
	    read_all_bytes(src_path, &orig_bytes, &orig_len) != 0)
		return 1;

	/* Case A: ENOSPC creating .damaged -> open returns ENOSPC and original bytes stay identical. */
	(void)snprintf(work_dir, sizeof(work_dir), "%s/dmg_enospc", dir);
	(void)mkdir(work_dir, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
	if (copy_file_raw(src_path, path) != 0 || disk_sync_existing_dir(work_dir) != 0) {
		free(orig_bytes);
		return 1;
	}
	disk_reset_controls();
	g_disk->fail_open_dmg_errno = ENOSPC;
	db = NULL;
	damaged = 99U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != ENOSPC || db != NULL) {
		fprintf(stderr, "crash [dmg_enospc]: got err=%d expected ENOSPC\n", error);
		ol_db_close(db);
		free(orig_bytes);
		return 1;
	}
	if (read_all_bytes(path, &after_bytes, &after_len) != 0 ||
	    after_len != orig_len ||
	    memcmp(orig_bytes, after_bytes, orig_len) != 0) {
		fprintf(stderr, "crash [dmg_enospc]: original file bytes changed\n");
		free(after_bytes);
		free(orig_bytes);
		return 1;
	}
	free(after_bytes);

	/* Dry run to count pwrite, fsync and dir fsync calls in a full repair. */
	(void)snprintf(done_dir, sizeof(done_dir), "%s/dry_done", dir);
	disk_reset_controls();
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	total_pw = g_disk->pwrite_calls;
	total_fs = g_disk->fsync_calls;
	total_dir_fs = g_disk->dir_fsync_calls;
	ol_db_close(db);
	if (error != 0 || damaged != 1U || total_pw < 2 || total_fs < 6 || total_dir_fs < 3) {
		fprintf(stderr, "crash [p2_faults]: unexpected dry counts pw=%d fs=%d dir=%d\n",
			total_pw, total_fs, total_dir_fs);
		free(orig_bytes);
		return 1;
	}

	/* Case B: Every fsync fails with EIO -> open fails, next open reports damaged = 1. */
	for (n = 1; n <= total_fs; n++) {
		(void)snprintf(tag, sizeof(tag), "p2_fs_eio_%d", n);
		(void)snprintf(work_dir, sizeof(work_dir), "%s/%s", dir, tag);
		(void)snprintf(done_dir, sizeof(done_dir), "%s/%s_done", dir, tag);
		(void)mkdir(work_dir, 0700);
		(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
		if (copy_file_raw(src_path, path) != 0 || disk_sync_existing_dir(work_dir) != 0) {
			free(orig_bytes);
			return 1;
		}
		disk_reset_controls();
		g_disk->fail_fsync_at = n;
		g_disk->fail_fsync_errno = EIO;
		db = NULL;
		error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
		if (error != EIO || db != NULL) {
			fprintf(stderr, "crash [%s]: expected EIO got %d\n", tag, error);
			ol_db_close(db);
			free(orig_bytes);
			return 1;
		}
		if (verify_damaged_lifecycle(work_dir, done_dir, tag, 1) != 0) {
			free(orig_bytes);
			return 1;
		}
	}

	/* Case C: Every directory fsync fails with EIO -> next open after power loss still damaged = 1. */
	for (n = 1; n <= total_dir_fs; n++) {
		(void)snprintf(tag, sizeof(tag), "p2_dirfs_eio_%d", n);
		(void)snprintf(work_dir, sizeof(work_dir), "%s/%s", dir, tag);
		(void)snprintf(done_dir, sizeof(done_dir), "%s/%s_done", dir, tag);
		(void)mkdir(work_dir, 0700);
		(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
		if (copy_file_raw(src_path, path) != 0 || disk_sync_existing_dir(work_dir) != 0) {
			free(orig_bytes);
			return 1;
		}
		disk_reset_controls();
		g_disk->fail_dir_fsync_at = n;
		g_disk->fail_dir_fsync_errno = EIO;
		db = NULL;
		error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
		if (error != EIO || db != NULL) {
			fprintf(stderr, "crash [%s]: expected EIO got %d\n", tag, error);
			ol_db_close(db);
			free(orig_bytes);
			return 1;
		}
		if (verify_damaged_lifecycle(work_dir, done_dir, tag, 1) != 0) {
			free(orig_bytes);
			return 1;
		}
	}

	/* Case D: Every pwrite fails with ENOSPC -> open fails, next open reports damaged = 1. */
	for (n = 1; n <= total_pw; n++) {
		(void)snprintf(tag, sizeof(tag), "p2_pw_enospc_%d", n);
		(void)snprintf(work_dir, sizeof(work_dir), "%s/%s", dir, tag);
		(void)snprintf(done_dir, sizeof(done_dir), "%s/%s_done", dir, tag);
		(void)mkdir(work_dir, 0700);
		(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
		if (copy_file_raw(src_path, path) != 0 || disk_sync_existing_dir(work_dir) != 0) {
			free(orig_bytes);
			return 1;
		}
		disk_reset_controls();
		g_disk->fail_pwrite_at = n;
		g_disk->fail_pwrite_errno = ENOSPC;
		db = NULL;
		error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
		if (error != ENOSPC || db != NULL) {
			fprintf(stderr, "crash [%s]: expected ENOSPC got %d\n", tag, error);
			ol_db_close(db);
			free(orig_bytes);
			return 1;
		}
		if (verify_damaged_lifecycle(work_dir, done_dir, tag, 1) != 0) {
			free(orig_bytes);
			return 1;
		}
	}

	free(orig_bytes);

	/* Succeeded: all repair fault injections preserved data and damage notification. */
	return 0;
}

/* Exercises ol_db_damage_done on reader handles, absent marker, kill and EIO. */
static int
scenario_p2_damage_done(
	const char *dir)
{
	char src_dir[512];
	char src_path[1024];
	char work_dir[512];
	char pl_dir[512];
	char path[1024];
	char pl_path[1024];
	struct ol_db *db;
	struct ol_db *reader;
	void *val;
	size_t vlen;
	unsigned damaged;
	pid_t child;
	int status;
	int mode;
	int dir_fsync_before;
	int error;

	/* Builds a damaged fixture once. */
	(void)snprintf(src_dir, sizeof(src_dir), "%s/src", dir);
	(void)mkdir(src_dir, 0700);
	(void)snprintf(src_path, sizeof(src_path), "%s/damaged.db", src_dir);
	disk_reset_all(src_dir);
	if (build_damaged_3frame_db(src_path, NULL) != 0)
		return 1;

	/* Case 1: Reader handle returns EROFS; clean writer with no marker returns 0. */
	(void)snprintf(work_dir, sizeof(work_dir), "%s/ro_clean", dir);
	(void)mkdir(work_dir, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
	disk_reset_all(work_dir);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || ol_db_damage_done(db) != 0 || ol_db_damage_done(NULL) != EINVAL) {
		fprintf(stderr, "crash [damage_done]: clean/null checks failed\n");
		ol_db_close(db);
		return 1;
	}
	reader = NULL;
	error = ol_db_open(path, 0U, &reader, &damaged);
	if (error != 0 || ol_db_damage_done(reader) != EROFS) {
		fprintf(stderr, "crash [damage_done]: reader did not return EROFS\n");
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(reader);
	ol_db_close(db);

	/* Case 2: Kill before and after dir fsync inside ol_db_damage_done + power loss. */
	for (mode = 0; mode < 2; mode++) {
		(void)snprintf(work_dir, sizeof(work_dir), "%s/kill_m%d", dir, mode);
		(void)snprintf(pl_dir, sizeof(pl_dir), "%s/kill_m%d_pl", dir, mode);
		(void)mkdir(work_dir, 0700);
		(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
		(void)snprintf(pl_path, sizeof(pl_path), "%s/data.db", pl_dir);
		if (copy_file_raw(src_path, path) != 0 || disk_sync_existing_dir(work_dir) != 0)
			return 1;

		child = fork();
		if (child < 0)
			return 1;
		if (child == 0) {
			disk_reset_controls();
			if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 1U)
				_exit(2);
			disk_reset_controls();
			if (mode == 0)
				g_disk->kill_fsync_before = 1;
			else
				g_disk->kill_fsync_after = 1;
			(void)ol_db_damage_done(db);
			_exit(3);
		}
		if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status)) {
			fprintf(stderr, "crash [damage_done]: kill mode=%d did not signal\n", mode);
			return 1;
		}

		/* Checks post-power-loss state: pre-fsync keeps damaged=1, post-fsync clears to 0. */
		if (disk_materialize(pl_dir) != 0)
			return 1;
		disk_reset_controls();
		db = NULL;
		damaged = 99U;
		error = ol_db_open(pl_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || db == NULL ||
		    (mode == 0 && damaged != 1U) ||
		    (mode == 1 && damaged != 0U) ||
		    ol_db_count(db, NULL) != 2U) {
			fprintf(stderr, "crash [damage_done]: mode=%d pl open err=%d dm=%u count=%zu\n",
				mode, error, damaged, ol_db_count(db, NULL));
			ol_db_close(db);
			return 1;
		}
		ol_db_close(db);

		/* Also checks direct live reopen has valid table and damaged in {0, 1}. */
		db = NULL;
		damaged = 99U;
		error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || db == NULL || (damaged != 0U && damaged != 1U) ||
		    ol_db_count(db, NULL) != 2U) {
			fprintf(stderr, "crash [damage_done]: mode=%d live open err=%d dm=%u\n",
				mode, error, damaged);
			ol_db_close(db);
			return 1;
		}
		ol_db_close(db);
	}

	/* Case 3: EIO during ol_db_damage_done -> returns EIO, handle stays usable, power loss keeps 1. */
	(void)snprintf(work_dir, sizeof(work_dir), "%s/eio", dir);
	(void)snprintf(pl_dir, sizeof(pl_dir), "%s/eio_pl", dir);
	(void)mkdir(work_dir, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
	(void)snprintf(pl_path, sizeof(pl_path), "%s/data.db", pl_dir);
	if (copy_file_raw(src_path, path) != 0 || disk_sync_existing_dir(work_dir) != 0)
		return 1;
	disk_reset_controls();
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U) {
		ol_db_close(db);
		return 1;
	}
	disk_reset_controls();
	g_disk->fail_dir_fsync_at = 1;
	g_disk->fail_dir_fsync_errno = EIO;
	error = ol_db_damage_done(db);
	if (error != EIO) {
		fprintf(stderr, "crash [damage_done_eio]: expected EIO got %d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Table handle must remain completely usable after ol_db_damage_done fails. */
	disk_reset_controls();
	error = db_put_one(db, "q/3", "after_eio", 9U);
	if (error != 0) {
		fprintf(stderr, "crash [damage_done_eio]: commit after EIO failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* After power loss, marker was not synced away so damaged stays 1 while q/3 survives. */
	if (disk_materialize(pl_dir) != 0)
		return 1;
	db = NULL;
	damaged = 99U;
	error = ol_db_open(pl_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 3U) {
		fprintf(stderr, "crash [damage_done_eio]: pl reopen err=%d dm=%u count=%zu\n",
			error, damaged, ol_db_count(db, NULL));
		ol_db_close(db);
		return 1;
	}
	val = NULL;
	vlen = 0U;
	if (ol_db_get(db, "q/3", &val, &vlen) != 0 || strcmp((char *)val, "after_eio") != 0) {
		fprintf(stderr, "crash [damage_done_eio]: q/3 missing after power loss\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);
	ol_db_close(db);

	/*
	 * Case 4: Directory fsync fails on the first ol_db_damage_done call (after unlink),
	 * so the second call sees ENOENT and must still fsync the directory before returning 0.
	 */
	(void)snprintf(work_dir, sizeof(work_dir), "%s/eio_retry", dir);
	(void)snprintf(pl_dir, sizeof(pl_dir), "%s/eio_retry_pl", dir);
	(void)mkdir(work_dir, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", work_dir);
	(void)snprintf(pl_path, sizeof(pl_path), "%s/data.db", pl_dir);
	error = copy_file_raw(src_path, path);
	if (error != 0)
		return 1;

	/* Syncs the initial damaged file into the power-loss disk image. */
	error = disk_sync_existing_dir(work_dir);
	if (error != 0)
		return 1;

	/* Opens the damaged database so the persistent ".damaged" marker exists. */
	disk_reset_controls();
	db = NULL;
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U) {
		ol_db_close(db);
		return 1;
	}

	/* Injects EIO on the first directory fsync only; the second call must still fsync. */
	disk_reset_controls();
	g_disk->fail_dir_fsync_at = 1;
	g_disk->fail_dir_fsync_errno = EIO;
	error = ol_db_damage_done(db);
	if (error != EIO || g_disk->dir_fsync_calls != 1) {
		fprintf(stderr, "crash [damage_done_retry]: first call err=%d dir_fsync=%d\n",
			error, g_disk->dir_fsync_calls);
		ol_db_close(db);
		return 1;
	}

	/* Retries after unlink already removed the marker (ENOENT); must call directory fsync and return 0. */
	dir_fsync_before = g_disk->dir_fsync_calls;
	error = ol_db_damage_done(db);
	if (error != 0 || g_disk->dir_fsync_calls != dir_fsync_before + 1) {
		fprintf(stderr, "crash [damage_done_retry]: second call err=%d dir_fsync=%d expected=%d\n",
			error, g_disk->dir_fsync_calls, dir_fsync_before + 1);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Power loss after the second call must see the marker durably gone (damaged = 0). */
	error = disk_materialize(pl_dir);
	if (error != 0)
		return 1;

	/* Reopens the post-power-loss image and confirms damage is cleared. */
	disk_reset_controls();
	db = NULL;
	damaged = 99U;
	error = ol_db_open(pl_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U) {
		fprintf(stderr, "crash [damage_done_retry]: pl reopen err=%d dm=%u expected 0\n",
			error, damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Succeeded: all ol_db_damage_done edge cases passed. */
	return 0;
}
