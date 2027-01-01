/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exercises overlay_sync_mount() when the upper layer has stopped taking
 * writes, together with the unchanged per-file and directory fsync paths.
 *
 * The kernel source src/kern/fs/overlayfs.c (or OVERLAY_SOURCE when a
 * mutation run overrides it) is included directly so overlay_sync_mount(),
 * overlay_regular_fsync(), and overlay_directory_fsync() run as built.
 * Only file_fsync(), file_fsync_backend(), mount_sync_backend(), and the
 * minimal lock/path helpers needed for directory fsync are provided here.
 *
 * Build and run with tests/overlayfs-sync-stopped-host-test.sh.
 * The last line is "overlayfs-sync-stopped-host-test: PASS".
 */

#ifndef OVERLAY_SOURCE
#define OVERLAY_SOURCE "src/kern/fs/overlayfs.c"
#endif
#include OVERLAY_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			fflush(NULL);					\
			abort();					\
		}							\
	} while (0)

#define EVENT_MAX 16U

enum sync_event_kind {
	EVENT_JOURNAL = 1,
	EVENT_UPPER = 2,
	EVENT_REAL_BACKEND = 3,
};

struct sync_fixture {
	struct mount overlay_mount;
	struct mount upper_mount;
	struct overlay_mount_state state;
	struct file journal_file;
	struct file real_file;
	struct file regular_file;
	struct file dir_file;
	struct overlay_file_info regular_info;
	struct overlay_inode_slot dir_slot;
	struct inode regular_inode;
};

static struct sync_fixture *active_fixture;

/* Configured responses for the stubbed journal fsync and upper mount sync. */
static int journal_errors[EVENT_MAX];
static unsigned journal_error_count;
static unsigned journal_error_pos;

static int upper_errors[EVENT_MAX];
static unsigned upper_error_count;
static unsigned upper_error_pos;

static int real_backend_error;

/* Ordered log of stub invocations within one check. */
static enum sync_event_kind events[EVENT_MAX];
static unsigned event_count;

/* Forward declarations. */
static void fixture_reset(struct sync_fixture *fixture);
static void reset_events(void);
static void set_journal_sequence(const int *errors, unsigned count);
static void set_upper_sequence(const int *errors, unsigned count);
static void test_upper_eio_then_zero(void);
static void test_upper_erofs_then_zero(void);
static void test_upper_already_zero(void);
static void test_upper_transient_enomem(void);
static void test_healthy_order(void);
static void test_journal_eio_stops_before_upper(void);
static void test_read_only_overlay(void);
static void test_storage_is_the_upper_disk(void);
static void test_regular_and_directory_fsync_keep_erofs(void);

/* Stubs for kernel helpers reached by the tested overlayfs paths. */
static void
unexpected_call(
	const char *name)
{
	printf("FAIL: unexpected call to %s\n", name);
	fflush(NULL);
	abort();
}

void *kern_calloc(size_t n, size_t size) { (void)n; (void)size; unexpected_call(__func__); return NULL; }
void kern_free(void *ptr) { (void)ptr; unexpected_call(__func__); }
int mutex_init(struct mutex *lock, enum lock_rank rank, const char *name) { (void)lock; (void)rank; (void)name; unexpected_call(__func__); return 0; }
int mount_statvfs(struct mount *mountp, struct statvfs *result) { (void)mountp; (void)result; unexpected_call(__func__); return 0; }
ssize_t file_pread(struct file *file, void *buf, size_t len, off_t off) { (void)file; (void)buf; (void)len; (void)off; unexpected_call(__func__); return -EIO; }
int inode_lookup(struct inode *dir, const struct componentname *name, struct inode **out) { (void)dir; (void)name; (void)out; unexpected_call(__func__); return ENOENT; }
void inode_release(struct inode *inode) { (void)inode; unexpected_call(__func__); }
void inode_free(struct inode *inode) { (void)inode; unexpected_call(__func__); }
int inode_get(struct mount *mountp, ino_t ino, struct inode **out) { (void)mountp; (void)ino; (void)out; unexpected_call(__func__); return ENOENT; }
int inode_alloc(struct mount *mountp, struct inode **out) { (void)mountp; (void)out; unexpected_call(__func__); return ENOMEM; }
void inode_set_number(struct inode *inode, ino_t ino) { (void)inode; (void)ino; unexpected_call(__func__); }

void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;
}

void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
}

void
path_init(
	struct path *path)
{
	path->p_mount = NULL;
	path->p_inode = NULL;
}

void
path_set(
	struct path *path,
	struct mount *mountp,
	struct inode *inode)
{
	path->p_mount = mountp;
	path->p_inode = inode;
}

void
path_release(
	struct path *path)
{
	path_init(path);
}

int
file_open_resolved_caller(
	const struct path *resolved,
	int flags,
	struct file **result)
{
	(void)resolved;
	(void)flags;
	(void)result;
	return EIO;
}

int
file_close(
	struct file *file)
{
	(void)file;
	return 0;
}

int
file_fsync(
	struct file *file)
{
	int error;

