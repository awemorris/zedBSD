/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef USERLAND_BASE_SYSINST_SYSINST_H
#define USERLAND_BASE_SYSINST_SYSINST_H

#include "../../desktop/installer/admin/release.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The directory the base system is under: the running system's root.  A test
 * build replaces it with a scratch tree, by this macro or, when it defines
 * SYSINST_TEST_ENV, by the environment variable SYSINST_ROOT; it then has the
 * package commands work under that tree too.
 */
#ifndef SYSINST_ROOT
#define SYSINST_ROOT		"/"
#endif

#define SYSINST_DB_DIR		"/var/db/sysinst"
#define SYSINST_VERSION_FILE	SYSINST_DB_DIR "/version"
#define SYSINST_WORK_DIR	SYSINST_DB_DIR "/work"
#define SYSINST_STAGE_DIR	SYSINST_WORK_DIR "/stage"
#define SYSINST_STAGE_TREE	SYSINST_STAGE_DIR "/tree"
#define SYSINST_JOURNAL_FILE	SYSINST_WORK_DIR "/journal"
#define SYSINST_LOCK_FILE	"/run/sysinst.lock"

/*
 * The records of the base system, relative to its root: the root file system's
 * (the version file), the kernel's and the previous kernel's, the boot loader's
 * (the release it was last brought to), and the cache of the releases'
 * description.
 */
#define SYSINST_VERSION_REL	"var/db/sysinst/version"
#define SYSINST_KERNEL_REL	"var/db/sysinst/kernel"
#define SYSINST_KERNEL_OLD_REL	"var/db/sysinst/kernel.old"
#define SYSINST_KERNEL_UNBOOTED_REL	"var/db/sysinst/kernel-unbooted"
#define SYSINST_LOADER_REL	"var/db/sysinst/loader"
#define SYSINST_RELEASES_REL	"var/db/sysinst/releases.json"
#define SYSINST_LOCK_REL	"run/sysinst.lock"

#define SYSINST_INSTALLER_DIR	"/var/db/installer"
#define SYSINST_UNITS_FILE	SYSINST_INSTALLER_DIR "/units"

#define SYSINST_BASE_PKG	"base-system"

/*
 * The list of files that moved to another directory (old path, new path), the
 * list of stock versions of configuration files that name them (path,
 * checksum), the list of files and directories that earlier releases had and
 * this one does not (path, checksum or link target), and the checksum of the
 * three lists that the last complete pass of prune-moved read.
 */
#define SYSINST_MOVED_LIST	"/usr/share/zedbsd/moved-paths"
#define SYSINST_MOVED_CONFIGS	"/usr/share/zedbsd/moved-configs"
#define SYSINST_REMOVED_LIST	"/usr/share/zedbsd/removed-files"
#define SYSINST_OBSOLETE_LIST	"/usr/share/zedbsd/obsolete-files"
#define SYSINST_MOVED_STAMP	SYSINST_DB_DIR "/moved-paths.sha256"

/* Recorded system version (from /var/db/sysinst/version). */
struct su_version {
	char tag[128];
	char published[32];
	uint64_t mtime;
	int prerelease;
	char arch[32];
	char kernel_sha256[65];
};

/* How one pass of prune-moved runs. */
struct su_prune_options {
	const char *root;	/* the system's root directory; "" for the running system */
	int dry_run;		/* print what would be removed and remove nothing */
	int quiet;		/* print nothing on standard output for a removal */
	int force;		/* scan even when the list is the one of the last pass */
	int boot;		/* the pass of the boot service: errors only go to the system log */
};

/* Path update class. */
enum su_path_class {
	SU_CLASS_PRESERVE = 0,	/* Never overwrite user/runtime data */
	SU_CLASS_USERLAND,	/* Replace unconditionally */
	SU_CLASS_SYSTEM_ETC,	/* System-managed /etc file (replace, keep .bak) */
	SU_CLASS_CONFIG_ETC	/* User-editable /etc file (replace if unmodified, else .etc-new) */
};

/* Atomic switch operation kinds. */
enum su_op_kind {
	SU_OP_MKDIR = 0,
	SU_OP_RENAME,
	SU_OP_RENAME_ETC_NEW,
	SU_OP_UNLINK,
	SU_OP_RMDIR,
	SU_OP_CHMOD
};

struct su_op {
	enum su_op_kind kind;
	char src[512];
	char dst[512];
	uint32_t mode;
};

/* The exit values, which the usage text and sysinst(8) give. */
#define SU_EXIT_OK		0
#define SU_EXIT_FAIL		1
#define SU_EXIT_USAGE		2
#define SU_EXIT_PARTIAL		3
#define SU_EXIT_BUSY		4

/* main.c */
int su_become_root(void);
int su_take_lock(void);

/* usage.c */
void sysinst_usage(void);

/* prune.c */
int su_prune_moved(const struct su_prune_options *options);
int su_prune_obsolete(const struct su_prune_options *options);
int su_prune_main(int argc, char **argv);

