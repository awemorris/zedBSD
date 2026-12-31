/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Staging directory builder for exporting unsent local copies outside an
 * account directory before account removal or use disablement (keep.h).
 */

#include "userland/desktop/libonline/keep.h"
#include "userland/desktop/portable.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* Free-space safety margin in bytes required by ol_keep_open. */
#define KEEP_MARGIN_BYTES	(64ULL * 1024ULL * 1024ULL)

/* Streaming I/O and verification buffer size in bytes. */
#define KEEP_CHUNK_BYTES	65536U

/* Maximum collision suffix tried when publishing files or the final directory. */
#define KEEP_SUFFIX_MAX		99U

/* Age threshold (24 hours) for sweeping stale .part- staging directories. */
#define KEEP_SWEEP_AGE_SEC	86400LL

#ifdef OL_KEEP_TEST_HOOKS
extern int ol_keep_test_fail_hook(const char *point);
#define KEEP_FAIL_HOOK(point)	ol_keep_test_fail_hook(point)
#else
#define KEEP_FAIL_HOOK(point)	0
#endif

/*
 * Incremental SHA-256 context used inside libonline CORE without libcrypto.
 */
struct keep_sha256 {
	uint32_t state[8];
	uint64_t total_bits;
	unsigned char buffer[64];
	size_t buffered;
};

/*
 * Recorded regular file entry verified during ol_keep_finish.
 */
struct keep_file_entry {
	char *rel_path;
	uint64_t size;
	unsigned char sha256[32];
};

/*
 * Staging directory handle holding open directory descriptors, recorded files,
 * created subdirectories, cancellation token and optional progress callback.
 */
struct ol_keep {
	int parent_fd;
	int dir_fd;
	char *tmp_name;
	char *target_name;
	uint64_t expected_bytes;
	uint64_t done_bytes;
	struct ol_cancel *cancel;
	void (*progress)(void *context, uint64_t done, uint64_t total);
	void *progress_context;
	struct keep_file_entry *files;
	size_t file_count;
	size_t file_cap;
	char **dirs;
	size_t dir_count;
	size_t dir_cap;
	int cleaned;
};

/*
 * Round constants for SHA-256 compression.
 */
static const uint32_t keep_sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
	0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
	0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
	0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
	0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
	0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
	0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
	0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
	0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
	0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/*
 * Optional cancellation check from tls.c.
 *
 * keep.c belongs to LIBONLINE_CORE_SOURCES while tls.c belongs to
 * LIBONLINE_NET_SOURCES; weak linkage allows CORE-only programs to link
 * without libssl/libcrypto when cancel is NULL.
 */
#ifndef PORTABLE_MSVC
extern int ol_cancel_is_set(const struct ol_cancel *cancel) __attribute__((weak));
#endif

static uint32_t keep_rotr32(uint32_t value, unsigned bits);
static uint32_t keep_get_be32(const unsigned char *bytes);
static void keep_put_be32(unsigned char *bytes, uint32_t value);
static void keep_sha256_transform(struct keep_sha256 *ctx, const unsigned char block[64]);
static void keep_sha256_init(struct keep_sha256 *ctx);
static void keep_sha256_update(struct keep_sha256 *ctx, const void *data, size_t len);
static void keep_sha256_final(struct keep_sha256 *ctx, unsigned char out[32]);
static int keep_parse_hex_sha256(const char *hex, unsigned char out[32]);
static int keep_check_cancel(const struct ol_cancel *cancel);
static int keep_gen_uuid(char out[37]);
static int keep_valid_uuid(const char *text, size_t len);
static int keep_valid_folder_name(const char *name);
static int keep_validate_rel_path(const char *path);
static int keep_record_dir(struct ol_keep *keep, const char *rel_dir);
static int keep_record_file(struct ol_keep *keep, const char *rel_path, uint64_t size, const unsigned char sha256[32]);
static int keep_ensure_dir_chain(struct ol_keep *keep, const char *rel_dir, int *leaf_fd_out);
static int keep_open_parent_dir(struct ol_keep *keep, const char *rel_path, char *dir_rel, size_t dir_room, char *leaf, size_t leaf_room, int *dir_fd_out);
static int keep_open_unique_file(int dir_fd, const char *leaf, char *chosen_leaf, size_t room, int *fd_out);
static int keep_open_rel_file(int root_fd, const char *rel_path, int flags, int *fd_out);
static int keep_is_all_zero(const unsigned char *buf, size_t len);
static int keep_write_all(int fd, const unsigned char *buf, size_t len);
static int keep_dir_depth_cmp(const void *left, const void *right);
static int keep_fsync_fd(int fd);
static int keep_remove_tree_fd(int parent_fd, const char *name);
static void keep_cleanup_temp(struct ol_keep *keep);
static void keep_free_struct(struct ol_keep *keep);
static void keep_report_progress(struct ol_keep *keep);

/*
 * Opens a staging directory under parent for a copy named name of bytes size.
 *
 * Returns ENOSPC if fewer than bytes + 64 MiB are free, EINVAL on invalid
 * arguments or name, ECANCELED if cancel is already signaled, or an errno
 * from directory creation.
 */
int
ol_keep_open(
	const char *parent,
	const char *name,
	uint64_t bytes,
	struct ol_cancel *cancel,
	struct ol_keep **keep)
{
	struct statvfs svfs;
	uint64_t block_size;
	uint64_t avail_bytes;
	char uuid[37];
	char tmp_name[512];
	int parent_fd;
	int dir_fd;
	struct ol_keep *made;
	int error;

	/* Validates arguments and folder name before touching the filesystem. */
	if (keep == NULL)
		return EINVAL;
	*keep = NULL;
	if (parent == NULL || parent[0] == '\0' || keep_valid_folder_name(name) == 0)
		return EINVAL;

	/* Refuses starting if cancellation has already been requested. */
	error = keep_check_cancel(cancel);
	if (error != 0)
		return error;

	/* Opens the destination parent directory without following a trailing symlink. */
	parent_fd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (parent_fd < 0)
		return errno;

