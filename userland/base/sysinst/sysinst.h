/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef USERLAND_BASE_SYSINST_SYSINST_H
#define USERLAND_BASE_SYSINST_SYSINST_H

#include <stddef.h>
#include <stdint.h>

#define SYSINST_DB_DIR		"/var/db/sysinst"
#define SYSINST_VERSION_FILE	SYSINST_DB_DIR "/version"
#define SYSINST_WORK_DIR	SYSINST_DB_DIR "/work"
#define SYSINST_STAGE_DIR	SYSINST_WORK_DIR "/stage"
#define SYSINST_STAGE_TREE	SYSINST_STAGE_DIR "/tree"
#define SYSINST_JOURNAL_FILE	SYSINST_WORK_DIR "/journal"
#define SYSINST_LOCK_FILE	"/run/sysinst.lock"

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

/* main.c */
int su_become_root(void);
int su_take_lock(void);

/* prune.c */
int su_prune_moved(const struct su_prune_options *options);
int su_prune_main(int argc, char **argv);

/* version.c */
int su_version_read(int root_fd, const char *rel_path, struct su_version *out);
int su_version_write(int root_fd, const char *rel_path, const struct su_version *ver);
int su_version_compare(const struct su_version *a, const struct su_version *b);

/* classify.c */
enum su_path_class su_classify_path(const char *rel_path);
int su_classify_etc_modified(int root_fd, const char *rel_path, const uint8_t recorded_sha[32]);

/* records.c */
int su_records_sha256_file(int dir_fd, const char *rel_path, uint8_t out[32]);
void su_records_hex(const uint8_t sha[32], char out[65]);
int su_records_read_unit_version(int root_fd, const char *unit_name, char *ver_out, size_t cap);
int su_records_write_unit_version(int root_fd, const char *unit_name, const char *ver);

/* kernel.c */
int su_kernel_apply(int root_fd, const char *new_kernel_rel);
int su_kernel_swap_previous(int root_fd);

/* switch.c */
int su_switch_write_journal(int root_fd, const char *rel_path, const struct su_op *ops, size_t count);
int su_switch_run(int root_fd, const struct su_op *ops, size_t count);
int su_switch_resume(int root_fd, const char *journal_rel);

/* pkgcmd.c: the package commands (install, uninstall, list, search, update, info, which, verify). */
extern const char pkgcmd_usage_text[];
int pkgcmd_is_command(const char *name);
int pkgcmd_run(const char *root, const char *settings, int argc, char **argv);

#endif