	CHECK(active_fixture != NULL);
	CHECK(file == &active_fixture->journal_file);
	CHECK(event_count < EVENT_MAX);
	events[event_count++] = EVENT_JOURNAL;

	if (journal_error_count == 0)
		return 0;
	if (journal_error_pos < journal_error_count)
		error = journal_errors[journal_error_pos++];
	else
		error = journal_errors[journal_error_count - 1U];
	return error;
}

int
file_fsync_backend(
	struct file *file)
{
	CHECK(active_fixture != NULL);
	CHECK(file == &active_fixture->real_file);
	CHECK(event_count < EVENT_MAX);
	events[event_count++] = EVENT_REAL_BACKEND;
	return real_backend_error;
}

int
mount_sync_backend(
	struct mount *mountp)
{
	int error;

	CHECK(active_fixture != NULL);
	if (mountp == &active_fixture->overlay_mount)
		return overlay_sync_mount(mountp);
	CHECK(mountp == &active_fixture->upper_mount);
	CHECK(event_count < EVENT_MAX);
	events[event_count++] = EVENT_UPPER;

	if (upper_error_count == 0)
		return 0;
	if (upper_error_pos < upper_error_count)
		error = upper_errors[upper_error_pos++];
	else
		error = upper_errors[upper_error_count - 1U];
	return error;
}

/*
 * Runs all overlayfs stopped-upper sync scenarios.
 */
int
main(
	void)
{
	test_upper_eio_then_zero();
	test_upper_erofs_then_zero();
	test_upper_already_zero();
	test_upper_transient_enomem();
	test_healthy_order();
	test_journal_eio_stops_before_upper();
	test_read_only_overlay();
	test_storage_is_the_upper_disk();
	test_regular_and_directory_fsync_keep_erofs();

	printf("overlayfs-sync-stopped-host-test: PASS\n");
	return 0;
}

/* Initializes a clean writable overlay fixture with one active journal slot. */
static void
fixture_reset(
	struct sync_fixture *fixture)
{
	memset(fixture, 0, sizeof(*fixture));
	fixture->state.owner = &fixture->overlay_mount;
	fixture->state.flags = OVERLAY_READ_WRITE;
	fixture->state.upper_root.p_mount = &fixture->upper_mount;
	fixture->state.active_slot = 0;
	fixture->state.journal[0] = &fixture->journal_file;
	fixture->overlay_mount.m_data = &fixture->state;

	fixture->regular_inode.i_mount = &fixture->overlay_mount;
	fixture->regular_info.real = &fixture->real_file;
	fixture->regular_file.f_inode = &fixture->regular_inode;
	fixture->regular_file.f_data = &fixture->regular_info;

	fixture->dir_slot.used = 1;
	fixture->dir_slot.inode.i_mount = &fixture->overlay_mount;
	fixture->dir_slot.inode.i_type = INODE_DIR;
	fixture->dir_slot.inode.i_data = &fixture->dir_slot.info;
	fixture->dir_file.f_inode = &fixture->dir_slot.inode;
	overlay_inodes = &fixture->dir_slot;

	active_fixture = fixture;
	journal_error_count = 0;
	journal_error_pos = 0;
	upper_error_count = 0;
	upper_error_pos = 0;
	real_backend_error = 0;
	reset_events();
}

/* Clears the recorded call log before a sync call. */
static void
reset_events(
	void)
{
	event_count = 0;
}

/* Sets the sequence of errors returned by journal file_fsync(). */
static void
set_journal_sequence(
	const int *errors,
	unsigned count)
{
	unsigned index;

	CHECK(count <= EVENT_MAX);
	for (index = 0; index < count; index++)
		journal_errors[index] = errors[index];
	journal_error_count = count;
	journal_error_pos = 0;
}

/* Sets the sequence of errors returned by upper mount_sync_backend(). */
static void
set_upper_sequence(
	const int *errors,
	unsigned count)
{
	unsigned index;

	CHECK(count <= EVENT_MAX);
	for (index = 0; index < count; index++)
		upper_errors[index] = errors[index];
	upper_error_count = count;
	upper_error_pos = 0;
}

/* Journal EROFS + upper EIO -> 0 -> 0 yields error -> 0 -> 0. */
static void
test_upper_eio_then_zero(
	void)
{
	struct sync_fixture *fixture;
	static const int jseq[] = { EROFS };
	static const int useq[] = { EIO, 0, 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq, 3U);

	/* First sync reports upper's EIO and marks the loss as told. */
	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == EIO);
	CHECK(event_count == 2U);
	CHECK(events[0] == EVENT_JOURNAL && events[1] == EVENT_UPPER);

	/* Second sync proceeds to upper (which returns 0) and succeeds. */
	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);
	CHECK(events[0] == EVENT_JOURNAL && events[1] == EVENT_UPPER);

	/* Third sync continues to succeed. */
	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);
	CHECK(events[0] == EVENT_JOURNAL && events[1] == EVENT_UPPER);

	free(fixture);
}

/* Journal EROFS + upper EROFS -> 0 yields EROFS -> 0. */
static void
test_upper_erofs_then_zero(
	void)
{
	struct sync_fixture *fixture;
	static const int jseq[] = { EROFS };
	static const int useq[] = { EROFS, 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq, 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == EROFS);
	CHECK(event_count == 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);

	free(fixture);
}