	/* Enforces the required free space margin of bytes + 64 MiB. */
	if (fstatvfs(parent_fd, &svfs) != 0) {
		error = errno;
		(void)close(parent_fd);
		return error;
	}
	block_size = svfs.f_frsize > 0 ? (uint64_t)svfs.f_frsize : (uint64_t)svfs.f_bsize;
	if (block_size > 0U && (uint64_t)svfs.f_bavail > UINT64_MAX / block_size)
		avail_bytes = UINT64_MAX;
	else
		avail_bytes = (uint64_t)svfs.f_bavail * block_size;
	if (bytes > UINT64_MAX - KEEP_MARGIN_BYTES || avail_bytes < bytes + KEEP_MARGIN_BYTES) {
		(void)close(parent_fd);
		return ENOSPC;
	}

	/* Generates the hidden staging directory name .<name>.part-<uuid>. */
	error = keep_gen_uuid(uuid);
	if (error != 0) {
		(void)close(parent_fd);
		return error;
	}
	if (snprintf(tmp_name, sizeof(tmp_name), ".%s.part-%s", name, uuid) >= (int)sizeof(tmp_name) ||
	    strlen(tmp_name) > 255U) {
		(void)close(parent_fd);
		return ENAMETOOLONG;
	}

	if (KEEP_FAIL_HOOK("open_mkdir") != 0) {
		(void)close(parent_fd);
		return ENOSPC;
	}

	/* Creates and opens the mode 0700 staging directory. */
	if (mkdirat(parent_fd, tmp_name, 0700) != 0) {
		error = errno;
		(void)close(parent_fd);
		return error;
	}
	dir_fd = openat(parent_fd, tmp_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir_fd < 0) {
		error = errno;
		(void)unlinkat(parent_fd, tmp_name, AT_REMOVEDIR);
		(void)close(parent_fd);
		return error;
	}

	/* Allocates and populates the staging handle. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL) {
		(void)close(dir_fd);
		(void)unlinkat(parent_fd, tmp_name, AT_REMOVEDIR);
		(void)close(parent_fd);
		return ENOMEM;
	}
	made->parent_fd = parent_fd;
	made->dir_fd = dir_fd;
	made->tmp_name = strdup(tmp_name);
	made->target_name = strdup(name);
	if (made->tmp_name == NULL || made->target_name == NULL) {
		keep_cleanup_temp(made);
		keep_free_struct(made);
		return ENOMEM;
	}
	made->expected_bytes = bytes;
	made->cancel = cancel;
	*keep = made;

	/* Succeeded: staging directory is open and ready for content. */
	return 0;
}

/*
 * Creates relative directory path (and any missing parents) inside keep with
 * mode 0700 without following symlinks.
 */
int
ol_keep_directory(
	struct ol_keep *keep,
	const char *path)
{
	int leaf_fd;
	int error;

	/* Validates handle, cancellation and relative directory path. */
	if (keep == NULL || keep->cleaned != 0 || keep_validate_rel_path(path) != 0)
		return EINVAL;
	error = keep_check_cancel(keep->cancel);
	if (error != 0)
		return error;
	if (KEEP_FAIL_HOOK("directory") != 0)
		return ENOSPC;

	/* Ensures every directory component exists without symlink traversal. */
	leaf_fd = -1;
	error = keep_ensure_dir_chain(keep, path, &leaf_fd);
	if (leaf_fd >= 0)
		(void)close(leaf_fd);
	if (error != 0)
		return error;

	/* Succeeded: directory path exists inside the staging tree. */
	return 0;
}

/*
 * Copies size bytes from open descriptor source into relative path inside keep,
 * verifying optional SHA-256 hex digest and applying optional modified timestamp.
 */
int
ol_keep_file(
	struct ol_keep *keep,
	const char *path,
	int source,
	uint64_t size,
	const char *hash,
	int64_t modified)
{
	unsigned char want_sha[32];
	unsigned char actual_sha[32];
	int has_hash;
	char dir_rel[PATH_MAX];
	char leaf[256];
	char chosen_leaf[256];
	char final_rel[PATH_MAX];
	int parent_dir_fd;
	int dst_fd;
	unsigned char *buf;
	struct keep_sha256 ctx;
	uint64_t total_read;
	int use_pread;
	int trailing_hole;
	int error;

	/* Validates parameters and optional expected SHA-256 digest. */
	if (keep == NULL || keep->cleaned != 0 || source < 0 || keep_validate_rel_path(path) != 0)
		return EINVAL;
	has_hash = 0;
	if (hash != NULL && hash[0] != '\0') {
		if (keep_parse_hex_sha256(hash, want_sha) != 0)
			return EINVAL;
		has_hash = 1;
	}
	error = keep_check_cancel(keep->cancel);
	if (error != 0)
		return error;

	/* Resolves or creates the parent directory chain and opens a unique target file. */
	parent_dir_fd = -1;
	error = keep_open_parent_dir(keep, path, dir_rel, sizeof(dir_rel), leaf, sizeof(leaf), &parent_dir_fd);
	if (error != 0)
		return error;

	dst_fd = -1;
	error = keep_open_unique_file(parent_dir_fd, leaf, chosen_leaf, sizeof(chosen_leaf), &dst_fd);
	if (error != 0) {
		if (parent_dir_fd != keep->dir_fd)
			(void)close(parent_dir_fd);
		return error;
	}

	/* Allocates the streaming transfer buffer. */
	buf = malloc(KEEP_CHUNK_BYTES);
	if (buf == NULL) {
		(void)close(dst_fd);
		(void)unlinkat(parent_dir_fd, chosen_leaf, 0);
		if (parent_dir_fd != keep->dir_fd)
			(void)close(parent_dir_fd);
		return ENOMEM;
	}

	/* Streams source bytes while computing SHA-256 and preserving sparse zero runs. */
	keep_sha256_init(&ctx);
	total_read = 0U;
	use_pread = 1;
	trailing_hole = 0;
	error = 0;
	while (total_read < size) {
		size_t want;
		ssize_t nr;

		error = keep_check_cancel(keep->cancel);
		if (error != 0)
			break;
		if (KEEP_FAIL_HOOK("file_write") != 0) {
			error = ENOSPC;
			break;
		}

		want = KEEP_CHUNK_BYTES;
		if (size - total_read < (uint64_t)want)
			want = (size_t)(size - total_read);

		if (use_pread != 0) {
			nr = pread(source, buf, want, (off_t)total_read);
			if (nr < 0 && errno == ESPIPE) {
				use_pread = 0;
				continue;
			}
		} else {
			nr = read(source, buf, want);
		}
		if (nr < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}
		if (nr == 0) {
			error = EIO;
			break;
		}

		keep_sha256_update(&ctx, buf, (size_t)nr);
		if (keep_is_all_zero(buf, (size_t)nr) != 0) {
			if (lseek(dst_fd, (off_t)nr, SEEK_CUR) < 0) {
				error = errno;
				break;
			}
			trailing_hole = 1;
		} else {
			error = keep_write_all(dst_fd, buf, (size_t)nr);
			if (error != 0)
				break;
			trailing_hole = 0;
		}

		total_read += (uint64_t)nr;
		keep->done_bytes += (uint64_t)nr;
		keep_report_progress(keep);
	}
	free(buf);

	/* Extends trailing sparse holes to exact file size via ftruncate. */
	if (error == 0 && (trailing_hole != 0 || size == 0U)) {
		if (KEEP_FAIL_HOOK("file_truncate") != 0)
			error = ENOSPC;
		else if (ftruncate(dst_fd, (off_t)size) != 0)
			error = errno;
	}

	/* Verifies the source digest when provided by the caller. */
	keep_sha256_final(&ctx, actual_sha);
	if (error == 0 && has_hash != 0 && memcmp(actual_sha, want_sha, 32U) != 0)
		error = EIO;

	/* Applies the caller's modification timestamp when positive. */
	if (error == 0 && modified > 0) {
		struct timespec times[2];

		times[0].tv_sec = (time_t)modified;
		times[0].tv_nsec = 0L;
		times[1].tv_sec = (time_t)modified;
		times[1].tv_nsec = 0L;
		(void)futimens(dst_fd, times);
	}

	(void)close(dst_fd);
	if (error != 0) {
		(void)unlinkat(parent_dir_fd, chosen_leaf, 0);
		if (parent_dir_fd != keep->dir_fd)
			(void)close(parent_dir_fd);
		return error;
	}
	if (parent_dir_fd != keep->dir_fd)
		(void)close(parent_dir_fd);

	/* Builds the final relative path and records size and SHA-256 for finish verification. */
	if (dir_rel[0] != '\0') {
		if (snprintf(final_rel, sizeof(final_rel), "%s/%s", dir_rel, chosen_leaf) >= (int)sizeof(final_rel))
			return ENAMETOOLONG;
	} else {
		if (snprintf(final_rel, sizeof(final_rel), "%s", chosen_leaf) >= (int)sizeof(final_rel))
			return ENAMETOOLONG;
	}

	error = keep_record_file(keep, final_rel, size, actual_sha);
	if (error != 0)
		return error;

	/* Succeeded: source bytes written and queued for final verification. */
	return 0;
}