/* version.c */
int su_version_read(int root_fd, const char *rel_path, struct su_version *out);
int su_version_write(int root_fd, const char *rel_path, const struct su_version *ver);
int su_version_compare(const struct su_version *a, const struct su_version *b);

/* classify.c */
enum su_path_class su_classify_path(const char *rel_path);
uint32_t su_required_directory_mode(const char *rel_path);
int su_required_dirs_make(int root_fd);
int su_classify_etc_modified(int root_fd, const char *rel_path, const uint8_t recorded_sha[32]);

/* records.c */
int su_records_sha256_file(int dir_fd, const char *rel_path, uint8_t out[32]);
void su_records_hex(const uint8_t sha[32], char out[65]);
int su_records_read_unit_version(int root_fd, const char *unit_name, char *ver_out, size_t cap);
int su_records_write_unit_version(int root_fd, const char *unit_name, const char *ver);

/*
 * kernel.c: the kernel file, its backup, and the mark of a kernel that has not
 * been started yet.
 *
 * The mark holds the kernel's SHA-256 and the build identification the kernel
 * reports as kern.osversion (empty when it could not be found in the file).
 */
#define SU_KERNEL_ID_MAX	256U

struct su_kernel_mark {
	char sha256[65];
	char build_id[SU_KERNEL_ID_MAX];
};

int su_kernel_apply(int root_fd, const char *new_kernel_rel, int keep_previous, int *replaced);
int su_kernel_swap_previous(int root_fd);
int su_kernel_build_id(int root_fd, const char *rel, char *id, size_t size);
int su_kernel_running_id(char *id, size_t size);
int su_kernel_mark_read(int root_fd, struct su_kernel_mark *mark);
int su_kernel_mark_write(int root_fd, const char *sha256, const char *build_id);
void su_kernel_mark_clear(int root_fd);
int su_kernel_unbooted(int root_fd);
void su_kernel_check_booted(int root_fd);

/* switch.c */
int su_switch_write_journal(int root_fd, const char *rel_path, const struct su_op *ops, size_t count);
int su_switch_run(int root_fd, const struct su_op *ops, size_t count);
int su_switch_resume(int root_fd, const char *journal_rel);

/* pkgcmd.c: the package commands (install, uninstall, upgrade of a package, search, info, which, verify). */
int pkgcmd_is_command(const char *name);
int pkgcmd_run(const char *root, const char *settings, int argc, char **argv);
int pkgcmd_upgrade_all(int dry_run, unsigned *changed);

/*
 * base.c: the records of the base system, as the commands read them.
 *
 * A part of the base system is "kernel" or "rootfs".  The record of a part
 * says which release it came from; it is trusted only when what it says about
 * the files still holds.
 */
struct su_base_state {
	/* Whether a record that fits the files was found; if not the fields below are empty. */
	int known;

	/* The record's fields. */
	struct su_version version;
};

const char *su_root(void);
const char *su_prune_root(void);
int su_base_is_part(const char *name);
void su_base_read(int root_fd, const char *part, struct su_base_state *state);
int su_base_info(const char *package_root, const char *name, int files);
int su_base_verify(const char *package_root, const char *name);

/*
 * base.c: the release a part of the base system is taken from, and the
 * upgrade of one part (or of both, from the one tarball of an older release).
 *
 * The asset a part is taken from is the part's own tarball of the release
 * (zedbsd-kernel-ARCH.tar, zedbsd-rootfs-ARCH.tar), or, in a release that has
 * none, the tarball of the whole system (zedbsd-system-ARCH.tar), which then
 * has the part's files among the rest.
 */
struct su_base_target {
	/* The release, and its asset that the part is taken from. */
	struct release_asset asset;

	/* Set when the asset is the whole system's tarball, not the part's own. */
	int legacy;
};

int su_base_choose(const char *text, size_t length, const struct release_config *config, const char *part, int nightly,
		   const char *version, struct su_base_target *target, unsigned *offered);

/*
 * What an upgrade of the base system is asked to do: the part ("kernel" or
 * "rootfs"; NULL for both and then the packages), the release (-p: the newest
 * nightly build; with a version, the release of that tag), -f, -n, and the
 * descriptor of the lock the caller holds, which the program that goes on keeps.
 */
struct su_upgrade {
	const char *part;
	int nightly;
	const char *version;
	int force;
	int dry_run;
	int lock_fd;
};

int su_base_upgrade(const struct su_upgrade *request);
int su_base_after(int prune, int packages, int placed, int failed);
int su_defaults_run(int dry_run, unsigned *installed);
void su_base_keep_kernel_record(int root_fd);
int su_kernel_status(void);
int su_kernel_previous(void);

/* sync.c: update, list and the cache of the releases' description. */
const char *su_package_root(const char *given);
int su_root_given(const char *given);
int su_cmd_update(void);
int su_sync_releases(int root_fd, char **text, size_t *length, unsigned *count, int *kept);
int su_kept_releases(int root_fd, char **text, size_t *length);
int su_cmd_list(const char *root, const char *settings, int sync);
int su_cmd_clean(const char *root, const char *settings);
void su_clean_helper(unsigned *removed);

#endif