/* Journal EROFS + upper already 0 yields EIO once, then 0. */
static void
test_upper_already_zero(
	void)
{
	struct sync_fixture *fixture;
	static const int jseq[] = { EROFS };
	static const int useq[] = { 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq, 1U);

	/* First sync reports EIO for the journal's own loss. */
	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == EIO);
	CHECK(event_count == 2U);
	CHECK(events[0] == EVENT_JOURNAL && events[1] == EVENT_UPPER);

	/* Second and third syncs succeed. */
	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);

	free(fixture);
}

/* Upper transient ENOMEM does not mark loss_told; the next sync still tells once. */
static void
test_upper_transient_enomem(
	void)
{
	struct sync_fixture *fixture;
	static const int jseq[] = { EROFS };
	static const int useq_zero[] = { ENOMEM, 0, 0 };
	static const int useq_eio[] = { ENOMEM, EIO, 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);

	/* ENOMEM followed by upper 0 -> returns ENOMEM, then EIO, then 0. */
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq_zero, 3U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == ENOMEM);
	CHECK(event_count == 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == EIO);
	CHECK(event_count == 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);

	/* ENOMEM followed by upper EIO -> returns ENOMEM, then EIO, then 0. */
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq_eio, 3U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == ENOMEM);
	CHECK(event_count == 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == EIO);
	CHECK(event_count == 2U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);

	free(fixture);
}

/* Healthy overlay syncs journal once and then upper once, returning 0. */
static void
test_healthy_order(
	void)
{
	struct sync_fixture *fixture;
	static const int ok[] = { 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	set_journal_sequence(ok, 1U);
	set_upper_sequence(ok, 1U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 2U);
	CHECK(events[0] == EVENT_JOURNAL && events[1] == EVENT_UPPER);

	free(fixture);
}

/* Journal EIO returns EIO directly without calling upper mount sync. */
static void
test_journal_eio_stops_before_upper(
	void)
{
	struct sync_fixture *fixture;
	static const int jseq[] = { EIO };
	static const int useq[] = { 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq, 1U);

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == EIO);
	CHECK(event_count == 1U);
	CHECK(events[0] == EVENT_JOURNAL);

	free(fixture);
}

/* Read-only overlay succeeds without touching journal or upper mount. */
static void
test_read_only_overlay(
	void)
{
	struct sync_fixture *fixture;

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	fixture->state.flags = OVERLAY_READ_ONLY;

	reset_events();
	CHECK(overlay_sync_mount(&fixture->overlay_mount) == 0);
	CHECK(event_count == 0U);

	free(fixture);
}

/* The disk the overlay's files are written to is the upper layer's, if it has one. */
static void
test_storage_is_the_upper_disk(
	void)
{
	static struct disk upper_disk;
	struct sync_fixture *fixture;

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);

	/* An upper layer in memory has no disk. */
	CHECK(overlay_filesystem_type.storage(&fixture->overlay_mount) == NULL);

	/* An upper layer on a disk names it. */
	fixture->upper_mount.m_disk = &upper_disk;
	CHECK(overlay_filesystem_type.storage(&fixture->overlay_mount) == &upper_disk);

	/* A read-only overlay writes to none. */
	fixture->state.flags = OVERLAY_READ_ONLY;
	CHECK(overlay_filesystem_type.storage(&fixture->overlay_mount) == NULL);

	/* Neither does one that is not set up. */
	fixture->overlay_mount.m_data = NULL;
	CHECK(overlay_filesystem_type.storage(&fixture->overlay_mount) == NULL);

	free(fixture);
}

/* Regular-file and directory fsync keep returning EROFS on a stopped upper layer. */
static void
test_regular_and_directory_fsync_keep_erofs(
	void)
{
	struct sync_fixture *fixture;
	static const int jseq[] = { EROFS };
	static const int useq[] = { 0 };

	fixture = calloc(1, sizeof(*fixture));
	CHECK(fixture != NULL);
	fixture_reset(fixture);
	set_journal_sequence(jseq, 1U);
	set_upper_sequence(useq, 1U);
	real_backend_error = EROFS;

	/* Regular file fsync keeps returning EROFS on repeated calls. */
	reset_events();
	CHECK(overlay_regular_fsync(&fixture->regular_file) == EROFS);
	CHECK(event_count == 1U && events[0] == EVENT_REAL_BACKEND);

	reset_events();
	CHECK(overlay_regular_fsync(&fixture->regular_file) == EROFS);
	CHECK(event_count == 1U && events[0] == EVENT_REAL_BACKEND);

	/* Directory fsync keeps returning EROFS from the journal on repeated calls. */
	reset_events();
	CHECK(overlay_directory_fsync(&fixture->dir_file) == EROFS);
	CHECK(event_count == 1U && events[0] == EVENT_JOURNAL);

	reset_events();
	CHECK(overlay_directory_fsync(&fixture->dir_file) == EROFS);
	CHECK(event_count == 1U && events[0] == EVENT_JOURNAL);

	free(fixture);
}