/*
 * Writes size bytes from memory buffer bytes into relative path inside keep.
 */
int
ol_keep_bytes(
	struct ol_keep *keep,
	const char *path,
	const void *bytes,
	size_t size)
{
	char dir_rel[PATH_MAX];
	char leaf[256];
	char chosen_leaf[256];
	char final_rel[PATH_MAX];
	int parent_dir_fd;
	int dst_fd;
	struct keep_sha256 ctx;
	unsigned char actual_sha[32];
	int error;

	/* Validates handle, cancellation, path and input buffer. */
	if (keep == NULL || keep->cleaned != 0 || keep_validate_rel_path(path) != 0)
		return EINVAL;
	if (size > 0U && bytes == NULL)
		return EINVAL;
	error = keep_check_cancel(keep->cancel);
	if (error != 0)
		return error;

	/* Resolves or creates parent directories and opens a unique target file. */
	parent_dir_fd = -1;
	error = keep_open_parent_dir(keep, path, dir_rel, sizeof(dir_rel), leaf, sizeof(leaf), &parent_dir_fd);
	if (error != 0)
		return error;

	dst_fd = -1;
	error = keep_open_unique_file(parent_dir_fd, leaf, chosen_leaf, sizeof(chosen_leaf), &dst_fd);
	if (error != 0) {
		if (parent_dir_fd != keep->dir_fd)
			(void)close(parent_dir_fd);
		return error;
	}

	/* Computes SHA-256 and writes the memory buffer to disk. */
	keep_sha256_init(&ctx);
	if (size > 0U)
		keep_sha256_update(&ctx, bytes, size);
	keep_sha256_final(&ctx, actual_sha);

	if (KEEP_FAIL_HOOK("bytes_write") != 0)
		error = ENOSPC;
	else
		error = keep_write_all(dst_fd, (const unsigned char *)bytes, size);
	(void)close(dst_fd);

	if (error != 0) {
		(void)unlinkat(parent_dir_fd, chosen_leaf, 0);
		if (parent_dir_fd != keep->dir_fd)
			(void)close(parent_dir_fd);
		return error;
	}
	if (parent_dir_fd != keep->dir_fd)
		(void)close(parent_dir_fd);

	keep->done_bytes += (uint64_t)size;
	keep_report_progress(keep);

	/* Records the written relative path, byte length and SHA-256 for finish verification. */
	if (dir_rel[0] != '\0') {
		if (snprintf(final_rel, sizeof(final_rel), "%s/%s", dir_rel, chosen_leaf) >= (int)sizeof(final_rel))
			return ENAMETOOLONG;
	} else {
		if (snprintf(final_rel, sizeof(final_rel), "%s", chosen_leaf) >= (int)sizeof(final_rel))
			return ENAMETOOLONG;
	}

	error = keep_record_file(keep, final_rel, (uint64_t)size, actual_sha);
	if (error != 0)
		return error;

	/* Succeeded: bytes written and queued for final verification. */
	return 0;
}

/*
 * Flushes all staged files, reopens and verifies every file's size and SHA-256,
 * flushes all directories bottom-up, atomically renames the staging tree into
 * its final non-colliding name, and flushes the parent directory.
 *
 * On 0 return, keep is freed and name holds the published directory basename.
 * On any non-zero error, the temporary staging tree is removed before
 * returning and the caller calls ol_keep_abort to free keep.
 */
int
ol_keep_finish(
	struct ol_keep *keep,
	char *name,
	size_t room)
{
	size_t i;
	unsigned char *buf;
	char candidate[512];
	unsigned suffix;
	int renamed;
	int error;

	/* Validates arguments and handle state. */
	if (keep == NULL || keep->cleaned != 0 || name == NULL || room == 0U)
		return EINVAL;
	name[0] = '\0';

	error = keep_check_cancel(keep->cancel);
	if (error != 0) {
		keep_cleanup_temp(keep);
		return error;
	}

	/* Step 1: flushes every staged regular file without following symlinks. */
	for (i = 0U; i < keep->file_count; i++) {
		int fd;

		error = keep_check_cancel(keep->cancel);
		if (error != 0) {
			keep_cleanup_temp(keep);
			return error;
		}
		if (KEEP_FAIL_HOOK("finish_fsync_file") != 0) {
			keep_cleanup_temp(keep);
			return ENOSPC;
		}
		fd = -1;
		error = keep_open_rel_file(keep->dir_fd, keep->files[i].rel_path, O_RDONLY, &fd);
		if (error != 0) {
			keep_cleanup_temp(keep);
			return error;
		}
		error = keep_fsync_fd(fd);
		if (error == EBADF || error == EINVAL) {
			(void)close(fd);
			fd = -1;
			error = keep_open_rel_file(keep->dir_fd, keep->files[i].rel_path, O_RDWR, &fd);
			if (error == 0)
				error = keep_fsync_fd(fd);
		}
		(void)close(fd);
		if (error != 0) {
			keep_cleanup_temp(keep);
			return error;
		}
	}

	/* Step 2: reopens every file and verifies exact byte size and SHA-256 digest. */
	buf = malloc(KEEP_CHUNK_BYTES);
	if (buf == NULL) {
		keep_cleanup_temp(keep);
		return ENOMEM;
	}
	error = 0;
	for (i = 0U; i < keep->file_count; i++) {
		int fd;
		struct stat st;
		struct keep_sha256 ctx;
		unsigned char actual_sha[32];
		uint64_t total;

		error = keep_check_cancel(keep->cancel);
		if (error != 0)
			break;
		if (KEEP_FAIL_HOOK("finish_verify") != 0) {
			error = EIO;
			break;
		}

		fd = -1;
		error = keep_open_rel_file(keep->dir_fd, keep->files[i].rel_path, O_RDONLY, &fd);
		if (error != 0)
			break;
		if (fstat(fd, &st) != 0) {
			error = errno;
			(void)close(fd);
			break;
		}
		if (!S_ISREG(st.st_mode) || (uint64_t)st.st_size != keep->files[i].size) {
			(void)close(fd);
			error = EIO;
			break;
		}

		keep_sha256_init(&ctx);
		total = 0U;
		for (;;) {
			ssize_t nr;

			error = keep_check_cancel(keep->cancel);
			if (error != 0)
				break;
			nr = read(fd, buf, KEEP_CHUNK_BYTES);
			if (nr < 0) {
				if (errno == EINTR)
					continue;
				error = errno;
				break;
			}
			if (nr == 0)
				break;
			keep_sha256_update(&ctx, buf, (size_t)nr);
			total += (uint64_t)nr;
		}
		(void)close(fd);
		if (error != 0)
			break;

		keep_sha256_final(&ctx, actual_sha);
		if (total != keep->files[i].size || memcmp(actual_sha, keep->files[i].sha256, 32U) != 0) {
			error = EIO;
			break;
		}
	}
	free(buf);
	if (error != 0) {
		keep_cleanup_temp(keep);
		return error;
	}

	/* Step 3: flushes subdirectories bottom-up before flushing the staging root. */
	if (keep->dir_count > 1U)
		qsort(keep->dirs, keep->dir_count, sizeof(keep->dirs[0]), keep_dir_depth_cmp);
	for (i = 0U; i < keep->dir_count; i++) {
		int dfd;

		if (KEEP_FAIL_HOOK("finish_fsync_dir") != 0) {
			keep_cleanup_temp(keep);
			return ENOSPC;
		}
		dfd = -1;
		error = keep_open_rel_file(keep->dir_fd, keep->dirs[i], O_RDONLY | O_DIRECTORY, &dfd);
		if (error != 0) {
			keep_cleanup_temp(keep);
			return error;
		}
		error = keep_fsync_fd(dfd);
		(void)close(dfd);
		if (error != 0) {
			keep_cleanup_temp(keep);
			return error;
		}
	}
	if (KEEP_FAIL_HOOK("finish_fsync_dir") != 0) {
		keep_cleanup_temp(keep);
		return ENOSPC;
	}
	error = keep_fsync_fd(keep->dir_fd);
	if (error != 0) {
		keep_cleanup_temp(keep);
		return error;
	}
	(void)close(keep->dir_fd);
	keep->dir_fd = -1;

	/* Step 4: atomically publishes the directory with RENAME_NOREPLACE, adding " (2)".." (99)" if taken. */
	renamed = 0;
	error = EEXIST;
	for (suffix = 1U; suffix <= KEEP_SUFFIX_MAX; suffix++) {
		int n;

		if (suffix == 1U)
			n = snprintf(candidate, sizeof(candidate), "%s", keep->target_name);
		else
			n = snprintf(candidate, sizeof(candidate), "%s (%u)", keep->target_name, suffix);
		if (n < 0 || (size_t)n >= sizeof(candidate) || (size_t)n >= room) {
			error = ENAMETOOLONG;
			break;
		}

		if (KEEP_FAIL_HOOK("finish_rename") != 0) {
			error = ENOSPC;
			break;
		}

#ifdef RENAME_NOREPLACE
		if (renameat2(keep->parent_fd, keep->tmp_name, keep->parent_fd, candidate, RENAME_NOREPLACE) == 0) {
			renamed = 1;
			error = 0;
			break;
		}
		if (errno == EEXIST || errno == ENOTEMPTY)
			continue;
		if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP) {
			error = errno;
			break;
		}
#endif
		{
			struct stat cst;

			if (fstatat(keep->parent_fd, candidate, &cst, AT_SYMLINK_NOFOLLOW) == 0)
				continue;
			if (errno != ENOENT) {
				error = errno;
				break;
			}
			if (renameat(keep->parent_fd, keep->tmp_name, keep->parent_fd, candidate) == 0) {
				renamed = 1;
				error = 0;
				break;
			}
			if (errno == EEXIST || errno == ENOTEMPTY)
				continue;
			error = errno;
			break;
		}
	}

	if (renamed == 0) {
		keep_cleanup_temp(keep);
		return error;
	}

	/* Step 5: flushes parent directory metadata so the published name is durable. */
	if (KEEP_FAIL_HOOK("finish_fsync_parent") != 0)
		error = ENOSPC;
	else
		error = keep_fsync_fd(keep->parent_fd);
	if (error != 0) {
		keep->cleaned = 1;
		return error;
	}

	/* Publishes the chosen basename and frees the handle. */
	(void)snprintf(name, room, "%s", candidate);
	keep->cleaned = 1;
	keep_free_struct(keep);

	/* Succeeded: staging directory verified, published and durable. */
	return 0;
}

/*
 * Removes any remaining temporary staging directory and frees keep.
 */
void
ol_keep_abort(
	struct ol_keep *keep)
{
	/* Ignores a NULL handle safely. */
	if (keep == NULL)
		return;

	/* Removes the staging tree if not yet published or cleaned, then releases memory. */
	keep_cleanup_temp(keep);
	keep_free_struct(keep);
}

/*
 * Registers a byte-progress callback invoked as files or buffers are copied.
 */
void
ol_keep_set_progress(
	struct ol_keep *keep,
	void (*progress)(void *context, uint64_t done, uint64_t total),
	void *context)
{
	/* Ignores a NULL handle safely. */
	if (keep == NULL)
		return;

	/* Stores the progress callback and opaque context. */
	keep->progress = progress;
	keep->progress_context = context;
}

/*
 * Sweeps stale ".<name>.part-<uuid>" staging directories under parent whose
 * modification time is older than 24 hours.
 */
void
ol_keep_sweep(
	const char *parent)
{
	int pfd;
	DIR *dp;
	struct dirent *de;
	time_t now_s;

	/* Ignores missing or non-existent parent directories. */
	if (parent == NULL || parent[0] == '\0')
		return;
	pfd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (pfd < 0)
		return;

	dp = fdopendir(pfd);
	if (dp == NULL) {
		(void)close(pfd);
		return;
	}

	now_s = time(NULL);

	/* Removes only directories matching ".<name>.part-<36-char-uuid>" older than 24 hours. */
	for (;;) {
		const char *marker;
		struct stat st;
		int64_t age;

		de = readdir(dp);
		if (de == NULL)
			break;
		if (de->d_name[0] != '.')
			continue;
		marker = strstr(de->d_name + 1, ".part-");
		if (marker == NULL)
			continue;
		if (keep_valid_uuid(marker + 6, strlen(marker + 6)) == 0)
			continue;
		if (fstatat(dirfd(dp), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
			continue;
		if (!S_ISDIR(st.st_mode))
			continue;
		age = (int64_t)now_s - (int64_t)st.st_mtime;
		if (age > KEEP_SWEEP_AGE_SEC)
			(void)keep_remove_tree_fd(dirfd(dp), de->d_name);
	}

	(void)closedir(dp);
}

/* Rotates a 32-bit word right by bits. */
static uint32_t
keep_rotr32(
	uint32_t value,
	unsigned bits)
{
	return (value >> bits) | (value << (32U - bits));
}

/* Decodes a big-endian 32-bit unsigned integer. */
static uint32_t
keep_get_be32(
	const unsigned char *bytes)
{
	return ((uint32_t)bytes[0] << 24) |
	       ((uint32_t)bytes[1] << 16) |
	       ((uint32_t)bytes[2] << 8) |
	       (uint32_t)bytes[3];
}

/* Encodes a big-endian 32-bit unsigned integer. */
static void
keep_put_be32(
	unsigned char *bytes,
	uint32_t value)
{
	bytes[0] = (unsigned char)(value >> 24);
	bytes[1] = (unsigned char)(value >> 16);
	bytes[2] = (unsigned char)(value >> 8);
	bytes[3] = (unsigned char)value;
}

/* Compresses one 64-byte SHA-256 message block. */
static void
keep_sha256_transform(
	struct keep_sha256 *ctx,
	const unsigned char block[64])
{
	uint32_t w[64];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;
	unsigned i;

	for (i = 0U; i < 16U; i++)
		w[i] = keep_get_be32(block + i * 4U);
	for (; i < 64U; i++) {
		uint32_t s0;
		uint32_t s1;

		s0 = keep_rotr32(w[i - 15U], 7U) ^ keep_rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
		s1 = keep_rotr32(w[i - 2U], 17U) ^ keep_rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];

	for (i = 0U; i < 64U; i++) {
		uint32_t s1;
		uint32_t ch;
		uint32_t temp1;
		uint32_t s0;
		uint32_t maj;
		uint32_t temp2;

		s1 = keep_rotr32(e, 6U) ^ keep_rotr32(e, 11U) ^ keep_rotr32(e, 25U);
		ch = (e & f) ^ (~e & g);
		temp1 = h + s1 + ch + keep_sha256_k[i] + w[i];
		s0 = keep_rotr32(a, 2U) ^ keep_rotr32(a, 13U) ^ keep_rotr32(a, 22U);
		maj = (a & b) ^ (a & c) ^ (b & c);
		temp2 = s0 + maj;

		h = g;
		g = f;
		f = e;
		e = d + temp1;
		d = c;
		c = b;
		b = a;
		a = temp1 + temp2;
	}

	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

/* Initializes SHA-256 hash state. */
static void
keep_sha256_init(
	struct keep_sha256 *ctx)
{
	ctx->state[0] = 0x6a09e667U;
	ctx->state[1] = 0xbb67ae85U;
	ctx->state[2] = 0x3c6ef372U;
	ctx->state[3] = 0xa54ff53aU;
	ctx->state[4] = 0x510e527fU;
	ctx->state[5] = 0x9b05688cU;
	ctx->state[6] = 0x1f83d9abU;
	ctx->state[7] = 0x5be0cd19U;
	ctx->total_bits = 0U;
	ctx->buffered = 0U;
}

/* Feeds len bytes from data into SHA-256 context ctx. */
static void
keep_sha256_update(
	struct keep_sha256 *ctx,
	const void *data,
	size_t len)
{
	const unsigned char *bytes;
	size_t off;

	bytes = (const unsigned char *)data;
	off = 0U;
	ctx->total_bits += (uint64_t)len * 8U;

	if (ctx->buffered > 0U) {
		size_t need;

		need = 64U - ctx->buffered;
		if (len < need) {
			memcpy(ctx->buffer + ctx->buffered, bytes, len);
			ctx->buffered += len;
			return;
		}
		memcpy(ctx->buffer + ctx->buffered, bytes, need);
		keep_sha256_transform(ctx, ctx->buffer);
		ctx->buffered = 0U;
		off += need;
	}

	while (off + 64U <= len) {
		keep_sha256_transform(ctx, bytes + off);
		off += 64U;
	}

	if (off < len) {
		memcpy(ctx->buffer, bytes + off, len - off);
		ctx->buffered = len - off;
	}
}

/* Finalizes SHA-256 context ctx and writes the 32-byte digest to out. */
static void
keep_sha256_final(
	struct keep_sha256 *ctx,
	unsigned char out[32])
{
	unsigned char len_be[8];
	unsigned i;

	keep_put_be32(len_be, (uint32_t)(ctx->total_bits >> 32));
	keep_put_be32(len_be + 4, (uint32_t)(ctx->total_bits & 0xffffffffU));

	ctx->buffer[ctx->buffered++] = 0x80U;
	if (ctx->buffered > 56U) {
		while (ctx->buffered < 64U)
			ctx->buffer[ctx->buffered++] = 0U;
		keep_sha256_transform(ctx, ctx->buffer);
		ctx->buffered = 0U;
	}
	while (ctx->buffered < 56U)
		ctx->buffer[ctx->buffered++] = 0U;
	memcpy(ctx->buffer + 56U, len_be, 8U);
	keep_sha256_transform(ctx, ctx->buffer);

	for (i = 0U; i < 8U; i++)
		keep_put_be32(out + i * 4U, ctx->state[i]);
}

/* Parses a 64-character hex SHA-256 string into 32 raw bytes. */
static int
keep_parse_hex_sha256(
	const char *hex,
	unsigned char out[32])
{
	size_t i;

	if (hex == NULL || strlen(hex) != 64U)
		return EINVAL;

	for (i = 0U; i < 32U; i++) {
		unsigned hi;
		unsigned lo;
		char c0;
		char c1;

		c0 = hex[i * 2U];
		c1 = hex[i * 2U + 1U];
		if (c0 >= '0' && c0 <= '9')
			hi = (unsigned)(c0 - '0');
		else if (c0 >= 'a' && c0 <= 'f')
			hi = (unsigned)(c0 - 'a' + 10);
		else if (c0 >= 'A' && c0 <= 'F')
			hi = (unsigned)(c0 - 'A' + 10);
		else
			return EINVAL;

		if (c1 >= '0' && c1 <= '9')
			lo = (unsigned)(c1 - '0');
		else if (c1 >= 'a' && c1 <= 'f')
			lo = (unsigned)(c1 - 'a' + 10);
		else if (c1 >= 'A' && c1 <= 'F')
			lo = (unsigned)(c1 - 'A' + 10);
		else
			return EINVAL;

		out[i] = (unsigned char)((hi << 4) | lo);
	}
	return 0;
}

/* Checks optional ol_cancel without requiring libonline NET symbols in CORE links. */
static int
keep_check_cancel(
	const struct ol_cancel *cancel)
{
	if (cancel == NULL)
		return 0;
#ifndef PORTABLE_MSVC
	if (ol_cancel_is_set != NULL && ol_cancel_is_set(cancel) != 0)
		return ECANCELED;
#endif
	return 0;
}

/* Generates a random lowercase UUID v4 string. */
static int
keep_gen_uuid(
	char out[37])
{
	unsigned char rnd[16];
	int fd;
	size_t off;

	off = 0U;
	fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		while (off < sizeof(rnd)) {
			ssize_t nr;

			nr = read(fd, rnd + off, sizeof(rnd) - off);
			if (nr <= 0)
				break;
			off += (size_t)nr;
		}
		(void)close(fd);
	}
	if (off < sizeof(rnd)) {
		uint64_t seed;
		size_t i;

		seed = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 16);
		for (i = 0U; i < sizeof(rnd); i++) {
			seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
			rnd[i] = (unsigned char)(seed >> 56);
		}
	}

	rnd[6] = (unsigned char)((rnd[6] & 0x0fU) | 0x40U);
	rnd[8] = (unsigned char)((rnd[8] & 0x3fU) | 0x80U);
	(void)snprintf(out, 37U,
		       "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		       rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7],
		       rnd[8], rnd[9], rnd[10], rnd[11], rnd[12], rnd[13], rnd[14], rnd[15]);
	return 0;
}

/* Validates a 36-character canonical hyphenated UUID string. */
static int
keep_valid_uuid(
	const char *text,
	size_t len)
{
	size_t i;

	if (text == NULL || len != 36U)
		return 0;
	for (i = 0U; i < 36U; i++) {
		char c;

		c = text[i];
		if (i == 8U || i == 13U || i == 18U || i == 23U) {
			if (c != '-')
				return 0;
			continue;
		}
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
			return 0;
	}
	return 1;
}

/* Validates the destination folder name passed to ol_keep_open. */
static int
keep_valid_folder_name(
	const char *name)
{
	const unsigned char *p;
	size_t len;

	if (name == NULL || name[0] == '\0')
		return 0;
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		return 0;
	len = 0U;
	for (p = (const unsigned char *)name; *p != '\0'; p++) {
		if (*p == '/' || *p < 0x20U || *p == 0x7fU)
			return 0;
		len++;
	}
	if (len > 200U)
		return 0;
	return 1;
}

/* Validates a relative path under the staging tree, rejecting empty, '/', '..' and controls. */
static int
keep_validate_rel_path(
	const char *path)
{
	const char *p;
	const char *seg_start;

	if (path == NULL || path[0] == '\0' || path[0] == '/')
		return EINVAL;
	if (strlen(path) >= PATH_MAX)
		return EINVAL;

	seg_start = path;
	for (p = path; ; p++) {
		unsigned char uc;

		uc = (unsigned char)*p;
		if (uc == '\0' || uc == '/') {
			size_t seg_len;

			seg_len = (size_t)(p - seg_start);
			if (seg_len == 0U || seg_len > 255U)
				return EINVAL;
			if (seg_len == 1U && seg_start[0] == '.')
				return EINVAL;
			if (seg_len == 2U && seg_start[0] == '.' && seg_start[1] == '.')
				return EINVAL;
			if (uc == '\0')
				break;
			seg_start = p + 1;
		} else if (uc < 0x20U || uc == 0x7fU) {
			return EINVAL;
		}
	}
	return 0;
}

/* Records a created relative subdirectory once so ol_keep_finish flushes it bottom-up. */
static int
keep_record_dir(
	struct ol_keep *keep,
	const char *rel_dir)
{
	size_t i;
	char *copy;

	if (rel_dir == NULL || rel_dir[0] == '\0')
		return 0;
	for (i = 0U; i < keep->dir_count; i++) {
		if (strcmp(keep->dirs[i], rel_dir) == 0)
			return 0;
	}
	if (keep->dir_count == keep->dir_cap) {
		size_t ncap;
		char **grown;

		ncap = keep->dir_cap == 0U ? 16U : keep->dir_cap * 2U;
		grown = realloc(keep->dirs, ncap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		keep->dirs = grown;
		keep->dir_cap = ncap;
	}
	copy = strdup(rel_dir);
	if (copy == NULL)
		return ENOMEM;
	keep->dirs[keep->dir_count++] = copy;
	return 0;
}

/* Appends a written regular file record to keep->files for finish verification. */
static int
keep_record_file(
	struct ol_keep *keep,
	const char *rel_path,
	uint64_t size,
	const unsigned char sha256[32])
{
	char *copy;

	if (keep->file_count == keep->file_cap) {
		size_t ncap;
		struct keep_file_entry *grown;

		ncap = keep->file_cap == 0U ? 16U : keep->file_cap * 2U;
		grown = realloc(keep->files, ncap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		keep->files = grown;
		keep->file_cap = ncap;
	}
	copy = strdup(rel_path);
	if (copy == NULL)
		return ENOMEM;
	keep->files[keep->file_count].rel_path = copy;
	keep->files[keep->file_count].size = size;
	memcpy(keep->files[keep->file_count].sha256, sha256, 32U);
	keep->file_count++;
	return 0;
}

/* Creates and opens each directory component of rel_dir without following symlinks. */
static int
keep_ensure_dir_chain(
	struct ol_keep *keep,
	const char *rel_dir,
	int *leaf_fd_out)
{
	char accum[PATH_MAX];
	const char *p;
	const char *seg_start;
	int cur_fd;
	int error;

	*leaf_fd_out = -1;
	if (rel_dir == NULL || rel_dir[0] == '\0') {
		*leaf_fd_out = keep->dir_fd;
		return 0;
	}

	cur_fd = dup(keep->dir_fd);
	if (cur_fd < 0)
		return errno;
	(void)fcntl(cur_fd, F_SETFD, FD_CLOEXEC);

	accum[0] = '\0';
	seg_start = rel_dir;
	error = 0;
	for (p = rel_dir; ; p++) {
		if (*p == '/' || *p == '\0') {
			size_t seg_len;
			char seg[256];
			int next_fd;

			seg_len = (size_t)(p - seg_start);
			if (seg_len == 0U || seg_len >= sizeof(seg)) {
				error = EINVAL;
				break;
			}
			memcpy(seg, seg_start, seg_len);
			seg[seg_len] = '\0';

			if (accum[0] == '\0') {
				if (snprintf(accum, sizeof(accum), "%s", seg) >= (int)sizeof(accum)) {
					error = ENAMETOOLONG;
					break;
				}
			} else {
				size_t alen;

				alen = strlen(accum);
				if (alen + 1U + seg_len >= sizeof(accum)) {
					error = ENAMETOOLONG;
					break;
				}
				accum[alen] = '/';
				memcpy(accum + alen + 1U, seg, seg_len + 1U);
			}

			if (mkdirat(cur_fd, seg, 0700) != 0 && errno != EEXIST) {
				error = errno;
				break;
			}
			next_fd = openat(cur_fd, seg, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (next_fd < 0) {
				error = errno;
				break;
			}
			(void)close(cur_fd);
			cur_fd = next_fd;

			error = keep_record_dir(keep, accum);
			if (error != 0)
				break;
			if (*p == '\0')
				break;
			seg_start = p + 1;
		}
	}

	if (error != 0) {
		(void)close(cur_fd);
		return error;
	}

	*leaf_fd_out = cur_fd;
	return 0;
}

/* Splits rel_path into parent dir and leaf name and opens the parent directory. */
static int
keep_open_parent_dir(
	struct ol_keep *keep,
	const char *rel_path,
	char *dir_rel,
	size_t dir_room,
	char *leaf,
	size_t leaf_room,
	int *dir_fd_out)
{
	const char *slash;
	size_t dlen;
	size_t llen;

	slash = strrchr(rel_path, '/');
	if (slash == NULL) {
		dir_rel[0] = '\0';
		if (strlen(rel_path) >= leaf_room)
			return ENAMETOOLONG;
		(void)snprintf(leaf, leaf_room, "%s", rel_path);
		*dir_fd_out = keep->dir_fd;
		return 0;
	}

	dlen = (size_t)(slash - rel_path);
	llen = strlen(slash + 1);
	if (dlen >= dir_room || llen >= leaf_room)
		return ENAMETOOLONG;
	memcpy(dir_rel, rel_path, dlen);
	dir_rel[dlen] = '\0';
	memcpy(leaf, slash + 1, llen + 1U);

	return keep_ensure_dir_chain(keep, dir_rel, dir_fd_out);
}

/* Opens a new mode 0600 file in dir_fd, appending " (2)".." (99)" if leaf exists. */
static int
keep_open_unique_file(
	int dir_fd,
	const char *leaf,
	char *chosen_leaf,
	size_t room,
	int *fd_out)
{
	const char *dot;
	size_t stem_len;
	const char *ext;
	unsigned n;
	int fd;

	dot = strrchr(leaf, '.');
	if (dot != NULL && dot > leaf) {
		stem_len = (size_t)(dot - leaf);
		ext = dot;
	} else {
		stem_len = strlen(leaf);
		ext = "";
	}

	for (n = 1U; n <= KEEP_SUFFIX_MAX; n++) {
		int written;

		if (n == 1U) {
			written = snprintf(chosen_leaf, room, "%s", leaf);
		} else {
			written = snprintf(chosen_leaf,
					   room,
					   "%.*s (%u)%s",
					   (int)stem_len,
					   leaf,
					   n,
					   ext);
		}
		if (written < 0 || (size_t)written >= room || (size_t)written > 255U)
			return ENAMETOOLONG;

		fd = openat(dir_fd, chosen_leaf, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd >= 0) {
			*fd_out = fd;
			return 0;
		}
		if (errno != EEXIST)
			return errno;
	}

	return EEXIST;
}

/* Opens rel_path step-by-step under root_fd with O_NOFOLLOW on every component. */
static int
keep_open_rel_file(
	int root_fd,
	const char *rel_path,
	int flags,
	int *fd_out)
{
	const char *p;
	const char *seg_start;
	int cur_fd;
	int error;

	*fd_out = -1;
	cur_fd = dup(root_fd);
	if (cur_fd < 0)
		return errno;
	(void)fcntl(cur_fd, F_SETFD, FD_CLOEXEC);

	seg_start = rel_path;
	error = 0;
	for (p = rel_path; ; p++) {
		if (*p == '/' || *p == '\0') {
			size_t seg_len;
			char seg[256];
			int next_fd;
			int open_flags;

			seg_len = (size_t)(p - seg_start);
			if (seg_len == 0U || seg_len >= sizeof(seg)) {
				error = EINVAL;
				break;
			}
			memcpy(seg, seg_start, seg_len);
			seg[seg_len] = '\0';

			open_flags = (*p == '\0') ? (flags | O_NOFOLLOW | O_CLOEXEC) : (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			next_fd = openat(cur_fd, seg, open_flags);
			if (next_fd < 0) {
				error = errno;
				break;
			}
			(void)close(cur_fd);
			cur_fd = next_fd;
			if (*p == '\0')
				break;
			seg_start = p + 1;
		}
	}

	if (error != 0) {
		(void)close(cur_fd);
		return error;
	}
	*fd_out = cur_fd;
	return 0;
}

/* Returns 1 if all len bytes in buf are zero. */
static int
keep_is_all_zero(
	const unsigned char *buf,
	size_t len)
{
	size_t i;

	for (i = 0U; i < len; i++) {
		if (buf[i] != 0U)
			return 0;
	}
	return 1;
}

/* Writes all len bytes from buf to fd, retrying on EINTR. */
static int
keep_write_all(
	int fd,
	const unsigned char *buf,
	size_t len)
{
	size_t off;

	off = 0U;
	while (off < len) {
		ssize_t nw;

		nw = write(fd, buf + off, len - off);
		if (nw < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		off += (size_t)nw;
	}
	return 0;
}

/* Sorts relative directory paths deepest-first (longest string first) for bottom-up fsync. */
static int
keep_dir_depth_cmp(
	const void *left,
	const void *right)
{
	const char *a;
	const char *b;
	size_t la;
	size_t lb;

	a = *(const char *const *)left;
	b = *(const char *const *)right;
	la = strlen(a);
	lb = strlen(b);
	if (la > lb)
		return -1;
	if (la < lb)
		return 1;
	return strcmp(b, a);
}

/* Flushes fd to disk, retrying EINTR. */
static int
keep_fsync_fd(
	int fd)
{
	for (;;) {
		if (fsync(fd) == 0)
			return 0;
		if (errno != EINTR)
			return errno;
	}
}

/* Recursively unlinks directory name inside parent_fd without following symlinks. */
static int
keep_remove_tree_fd(
	int parent_fd,
	const char *name)
{
	int dfd;
	DIR *dp;
	struct dirent *de;
	int first_err;

	dfd = openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dfd < 0) {
		if (errno == ENOTDIR || errno == ELOOP) {
			if (unlinkat(parent_fd, name, 0) == 0 || errno == ENOENT)
				return 0;
			return errno;
		}
		return errno == ENOENT ? 0 : errno;
	}

	dp = fdopendir(dfd);
	if (dp == NULL) {
		int err;

		err = errno;
		(void)close(dfd);
		return err;
	}

	first_err = 0;
	for (;;) {
		struct stat st;

		de = readdir(dp);
		if (de == NULL)
			break;
		if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
			continue;
		if (fstatat(dirfd(dp), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
			if (first_err == 0 && errno != ENOENT)
				first_err = errno;
			continue;
		}
		if (S_ISDIR(st.st_mode)) {
			int sub_err;

			sub_err = keep_remove_tree_fd(dirfd(dp), de->d_name);
			if (first_err == 0 && sub_err != 0)
				first_err = sub_err;
		} else {
			if (unlinkat(dirfd(dp), de->d_name, 0) != 0 && errno != ENOENT && first_err == 0)
				first_err = errno;
		}
	}

	(void)closedir(dp);
	if (unlinkat(parent_fd, name, AT_REMOVEDIR) != 0 && errno != ENOENT && first_err == 0)
		first_err = errno;
	return first_err;
}

/* Removes the temporary staging directory when keep has not been published yet. */
static void
keep_cleanup_temp(
	struct ol_keep *keep)
{
	if (keep == NULL || keep->cleaned != 0)
		return;
	if (keep->dir_fd >= 0) {
		(void)close(keep->dir_fd);
		keep->dir_fd = -1;
	}
	if (keep->parent_fd >= 0 && keep->tmp_name != NULL)
		(void)keep_remove_tree_fd(keep->parent_fd, keep->tmp_name);
	keep->cleaned = 1;
}

/* Frees all resources owned by keep without modifying filesystem state. */
static void
keep_free_struct(
	struct ol_keep *keep)
{
	size_t i;

	if (keep == NULL)
		return;
	if (keep->dir_fd >= 0)
		(void)close(keep->dir_fd);
	if (keep->parent_fd >= 0)
		(void)close(keep->parent_fd);
	free(keep->tmp_name);
	free(keep->target_name);
	for (i = 0U; i < keep->file_count; i++)
		free(keep->files[i].rel_path);
	free(keep->files);
	for (i = 0U; i < keep->dir_count; i++)
		free(keep->dirs[i]);
	free(keep->dirs);
	free(keep);
}

/* Notifies optional byte-progress observer. */
static void
keep_report_progress(
	struct ol_keep *keep)
{
	if (keep->progress != NULL)
		keep->progress(keep->progress_context, keep->done_bytes, keep->expected_bytes);
}
