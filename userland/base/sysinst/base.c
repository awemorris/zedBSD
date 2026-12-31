/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records of the base system.
 *
 * The base system has two parts, "kernel" (what is in /boot) and "rootfs"
 * (the rest), and sysinst keeps a record of the release each came from under
 * /var/db/sysinst.  The root file system's record is the version file.  The
 * kernel's is a file of its own and the one of the kernel it replaced; a
 * record is believed only while its SHA-256 of the kernel is that of the file
 * at /boot/vmunix, since a kernel that was put back or swapped by hand no
 * longer came from the release the record names.  The boot loader in the ESP
 * has a record too, of the release it was last brought to, which tells whether
 * it is older than the kernel.
 *
 * "info" and "verify" of the two parts, which the package commands refuse to
 * take as packages, are answered here from these records.
 */

#include "report.h"
#include "sysinst.h"
#include "../common/esp-path.h"
#include "../../desktop/installer/admin/index.h"
#include "../../desktop/installer/admin/payload.h"
#include "../../desktop/installer/admin/unpack.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

/* The program that goes on with an upgrade after the root file system was put in place: the new sysinst. */
#ifndef SYSINST_PROGRAM
#define SYSINST_PROGRAM		"/sbin/sysinst"
#endif

/* The start of the name of the whole system's asset; the parts' assets are named after it. */
#define BASE_SYSTEM_PREFIX	"zedbsd-system-"

/* Where the upgrade stages what it unpacks and what it journals, relative to the base system's root. */
#define BASE_STAGE_TREE_REL	"var/db/sysinst/work/stage/tree"
#define BASE_STAGE_KERNEL_REL	"var/db/sysinst/work/stage/vmunix"
#define BASE_STAGE_LOADER_REL	"var/db/sysinst/work/stage/BOOTX64.EFI"
#define BASE_JOURNAL_REL	"var/db/sysinst/work/journal"

/*
 * Where the loader goes: the ESP, which the kernel publishes at /boot/efi.
 *
 * The installer puts the loader at EFI/BOOT/BOOTX64.EFI, and at
 * EFI/ZEDBSD/BOOTX64.EFI when another system's loader is at the first.  Another
 * system may have written these names in another case, so they are looked for
 * without it.  The mark is what only zedBSD's loader holds (the path of its
 * configuration file), searched for in UTF-16LE.
 */
#define BASE_ESP_REL			"boot/efi"
#define BASE_LOADER_OWN_DIR		"EFI/ZEDBSD"
#define BASE_LOADER_DEFAULT_DIR		"EFI/BOOT"
#define BASE_LOADER_NAME		"BOOTX64.EFI"
#define BASE_LOADER_NEW			"BOOTX64.NEW"
#define BASE_LOADER_MARK		"\\ZEDBSD.CFG"
#define BASE_LOADER_BYTES_MAX		(1024U * 1024U)

/* The copy of the loader that an upgrade replaced, and the name it is written under first. */
#define BASE_LOADER_OLD			"BOOTX64.OLD"
#define BASE_LOADER_OLD_NEW		"BOOTX64.TMP"

/* The longest path of a file in the helper's directory. */
#define BASE_PATH_MAX		512U

/*
 * The operations an upgrade of the root file system will run to put the
 * unpacked units in their places.
 *
 * It is filled while the units are unpacked into the stage's tree and is
 * handed to the switch once all of them are; nothing of the system is changed
 * before that.
 */
struct base_stage {
	/* The base system's root, which the operations are relative to. */
	int root_fd;

	/* The operations, in the order they run. */
	struct su_op *ops;
	size_t count;
	size_t capacity;
};

/* The parts an upgrade may take, in the order they are chosen (the root file system is put in place first). */
#define BASE_JOB_KERNEL		0
#define BASE_JOB_ROOTFS		1
#define BASE_JOB_COUNT		2

/*
 * One part of the base system in an upgrade: the release it is taken from, what
 * is known of it now, and the tarball that has it once that is fetched.
 *
 * A tarball of the whole system serves both parts; the second part then shares
 * the first's, which only the first frees.
 */
struct base_job {
	/* "kernel" or "rootfs". */
	const char *part;

	/* The release and the asset the part is taken from. */
	struct su_base_target target;

	/* The part's record, when the part is at a release. */
	struct su_base_state state;

	/* Whether the part is to be upgraded. */
	int wanted;

	/* Whether the tarball is the other part's. */
	int shared;

	/* The path of the downloaded tarball, and the tarball read. */
	char tarball[BASE_PATH_MAX];
	struct base_tarball *loaded;
};

/*
 * A downloaded tarball, read: its members, and the index it carries.
 *
 * It is large, so it is allocated, and it lives for one upgrade of one part.
 */
struct base_tarball {
	struct payload payload;
	struct installer_index index;
	char text[INDEX_BYTES_MAX + 1U];
};

/*
 * Whether there is a loader in the ESP that can be replaced, and what became of
 * it, as the step that puts the loader in place tells its caller.
 */
enum base_loader_outcome {
	BASE_LOADER_CURRENT,	/* nothing had to be done */
	BASE_LOADER_REPLACED,	/* the new one is in place */
	BASE_LOADER_NO_ESP,	/* there is no /boot/efi */
	BASE_LOADER_ABSENT	/* none there, or not zedBSD's */
};

/*
 * The names of the loader and of the files beside it, as they are in the ESP.
 *
 * base_find_loader() fills it, and it lives while the loader is replaced; a
 * file that is not there yet has the name it is to be given.
 */
struct base_loader_names {
	char path[BASE_PATH_MAX];	/* the loader, from the ESP's root */
	char loader[16];
	char added[16];			/* BASE_LOADER_NEW */
	char old[16];			/* BASE_LOADER_OLD */
	char old_added[16];		/* BASE_LOADER_OLD_NEW */
};

static int base_is_running_system(const char *package_root);
static int base_record_matches(int root_fd, const char *record, const char *digest, struct su_version *version);
static int base_kernel_digest(int root_fd, char digest[65]);
static void base_print_record(const char *part, const struct su_base_state *state);
static int base_tag_listed(const struct release_asset *list, unsigned count, const char *tag);
static int base_ensure_dirs(int root_fd);
static int base_clear_directory(int directory_fd);
static void base_clear_stage_tree(int root_fd);
static int base_write_all(int fd, const uint8_t *buffer, size_t length);
static int base_push_op(struct base_stage *stage, enum su_op_kind kind, const char *source, const char *destination, uint32_t mode);
static int base_unpacked_entry(void *context, const char *path, enum unpack_kind kind, uint64_t bytes);
static int base_flush_staged(const struct base_stage *stage);
static int base_flush_file(int root_fd, const char *path);
static int base_stage_units(int root_fd, const char *tarball, const struct base_tarball *loaded, struct base_stage *stage);
static const struct index_boot *base_find_boot(const struct installer_index *index, const char *place, int prefix);
static int base_stage_boot_file(int root_fd, const char *tarball, const struct base_tarball *loaded, const struct index_boot *record, const char *stage_rel, const char *what);
static int base_stage_kernel(int root_fd, const char *tarball, const struct base_tarball *loaded);
static int base_apply_rootfs(int root_fd, const struct base_stage *stage);
static void base_fill_version(const struct release_asset *release, struct su_version *version);
static void base_kernel_digest_hex(int root_fd, char digest[65]);
static int base_part_is_current(int root_fd, const char *part, const struct release_asset *target, int named, struct su_base_state *state);
static int base_select(const struct su_upgrade *request, const struct release_config *config, const char *text, size_t length, int root_fd, struct base_job *job);
static int base_shares_tarball(const struct base_job *jobs, int i);
static void base_plan_parts(const struct base_job *jobs);
static int base_plan(int root_fd, const struct base_job *jobs, int packages);
static void base_tarball_path(const char *name, const char *suffix, char *path, size_t size);
static void base_download_progress(void *context, uint64_t done, uint64_t total);
static int base_prepare(int root_fd, const struct release_config *config, struct base_job *jobs, struct base_stage *stage, int *downloaded);
static void base_release(int root_fd, struct base_job *jobs, struct base_stage *stage, int downloaded);
static int base_root_sync(int root_fd);
static int base_write_out(int root_fd);
static int base_place_rootfs(int root_fd, const struct base_job *job, const struct base_stage *stage);
static int base_place_kernel(int root_fd, const struct base_job *job);
static int base_replace_file(int directory_fd, const char *name, const char *temporary, int root_fd, const char *stage_rel, const uint8_t digest[32]);
static int base_has_loader_mark(int directory_fd, const char *name);
static void base_loader_note(const char *reason);
static int base_file_clusters(int directory_fd, const char *name, uint64_t cluster, uint64_t *clusters);
static int base_keep_loader(int directory_fd, int root_fd, const struct base_loader_names *names, const uint8_t digest[32], const char **reason);
static int base_name_beside(int directory_fd, const char *name, char *found, size_t size);
static int base_find_loader(int root_fd, int *directory_fd, struct base_loader_names *names, enum base_loader_outcome *outcome, const char **reason);
static int base_place_efi_loader(int root_fd, enum base_loader_outcome *outcome);
static int base_place_loader(int root_fd, enum base_loader_outcome *outcome);
static void base_record_loader(int root_fd);
static void base_loader_advice(const char *tag);
static int base_loader_behind(int root_fd, struct release_config *config, struct base_job *job, int *behind);
static int base_follow_loader(int *replaced);
static void base_swap_records(int root_fd);
static int base_hand_over(int lock_fd, int packages, int failed);

/*
 * Names the directory the base system is under: "/" for the running system.
 *
 * A test build points it at a scratch tree, by a compile-time value or, when it
 * is built so, by the environment variable SYSINST_ROOT.
 */
const char *
su_root(
	void)
{
#ifdef SYSINST_TEST_ENV
	const char *environment;

	/* A test names its scratch tree in the environment. */
	environment = getenv("SYSINST_ROOT");
	if (environment != NULL && environment[0] != '\0')
		return environment;
#endif

	/* The running system, or the tree the build names. */
	return SYSINST_ROOT;
}

/*
 * Names the base system's root as the prune pass takes it: "" for the running
 * system, else the directory.
 */
const char *
su_prune_root(
	void)
{
	const char *root;
	int difference;

	/* The running system is the empty root. */
	root = su_root();
	difference = strcmp(root, "/");
	if (difference == 0)
		return "";

	/* A test build's tree. */
	return root;
}

/*
 * Tells whether a name is one of the two parts of the base system.
 */
int
su_base_is_part(
	const char *name)
{
	int difference;

	/* The kernel. */
	difference = strcmp(name, "kernel");
	if (difference == 0)
		return 1;

	/* The root file system. */
	difference = strcmp(name, "rootfs");
	if (difference == 0)
		return 1;

	/* Not a part of the base system. */
	return 0;
}

/*
 * Finds the record of a part of the base system that fits the files.
 *
 * For the root file system that is the version file.  For the kernel it is the
 * first of the kernel's record, the previous kernel's record and the version
 * file whose SHA-256 of the kernel is that of /boot/vmunix; when none is, or
 * the kernel cannot be read, the state is unknown.
 */
void
su_base_read(
	int root_fd,
	const char *part,
	struct su_base_state *state)
{
	char digest[65];
	int difference;
	int error;

	/* Starts with nothing known. */
	memset(state, 0, sizeof(*state));

	/* The root file system's record is the version file as it stands. */
	difference = strcmp(part, "rootfs");
	if (difference == 0) {
		error = su_version_read(root_fd, SYSINST_VERSION_REL, &state->version);
		if (error == 0 && state->version.tag[0] != '\0')
			state->known = 1;
		return;
	}

	/* The kernel's records are believed by the kernel the file is. */
	error = base_kernel_digest(root_fd, digest);
	if (error != 0)
		return;
	if (base_record_matches(root_fd, SYSINST_KERNEL_REL, digest, &state->version)) {
		state->known = 1;
		return;
	}
	if (base_record_matches(root_fd, SYSINST_KERNEL_OLD_REL, digest, &state->version)) {
		state->known = 1;
		return;
	}
	if (base_record_matches(root_fd, SYSINST_VERSION_REL, digest, &state->version)) {
		state->known = 1;
		return;
	}

	/* No record fits: the kernel is not one sysinst put there. */
	memset(state, 0, sizeof(*state));
}

/*
 * Shows a part of the base system the way "info" shows a package.
 *
 * package_root is the root the package commands work under (empty for the
 * running system); a part of another root is not shown.  With files set the files of the part are listed too (the kernel has one;
 * the root file system's files are not listed).  Returns 0 or 1.
 */
int
su_base_info(
	const char *package_root,
	const char *name,
	int files)
{
	struct su_base_state state;
	char digest[65];
	int root_fd;
	int difference;
	int error;

	/* The parts are those of the running system. */
	if (!base_is_running_system(package_root)) {
		fprintf(stderr, "sysinst: %s is a part of the running system; it cannot be shown for another root\n", name);
		return 1;
	}

	/* The root file system has no list of files. */
	difference = strcmp(name, "rootfs");
	if (files && difference == 0) {
		fprintf(stderr, "sysinst: rootfs has no list of files\n");
		return 1;
	}

	/* Opens the base system's root. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(errno));
		return 1;
	}

	/* Reads the record that fits. */
	su_base_read(root_fd, name, &state);

	/* Shows it. */
	base_print_record(name, &state);
	difference = strcmp(name, "kernel");
	if (difference == 0) {
		error = base_kernel_digest(root_fd, digest);
		if (error == 0)
			printf("SHA-256:   %s\n", digest);
		else
			printf("SHA-256:   none (/boot/vmunix cannot be read)\n");
		if (files) {
			printf("\n");
			printf("/boot/vmunix\n");
		}
	}

	/* Closes the root. */
	close(root_fd);

	/* Succeeded: the part is shown. */
	return 0;
}

/*
 * Checks a part of the base system against its record.
 *
 * Only the kernel can be checked: its file's SHA-256 has to be the record's.
 * The root file system has no list of files to check.  Prints the problem and
 * returns 1 when the part does not fit its record or cannot be checked, else
 * 0.
 */
int
su_base_verify(
	const char *package_root,
	const char *name)
{
	struct su_base_state state;
	char digest[65];
	int root_fd;
	int difference;
	int error;

	/* The parts are those of the running system. */
	if (!base_is_running_system(package_root)) {
		fprintf(stderr, "sysinst: %s is a part of the running system; it cannot be checked for another root\n", name);
		return 1;
	}

	/* The root file system has no list of files. */
	difference = strcmp(name, "rootfs");
	if (difference == 0) {
		fprintf(stderr, "sysinst: rootfs has no list of files to check\n");
		return 1;
	}

	/* Opens the base system's root. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(errno));
		return 1;
	}

	/* The kernel has to be there. */
	error = base_kernel_digest(root_fd, digest);
	if (error != 0) {
		printf("/boot/vmunix: %s\n", strerror(error));
		printf("1 problems found\n");
		close(root_fd);
		return 1;
	}

	/* A record that fits it says it is the kernel of a release. */
	su_base_read(root_fd, name, &state);
	close(root_fd);
	if (!state.known) {
		printf("/boot/vmunix: does not match the record of the kernel\n");
		printf("1 problems found\n");
		return 1;
	}

	/* Succeeded: the kernel is the one the record names. */
	return 0;
}

/*
 * Chooses the release a part of the base system is taken from.
 *
 * text is the releases' description.  The part's own asset (kernel or rootfs)
 * is looked for first, and the whole system's in the releases that have no
 * such asset; the releases are walked newest first, the two lists being merged
 * by their date, and the first that fits is the target:
 *
 *   version given    the release of that tag, a nightly build or not
 *   nightly set      the newest nightly build
 *   neither          the newest release that is not a nightly build
 *
 * offered is set to the number of releases that have either asset, nightly
 * builds included, so that the caller tells "no release for this machine" from
 * "none that fits".  Returns 0 with the target, ENOENT when no release fits,
 * EINVAL for a description that is not one, or ENOMEM.
 */
int
su_base_choose(
	const char *text,
	size_t length,
	const struct release_config *config,
	const char *part,
	int nightly,
	const char *version,
	struct su_base_target *target,
	unsigned *offered)
{
	struct release_config asked;
	struct release_asset *own;
	struct release_asset *whole;
	struct release_asset *candidate;
	unsigned own_count;
	unsigned whole_count;
	unsigned own_index;
	unsigned whole_index;
	size_t prefix_length;
	int take_own;
	int listed;
	int matched;
	int difference;
	int error;

	/* The room for the two lists of releases. */
	*offered = 0;
	own = calloc(RELEASE_LIST_MAX, sizeof(*own));
	if (own == NULL)
		return ENOMEM;
	whole = calloc(RELEASE_LIST_MAX, sizeof(*whole));
	if (whole == NULL) {
		free(own);
		return ENOMEM;
	}

	/* The releases that have the part's own asset, named after the system's one; the nightly builds are listed too. */
	own_count = 0;
	prefix_length = strlen(BASE_SYSTEM_PREFIX);
	difference = strncmp(config->asset, BASE_SYSTEM_PREFIX, prefix_length);
	if (difference == 0) {
		asked = *config;
		asked.prereleases = 1;
		snprintf(asked.asset, sizeof(asked.asset), "zedbsd-%s-%s", part, config->asset + prefix_length);
		error = release_list(text, length, &asked, own, RELEASE_LIST_MAX, &own_count);
		if (error != 0) {
			free(own);
			free(whole);
			return error;
		}
	}

	/* The releases that have the whole system's asset. */
	asked = *config;
	asked.prereleases = 1;
	error = release_list(text, length, &asked, whole, RELEASE_LIST_MAX, &whole_count);
	if (error != 0) {
		free(own);
		free(whole);
		return error;
	}

	/* The releases the machine is offered: those of the whole system's list that the part's own list does not name too. */
	*offered = own_count;
	for (whole_index = 0;
	     whole_index < whole_count;
	     whole_index++) {
		listed = base_tag_listed(own, own_count, whole[whole_index].tag);
		if (!listed)
			(*offered)++;
	}

	/* Walks the two lists newest first, the part's own asset before the whole system's when they are of one date. */
	own_index = 0;
	whole_index = 0;
	while (own_index < own_count || whole_index < whole_count) {
		/* Takes the newer of the two next releases. */
		take_own = 0;
		if (whole_index >= whole_count) {
			take_own = 1;
		} else if (own_index < own_count) {
			difference = strcmp(own[own_index].published, whole[whole_index].published);
			if (difference >= 0)
				take_own = 1;
		}
		if (take_own) {
			candidate = &own[own_index];
			own_index++;
		} else {
			candidate = &whole[whole_index];
			whole_index++;

			/* A release that has the part's own asset is taken by that. */
			listed = base_tag_listed(own, own_count, candidate->tag);
			if (listed)
				continue;
		}

		/* Whether the release is the one asked for. */
		matched = 0;
		if (version != NULL) {
			difference = strcmp(candidate->tag, version);
			if (difference == 0)
				matched = 1;
		} else if (nightly) {
			if (candidate->prerelease)
				matched = 1;
		} else {
			if (!candidate->prerelease)
				matched = 1;
		}
		if (!matched)
			continue;

		/* The release is the target. */
		target->asset = *candidate;
		target->legacy = !take_own;
		free(own);
		free(whole);
		return 0;
	}

	/* No release fits. */
	free(own);
	free(whole);
	return ENOENT;
}

/*
 * Upgrades the base system: the kernel and the root file system, and then the
 * packages.
 *
 * request says which part (none for both), which release (the newest that is
 * not a nightly build, the newest nightly build, or the one of a tag) and the
 * options.  The releases are asked for first; a part that is already what the
 * release is, or that no release has for this machine (when both parts are
 * asked for), is left alone.  Everything that is to be put in place is then
 * fetched, checked and staged, and only after that is anything of the system
 * changed, so that a failure up to there leaves it as it was.  The root file
 * system is put in place first, then the kernel (the one it replaces being kept
 * as the old one unless it never started).  When the root file system was put
 * in place the rest (the removal of what the release moved, the packages) is
 * done by the new sysinst that the upgrade brought, started from here; if it
 * cannot be, this one does it.
 *
 * Reports its steps through report.c (sentences for a person, or the lines that
 * other programs read) and the reason of a failure on the standard error.  Returns 0; 1 when
 * the upgrade failed before the system was changed (or only the packages or
 * the boot loader could not be upgraded); 3 when the kernel or the root file
 * system was put in place and a later step failed.
 */
int
su_base_upgrade(
	const struct su_upgrade *request)
{
	struct release_config config;
	struct base_job jobs[BASE_JOB_COUNT];
	struct base_stage stage;
	enum base_loader_outcome outcome;
	unsigned count;
	char *text;
	size_t length;
	int downloaded;
	int placed_rootfs;
	int placed_kernel;
	int failed;
	int packages;
	int wanted;
	int kept;
	int root_fd;
	int status;
	int error;
	int i;

	/* Both parts, kernel first; nothing is wanted yet. */
	memset(jobs, 0, sizeof(jobs));
	jobs[BASE_JOB_KERNEL].part = "kernel";
	jobs[BASE_JOB_ROOTFS].part = "rootfs";
	memset(&stage, 0, sizeof(stage));
	downloaded = 0;
	placed_rootfs = 0;
	placed_kernel = 0;
	failed = 0;

	/* The packages are upgraded after the base system when no part was named. */
	packages = 0;
	if (request->part == NULL)
		packages = 1;

	/* Opens the base system and makes the places the upgrade works in. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		error = errno;
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(error));
		return 1;
	}

	/*
	 * A failure from before the upgrade is told to this descriptor once and
	 * is taken here, where nothing has been changed; a root file system
	 * that fails again takes no upgrade.
	 */
	if (!request->dry_run) {
		error = base_root_sync(root_fd);
		if (error != 0)
			error = base_root_sync(root_fd);
		if (error != 0) {
			fprintf(stderr, "sysinst: the root file system cannot be written: %s\n", strerror(error));
			syslog(LOG_ERR, "sysinst: the root file system cannot be written: %s", strerror(error));
			close(root_fd);
			return 1;
		}
	}
	error = base_ensure_dirs(root_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: cannot create work dirs: %s\n", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Asks for the releases, which are kept for "list". */
	report_step(REPORT_STEP_UPDATE);
	error = payload_settings(&config);
	if (error != 0) {
		fprintf(stderr, "sysinst: %s cannot be read: %s\n", RELEASE_CONFIG, strerror(error));
		close(root_fd);
		return 1;
	}
	error = su_sync_releases(root_fd, &text, &length, &count, &kept);
	if (error != 0) {
		fprintf(stderr, "sysinst: release check failed: %s\n", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Chooses the release of each part that is asked for. */
	wanted = 0;
	status = 0;
	for (i = 0;
	     i < BASE_JOB_COUNT;
	     i++) {
		if (request->part != NULL && strcmp(request->part, jobs[i].part) != 0)
			continue;
		status = base_select(request, &config, text, length, root_fd, &jobs[i]);
		if (status != 0)
			break;
		if (jobs[i].wanted)
			wanted++;
	}
	free(text);
	if (status != 0) {
		close(root_fd);
		report_unchanged();
		return 1;
	}

	/* Stops at the plan when only that was asked. */
	if (request->dry_run) {
		status = base_plan(root_fd, jobs, packages);
		close(root_fd);
		return status;
	}

	/* A person is shown what will change before it is fetched; a program is not (the lines of the plan are -n's). */
	if (wanted > 0 && !report_is_machine()) {
		base_plan_parts(jobs);
		report_plan_end(0);
	}

	/* Fetches, reads and stages what is to be put in place; the system is not changed by it. */
	if (wanted > 0) {
		status = base_prepare(root_fd, &config, jobs, &stage, &downloaded);
		if (status != 0) {
			base_release(root_fd, jobs, &stage, downloaded);
			close(root_fd);
			report_unchanged();
			return 1;
		}
	}

	/*
	 * Puts the root file system in place, then the kernel.  A part that is
	 * in place and could not be written out counts as placed, and ends the
	 * upgrade in part.
	 */
	if (jobs[BASE_JOB_ROOTFS].wanted) {
		status = base_place_rootfs(root_fd, &jobs[BASE_JOB_ROOTFS], &stage);
		if (status == SU_EXIT_PARTIAL) {
			failed = 1;
		} else if (status != 0) {
			base_release(root_fd, jobs, &stage, downloaded);
			close(root_fd);
			return 1;
		}
		placed_rootfs = 1;
	}
	if (jobs[BASE_JOB_KERNEL].wanted && failed) {
		/* A disk that has just failed is not given a new kernel. */
		report_warning("the kernel was not upgraded");
	} else if (jobs[BASE_JOB_KERNEL].wanted) {
		status = base_place_kernel(root_fd, &jobs[BASE_JOB_KERNEL]);
		if (status == SU_EXIT_PARTIAL) {
			report_warning("the loader was not updated");
			placed_kernel = 1;
			failed = 1;
		} else if (status != 0) {
			failed = 1;
		} else {
			placed_kernel = 1;

			/* The loader that comes with the kernel; a failure ends the upgrade in part. */
			status = base_place_loader(root_fd, &outcome);
			if (status != 0) {
				failed = 1;
			} else if (outcome == BASE_LOADER_CURRENT || outcome == BASE_LOADER_REPLACED) {
				/* The loader is the kernel's release's, or the release has none. */
				base_record_loader(root_fd);
			}
		}
	}

	/* What was fetched and staged is not kept. */
	if (wanted > 0)
		base_release(root_fd, jobs, &stage, downloaded);
	close(root_fd);

	/* The new sysinst goes on when the root file system was changed. */
	if (placed_rootfs) {
		status = base_hand_over(request->lock_fd, packages, failed);
		return status;
	}

	/* Otherwise this one goes on: the packages, and the end. */
	status = su_base_after(0, packages, placed_kernel, failed);

	/* Reports how the upgrade ended. */
	return status;
}

/*
 * Does what comes after the root file system was put in place, and ends the
 * upgrade: removes the old copies of the files the release moved (when prune
 * is set), makes the directories the system must have (always), upgrades the
 * packages (when packages is set), brings the boot loader up to the kernel's
 * release, and tells how it ended.  placed says that the kernel or the root file system was put in
 * place, failed that a step after that failed.  Returns the upgrade's exit
 * status: 0; 1 when nothing was put in place and the packages or the boot
 * loader failed; 3 when something was put in place and a step failed.
 */
int
su_base_after(
	int prune,
	int packages,
	int placed,
	int failed)
{
	struct su_prune_options options;
	unsigned changed;
	unsigned defaulted;
	unsigned upgraded;
	enum report_ending ending;
	int packages_failed;
	int replaced;
	int root_fd;
	int status;

	/* Removes the old copies of the files that moved, using the lists that came with the release. */
	if (prune) {
		report_step(REPORT_STEP_PRUNING);
		memset(&options, 0, sizeof(options));
		options.root = su_prune_root();
		options.force = 1;
		options.quiet = !report_is_machine();
		(void)su_prune_moved(&options);
		sync();
	}

	/* Installs the default packages the image has and the system lacks; a failure is told, and the upgrade goes on. */
	changed = 0;
	packages_failed = 0;
	if (prune || packages) {
		report_step(REPORT_STEP_DEFAULTS);
		status = su_defaults_run(0, &defaulted);
		changed += defaulted;
		if (status != 0)
			packages_failed = 1;
		memset(&options, 0, sizeof(options));
		options.root = su_prune_root();
		options.quiet = !report_is_machine();
		(void)su_prune_obsolete(&options);
	}

	/* Makes the directories the system must have; this runs in the new sysinst whichever one put the root file system in place. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(errno));
		report_warning("the directories the system needs were not all made");
	} else {
		if (su_required_dirs_make(root_fd) != 0)
			report_warning("the directories the system needs were not all made");
		close(root_fd);
	}

	/* Upgrades the packages; a failure is told, and the upgrade goes on to its end. */
	if (packages) {
		report_step(REPORT_STEP_PACKAGES);
		status = pkgcmd_upgrade_all(0, &upgraded);
		changed += upgraded;
		if (status != 0) {
			report_warning("the packages were not all upgraded");
			packages_failed = 1;
		}
	}

	/*
	 * Brings up a loader that is older than the kernel, which an upgrade by
	 * an older sysinst or a loader it did not find leaves; a disk that has
	 * just failed is not written.
	 */
	replaced = 0;
	if (!failed) {
		status = base_follow_loader(&replaced);
		if (status != 0)
			failed = 1;
		if (replaced)
			placed = 1;
	}

	/* Tells how it ended. */
	if (placed) {
		ending = REPORT_ENDING_RESTART;
		if (failed || packages_failed)
			ending = REPORT_ENDING_RESTART_PARTIAL;
		report_ending(ending);
	} else if (!failed && !packages_failed && changed > 0U) {
		report_ending(REPORT_ENDING_UPGRADED);
	} else if (!failed && !packages_failed) {
		report_ending(REPORT_ENDING_CURRENT);
	}

	/* A step that failed after the system was changed is "done in part"; before, a failure. */
	if (failed || packages_failed) {
		if (placed)
			return SU_EXIT_PARTIAL;
		return SU_EXIT_FAIL;
	}

	/* Succeeded: the upgrade is complete. */
	return 0;
}

/*
 * Keeps the record of the kernel as the kernel's own file.
 *
 * The root file system's record can say which kernel came with it only until
 * the root file system is upgraded by itself, and a kernel that is put back
 * by "kernel previous" is known by the records that were kept for it.  A
 * kernel with no record that fits has nothing to keep.
 */
void
su_base_keep_kernel_record(
	int root_fd)
{
	struct su_base_state state;
	int error;

	/* The record that fits the kernel. */
	su_base_read(root_fd, "kernel", &state);
	if (!state.known)
		return;

	/* Written as the kernel's own record. */
	error = su_version_write(root_fd, SYSINST_KERNEL_REL, &state.version);
	if (error != 0)
		syslog(LOG_WARNING, "sysinst: the kernel's record cannot be kept: %s", strerror(error));
}

/*
 * Shows the kernels: the one in place and the backup, each with its SHA-256
 * and the release its record names, and whether the one in place has not been
 * started yet.  Returns 0 or 1.
 */
int
su_kernel_status(
	void)
{
	struct su_base_state state;
	struct su_version previous;
	uint8_t sha[32];
	char hex[65];
	const char *version;
	int root_fd;
	int unbooted;
	int error;

	/* The base system. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return 1;

	/* The kernel in place, with the release its record names. */
	error = su_records_sha256_file(root_fd, "boot/vmunix", sha);
	if (error == 0) {
		su_records_hex(sha, hex);
		su_base_read(root_fd, "kernel", &state);
		version = "unknown";
		if (state.known)
			version = state.version.tag;
		printf("current: /boot/vmunix sha256=%s version=%s\n", hex, version);
	}

	/* The backup, whose record is the one that fits it. */
	error = su_records_sha256_file(root_fd, "boot/vmunix.old", sha);
	if (error == 0) {
		su_records_hex(sha, hex);
		version = "unknown";
		if (base_record_matches(root_fd, SYSINST_KERNEL_OLD_REL, hex, &previous))
			version = previous.tag;
		printf("previous: /boot/vmunix.old sha256=%s version=%s\n", hex, version);
	} else {
		printf("previous: none\n");
	}

	/* A kernel that has not started is not the one to rely on. */
	unbooted = su_kernel_unbooted(root_fd);
	if (unbooted)
		printf("unbooted: yes (the kernel in place has not been started yet)\n");
	else
		printf("unbooted: no\n");
	close(root_fd);

	/* Succeeded: the kernels are shown. */
	return 0;
}

/*
 * Goes back to the previous kernel for the next start: exchanges the kernel
 * and its backup with their records, and forgets that the kernel in place has
 * not started (it is one that was started, or one that was chosen).  Returns 0
 * or 1.
 */
int
su_kernel_previous(
	void)
{
	int root_fd;
	int error;

	/* The base system. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return 1;

	/* The kernel in place keeps the record of its own before the files change. */
	su_base_keep_kernel_record(root_fd);

	/* Exchanges the files, then the records. */
	error = su_kernel_swap_previous(root_fd);
	if (error != 0) {
		close(root_fd);
		fprintf(stderr, "sysinst: kernel swap failed: %s\n", strerror(error));
		return 1;
	}
	base_swap_records(root_fd);
	su_kernel_mark_clear(root_fd);
	close(root_fd);

	/* Tells what to do next. */
	printf("Swapped /boot/vmunix with /boot/vmunix.old. Reboot to use it.\n");

	/* Succeeded: the previous kernel starts next. */
	return 0;
}

/*
 * Tells whether the root the package commands work under is the base system's
 * own, as an empty root (or "/") is for the running system.
 */
static int
base_is_running_system(
	const char *package_root)
{
	const char *base;
	int difference;

	/* The base system's root, "/" being the empty root the packages call it. */
	base = su_root();
	difference = strcmp(base, "/");
	if (difference == 0)
		base = "";

	/* The package root is the same directory. */
	difference = strcmp(package_root, base);
	if (difference != 0)
		return 0;

	/* Succeeded: both name the running system. */
	return 1;
}

/*
 * Reads a record file and tells whether its SHA-256 of the kernel is the
 * given one; the record is then in version.
 */
static int
base_record_matches(
	int root_fd,
	const char *record,
	const char *digest,
	struct su_version *version)
{
	struct su_version found;
	int difference;
	int error;

	/* Reads the record; one that is not there says nothing. */
	error = su_version_read(root_fd, record, &found);
	if (error != 0)
		return 0;

	/* It fits when it names the kernel that is there. */
	if (found.kernel_sha256[0] == '\0')
		return 0;
	difference = strcmp(found.kernel_sha256, digest);
	if (difference != 0)
		return 0;

	/* Succeeded: the record is the kernel's. */
	*version = found;
	return 1;
}

/*
 * Takes the SHA-256 of /boot/vmunix as lower-case hexadecimal.  Returns 0 or
 * an errno value.
 */
static int
base_kernel_digest(
	int root_fd,
	char digest[65])
{
	uint8_t sha[32];
	int error;

	/* Reads the kernel file. */
	error = su_records_sha256_file(root_fd, "boot/vmunix", sha);
	if (error != 0)
		return error;

	/* Writes it in hexadecimal. */
	su_records_hex(sha, digest);

	/* Succeeded: the digest is taken. */
	return 0;
}

/* Prints the lines of a part's record, as "info" does for a package. */
static void
base_print_record(
	const char *part,
	const struct su_base_state *state)
{
	/* The part's name. */
	printf("Name:      %s\n", part);

	/* A part with no record that fits is said so. */
	if (!state->known) {
		printf("Version:   unknown\n");
		return;
	}

	/* The release the part came from. */
	printf("Version:   %s\n", state->version.tag);
	if (state->version.published[0] != '\0')
		printf("Published: %s\n", state->version.published);
	if (state->version.prerelease)
		printf("Release:   nightly\n");
	else
		printf("Release:   stable\n");
	if (state->version.arch[0] != '\0')
		printf("Arch:      %s\n", state->version.arch);
}

/*
 * Tells whether a release's tag is among the releases of a list.
 */
static int
base_tag_listed(
	const struct release_asset *list,
	unsigned count,
	const char *tag)
{
	unsigned i;
	int difference;

	/* Compares the tag with each release's. */
	for (i = 0; i < count; i++) {
		difference = strcmp(list[i].tag, tag);
		if (difference == 0)
			return 1;
	}

	/* No release of the list has the tag. */
	return 0;
}

/*
 * Makes the directories the upgrade works in under the base system's root.
 * Returns 0 or an errno value.
 */
static int
base_ensure_dirs(
	int root_fd)
{
	static const char *const directories[] = {
		"run",
		"var",
		"var/db",
		"var/db/sysinst",
		"var/db/sysinst/work",
		"var/db/sysinst/work/stage",
		"var/db/sysinst/work/stage/tree",
		"var/db/installer"
	};
	unsigned i;
	int error;

	/* Each directory, from the top. */
	for (i = 0; i < sizeof(directories) / sizeof(directories[0]); i++) {
		error = mkdirat(root_fd, directories[i], 0755);
		if (error != 0 && errno != EEXIST)
			return errno;
	}

	/* The helper's directory, which only root may enter. */
	error = mkdirat(root_fd, "run/installer-helper", 0700);
	if (error != 0 && errno != EEXIST)
		return errno;

	/* Succeeded: the places are there. */
	return 0;
}

/*
 * Removes everything in a directory, and in the directories under it.
 * Returns 0 or an errno value.
 */
static int
base_clear_directory(
	int directory_fd)
{
	struct dirent *entry;
	struct stat status;
	DIR *directory;
	int duplicate_fd;
	int child_fd;
	int difference;
	int error;

	/* A directory stream of a copy of the descriptor, which the stream closes. */
	duplicate_fd = dup(directory_fd);
	if (duplicate_fd < 0)
		return errno;
	directory = fdopendir(duplicate_fd);
	if (directory == NULL) {
		error = errno;
		close(duplicate_fd);
		return error;
	}

	/* Removes each entry, a directory after what is in it. */
	error = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		difference = strcmp(entry->d_name, ".");
		if (difference == 0)
			continue;
		difference = strcmp(entry->d_name, "..");
		if (difference == 0)
			continue;
		error = fstatat(directory_fd, entry->d_name, &status, AT_SYMLINK_NOFOLLOW);
		if (error != 0) {
			error = errno;
			if (error == ENOENT) {
				error = 0;
				continue;
			}
			break;
		}
		if (S_ISDIR(status.st_mode)) {
			child_fd = openat(directory_fd, entry->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
			if (child_fd < 0) {
				error = errno;
				break;
			}
			error = base_clear_directory(child_fd);
			close(child_fd);
			if (error != 0)
				break;
			error = unlinkat(directory_fd, entry->d_name, AT_REMOVEDIR);
		} else {
			error = unlinkat(directory_fd, entry->d_name, 0);
		}
		if (error != 0) {
			error = errno;
			break;
		}
	}
	closedir(directory);

	/* Reports whether the directory was emptied. */
	return error;
}

/*
 * Empties the stage's tree, which the next staging fills.
 */
static void
base_clear_stage_tree(
	int root_fd)
{
	int tree_fd;
	int error;

	/* The tree, when it is there. */
	tree_fd = openat(root_fd, BASE_STAGE_TREE_REL, O_RDONLY | O_DIRECTORY);
	if (tree_fd < 0)
		return;
	error = base_clear_directory(tree_fd);
	close(tree_fd);
	if (error != 0)
		syslog(LOG_WARNING, "sysinst: the stage cannot be cleared: %s", strerror(error));
}

/*
 * Writes all of a buffer to a file.  Returns 0 or an errno value.
 */
static int
base_write_all(
	int fd,
	const uint8_t *buffer,
	size_t length)
{
	ssize_t written;
	size_t offset;

	/* Writes what is left until all of it is. */
	offset = 0;
	while (offset < length) {
		written = write(fd, buffer + offset, length - offset);
		if (written < 0 && errno == EINTR)
			continue;
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
		offset += (size_t)written;
	}

	/* Succeeded: the buffer is written. */
	return 0;
}

/*
 * Appends an operation to the stage's list.  Returns 0 or an errno value.
 */
static int
base_push_op(
	struct base_stage *stage,
	enum su_op_kind kind,
	const char *source,
	const char *destination,
	uint32_t mode)
{
	struct su_op *grown;
	struct su_op *op;
	size_t capacity;

	/* Makes room for one more. */
	if (stage->count >= stage->capacity) {
		capacity = stage->capacity * 2U;
		if (stage->capacity == 0U)
			capacity = 256U;
		grown = realloc(stage->ops, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		stage->ops = grown;
		stage->capacity = capacity;
	}

	/* Fills it. */
	op = &stage->ops[stage->count];
	stage->count++;
	memset(op, 0, sizeof(*op));
	op->kind = kind;
	op->mode = mode;
	if (source != NULL)
		snprintf(op->src, sizeof(op->src), "%s", source);
	if (destination != NULL)
		snprintf(op->dst, sizeof(op->dst), "%s", destination);

	/* Succeeded: the operation is in the list. */
	return 0;
}

/*
 * Called for each file, directory and link a unit unpacks into the stage's
 * tree: plans where it goes in the system, by the class of its path.  A path of
 * the class that is never overwritten has no operation.
 */
static int
base_unpacked_entry(
	void *context,
	const char *path,
	enum unpack_kind kind,
	uint64_t bytes)
{
	struct base_stage *stage;
	enum su_path_class path_class;
	struct stat status;
	char source[512];
	int error;

	(void)bytes;

	/* The path as it is in the system, relative to its root. */
	stage = context;
	while (*path == '/')
		path++;
	if (path[0] == '\0')
		return 0;

	/* A path that is the system's own to keep is left as it is. */
	path_class = su_classify_path(path);
	if (path_class == SU_CLASS_PRESERVE)
		return 0;

	/* A directory is made. */
	if (kind == UNPACK_DIRECTORY) {
		error = base_push_op(stage, SU_OP_MKDIR, NULL, path, 0755U);
		return error;
	}

	/* Anything else is moved from the stage's tree. */
	snprintf(source, sizeof(source), BASE_STAGE_TREE_REL "/%s", path);

	/* An existing configuration file stays as the administrator left it; the new one is put beside it. */
	if (path_class == SU_CLASS_CONFIG_ETC) {
		error = fstatat(stage->root_fd, path, &status, AT_SYMLINK_NOFOLLOW);
		if (error == 0) {
			error = base_push_op(stage, SU_OP_RENAME_ETC_NEW, source, path, 0U);
			return error;
		}
	}
	error = base_push_op(stage, SU_OP_RENAME, source, path, 0U);

	/* Reports whether the operation is planned. */
	return error;
}

/*
 * Writes the content of the stage's files to the disk, before they are renamed
 * over the ones the system runs with.  One sync() writes them together, which
 * takes less time than one after the other.  It speaks of every file system,
 * though, and tells a failure to one caller only, so each file is then asked
 * for its own answer.  A volume with a journal stops when neither the data nor
 * zeroes can be written in its place, and every file says so then; otherwise a
 * file whose inode has left the cache in between answers 0, and the warning of
 * the sync() is all that tells of it.  Returns 0 or an errno value.
 */
static int
base_flush_staged(
	const struct base_stage *stage)
{
	const struct su_op *op;
	struct stat status;
	size_t index;
	int error;

	/* Everything together; the failure may be another file system's, so it is told and the files decide. */
	errno = 0;
	sync();
	error = errno;
	if (error != 0) {
		fprintf(stderr, "sysinst: a file system could not be written out: %s\n", strerror(error));
		syslog(LOG_WARNING, "sysinst: a file system could not be written out: %s", strerror(error));
	}

	/* Each file that is to be moved into the system; a link has no content. */
	for (index = 0; index < stage->count; index++) {
		op = &stage->ops[index];
		if (op->kind != SU_OP_RENAME && op->kind != SU_OP_RENAME_ETC_NEW)
			continue;
		error = fstatat(stage->root_fd, op->src, &status, AT_SYMLINK_NOFOLLOW);
		if (error != 0)
			return errno;
		if (!S_ISREG(status.st_mode))
			continue;
		error = base_flush_file(stage->root_fd, op->src);
		if (error != 0)
			return error;
	}

	/* Succeeded: the stage is on the disk. */
	return 0;
}

/*
 * Asks a file whether its content is on the disk, and writes what is not.  A
 * file system that has no such request answers that nothing failed.  Returns 0
 * or an errno value.
 */
static int
base_flush_file(
	int root_fd,
	const char *path)
{
	int fd;
	int status;
	int error;

	/* Opens the file; a new descriptor is told of a failure from before it. */
	fd = openat(root_fd, path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return errno;

	/* Its own answer. */
	error = 0;
	status = fsync(fd);
	if (status != 0 && errno != EINVAL && errno != EOPNOTSUPP)
		error = errno;
	close(fd);

	/* Reports whether the content is on the disk. */
	return error;
}

/*
 * Unpacks the units of a tarball into the stage's tree (emptied first), and
 * plans the operations that put them in the system.  A unit the index names
 * and the tarball does not have is passed over.  Returns 0 or an errno value;
 * nothing of the system is changed.
 */
static int
base_stage_units(
	int root_fd,
	const char *tarball,
	const struct base_tarball *loaded,
	struct base_stage *stage)
{
	char member_name[PAYLOAD_NAME_MAX];
	const struct payload_member *member;
	uint8_t *compressed;
	size_t compressed_length;
	uint8_t *archive;
	size_t archive_length;
	uint64_t limit;
	unsigned unit;
	int stage_fd;
	int unit_fd;
	int found;
	int error;

	/* The stage's tree, empty. */
	stage->root_fd = root_fd;
	stage_fd = openat(root_fd, BASE_STAGE_TREE_REL, O_RDONLY | O_DIRECTORY);
	if (stage_fd < 0)
		return errno;
	error = base_clear_directory(stage_fd);
	if (error != 0) {
		close(stage_fd);
		return error;
	}

	/* Unpacks each unit the index names, each checked against the index's SHA-256 before it is inflated. */
	for (unit = 0;
	     unit < loaded->index.unit_count;
	     unit++) {
		snprintf(member_name, sizeof(member_name), "units/%s.tar.gz", loaded->index.unit[unit].name);
		found = payload_find(&loaded->payload, member_name, &member);
		if (found != 0)
			continue;
		limit = loaded->index.unit[unit].bytes + loaded->index.unit[unit].entries * 1024ULL + 4096ULL;
		error = payload_open_from(tarball, &loaded->payload, member_name, member->bytes, &unit_fd);
		if (error != 0)
			break;
		error = unpack_read_whole(unit_fd, member->bytes, loaded->index.unit[unit].sha256, &compressed, &compressed_length);
		close(unit_fd);
		if (error != 0)
			break;
		error = unpack_gunzip(compressed, compressed_length, limit, &archive, &archive_length);
		free(compressed);
		if (error != 0)
			break;
		error = unpack_tar(stage_fd, archive, archive_length, &loaded->index, unit, base_unpacked_entry, stage);
		free(archive);
		if (error != 0)
			break;
	}
	close(stage_fd);
	if (error != 0)
		return error;

	/* The files are on the disk before any of them replaces one of the system. */
	error = base_flush_staged(stage);
	if (error != 0)
		return error;

	/* Succeeded: every unit is staged. */
	return 0;
}

/*
 * Finds the index's record of a boot file by where it goes: the record whose
 * place is exactly the given one, or, with prefix set, begins with it (the
 * loader's place is "esp:" and a path in the ESP).  Returns NULL when the
 * index has none.
 */
static const struct index_boot *
base_find_boot(
	const struct installer_index *index,
	const char *place,
	int prefix)
{
	unsigned slot;
	int difference;

	/* The first record that goes to the place. */
	for (slot = 0;
	     slot < index->boot_count;
	     slot++) {
		if (prefix)
			difference = strncmp(index->boot[slot].place, place, strlen(place));
		else
			difference = strcmp(index->boot[slot].place, place);
		if (difference == 0)
			return &index->boot[slot];
	}

	/* None goes there. */
	return NULL;
}

/*
 * Copies one boot file out of a tarball to a file of the stage, and checks the
 * copy against the index's size and SHA-256.  what names the file in the
 * messages.  Returns 0 or an errno value; the system is not touched, and a
 * copy that does not match is not left.
 */
static int
base_stage_boot_file(
	int root_fd,
	const char *tarball,
	const struct base_tarball *loaded,
	const struct index_boot *record,
	const char *stage_rel,
	const char *what)
{
	char member_name[PAYLOAD_NAME_MAX];
	uint8_t buffer[8192];
	uint8_t digest[32];
	uint64_t remaining;
	size_t chunk;
	ssize_t count;
	int source_fd;
	int stage_fd;
	int difference;
	int error;

	/* The file in the tarball, of the size the index gives. */
	snprintf(member_name, sizeof(member_name), "boot/%s", record->name);
	error = payload_open_from(tarball, &loaded->payload, member_name, record->bytes, &source_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: %s open failed: %s\n", what, strerror(error));
		syslog(LOG_ERR, "sysinst: %s open failed: %s", what, strerror(error));
		return error;
	}

	/* The stage's file for it. */
	stage_fd = openat(root_fd, stage_rel, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (stage_fd < 0) {
		error = errno;
		close(source_fd);
		fprintf(stderr, "sysinst: %s stage open failed: %s\n", what, strerror(error));
		syslog(LOG_ERR, "sysinst: %s stage open failed: %s", what, strerror(error));
		return error;
	}

	/* Copies the file's bytes. */
	error = 0;
	remaining = record->bytes;
	while (remaining > 0U) {
		chunk = sizeof(buffer);
		if (remaining < chunk)
			chunk = (size_t)remaining;
		count = read(source_fd, buffer, chunk);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			error = errno;
			break;
		}
		if (count == 0) {
			error = EIO;
			break;
		}
		error = base_write_all(stage_fd, buffer, (size_t)count);
		if (error != 0)
			break;
		remaining -= (uint64_t)count;
	}
	close(source_fd);
	if (error == 0 && fsync(stage_fd) != 0)
		error = errno;
	close(stage_fd);

	/* The copy is the file the index names. */
	if (error == 0) {
		error = su_records_sha256_file(root_fd, stage_rel, digest);
		if (error == 0) {
			difference = memcmp(digest, record->sha256, sizeof(digest));
			if (difference != 0)
				error = EBADMSG;
		}
	}
	if (error != 0) {
		(void)unlinkat(root_fd, stage_rel, 0);
		fprintf(stderr, "sysinst: %s extract failed: %s\n", what, strerror(error));
		syslog(LOG_ERR, "sysinst: %s extract failed: %s", what, strerror(error));
		return error;
	}

	/* Succeeded: the file is staged. */
	return 0;
}

/*
 * Copies the kernel, and the loader when the tarball has one, out of a
 * tarball to the stage, and checks each copy against the index's size and
 * SHA-256.  The loader is the boot file that goes to the ESP (its place begins
 * with "esp:").  Returns 0 or an errno value; the system's files are not
 * touched.
 */
static int
base_stage_kernel(
	int root_fd,
	const char *tarball,
	const struct base_tarball *loaded)
{
	const struct index_boot *record;
	int error;

	/* The index's record of the kernel: the boot file that goes to /boot/vmunix. */
	record = base_find_boot(&loaded->index, "/boot/vmunix", 0);
	if (record == NULL) {
		fprintf(stderr, "sysinst: the tarball has no kernel\n");
		syslog(LOG_ERR, "sysinst: the tarball has no kernel");
		return ENOENT;
	}
	error = base_stage_boot_file(root_fd, tarball, loaded, record, BASE_STAGE_KERNEL_REL, "kernel");
	if (error != 0)
		return error;

	/* The loader, when the tarball has one (a platform with no ESP has none). */
	record = base_find_boot(&loaded->index, "esp:", 1);
	if (record != NULL) {
		error = base_stage_boot_file(root_fd, tarball, loaded, record, BASE_STAGE_LOADER_REL, "loader");
		if (error != 0)
			return error;
	}

	/* Succeeded: the kernel, and what goes with it, are staged. */
	return 0;
}

/*
 * Puts the staged units in their places: the journal first, so that an
 * interrupted switch is finished by "resume", then the operations.  Returns 0
 * or an errno value.
 */
static int
base_apply_rootfs(
	int root_fd,
	const struct base_stage *stage)
{
	int error;

	/* Writes the journal. */
	error = su_switch_write_journal(root_fd, BASE_JOURNAL_REL, stage->ops, stage->count);
	if (error != 0)
		return error;

	/* Runs the operations. */
	error = su_switch_run(root_fd, stage->ops, stage->count);
	if (error != 0)
		return error;

	/* Succeeded: the units are in their places. */
	return 0;
}

/*
 * Fills a version record with the release's tag, date and nightly mark (the
 * release's own, not the run's -p) and this machine's name.  The SHA-256 of
 * the kernel is left empty.
 */
static void
base_fill_version(
	const struct release_asset *release,
	struct su_version *version)
{
	struct utsname name;
	int error;

	/* The release. */
	memset(version, 0, sizeof(*version));
	snprintf(version->tag, sizeof(version->tag), "%s", release->tag);
	snprintf(version->published, sizeof(version->published), "%s", release->published);
	version->prerelease = release->prerelease;

	/* The machine the release is for. */
	error = uname(&name);
	if (error == 0)
		snprintf(version->arch, sizeof(version->arch), "%.31s", name.machine);
	else
		snprintf(version->arch, sizeof(version->arch), "unknown");
}

/*
 * Gives the SHA-256 of /boot/vmunix as hexadecimal, or an empty string when the
 * kernel cannot be read.
 */
static void
base_kernel_digest_hex(
	int root_fd,
	char digest[65])
{
	int error;

	/* The digest of the kernel file. */
	error = base_kernel_digest(root_fd, digest);
	if (error != 0)
		digest[0] = '\0';
}

/*
 * Tells whether a part of the base system is already what the target is, and
 * gives the part's record in state.  A part with no record that fits counts as
 * old.  The part is the target when the tags are the same; unless the release
 * was named, it also is when it was published after the target (a nightly
 * build above the last release is not an old one, and a plain upgrade never
 * goes back).
 */
static int
base_part_is_current(
	int root_fd,
	const char *part,
	const struct release_asset *target,
	int named,
	struct su_base_state *state)
{
	int difference;

	/* The record that fits the part. */
	su_base_read(root_fd, part, state);
	if (!state->known)
		return 0;

	/* The same release. */
	difference = strcmp(state->version.tag, target->tag);
	if (difference == 0)
		return 1;

	/* A named release is taken though older. */
	if (named)
		return 0;

	/* A part that is newer than the target is left. */
	if (state->version.published[0] != '\0' && target->published[0] != '\0') {
		difference = strcmp(state->version.published, target->published);
		if (difference > 0)
			return 1;
	}

	/* The target is the newer. */
	return 0;
}

/*
 * Chooses the release a part is taken from and tells whether the part is to be
 * upgraded to it (the job's wanted).  A part is left alone when it is at the
 * release, or, when both parts are asked for, when no release has it for this
 * machine.  Reports why there is none.  Returns 0 or 1.
 */
static int
base_select(
	const struct su_upgrade *request,
	const struct release_config *config,
	const char *text,
	size_t length,
	int root_fd,
	struct base_job *job)
{
	unsigned offered;
	int named;
	int current;
	int error;

	/* The release that fits. */
	job->wanted = 0;
	error = su_base_choose(text, length, config, job->part, request->nightly, request->version, &job->target, &offered);
	if (error == 0) {
		/* A part that is at the release stays, unless it is forced. */
		named = 0;
		if (request->nightly || request->version != NULL)
			named = 1;
		current = base_part_is_current(root_fd, job->part, &job->target.asset, named, &job->state);
		if (current && !request->force) {
			report_part_current(job->part, job->state.version.tag);
			return 0;
		}

		/* The part is to be upgraded. */
		job->wanted = 1;
		return 0;
	}

	/* A machine that no release has the base system for keeps the one it has, unless a part was asked for. */
	if (error == ENOENT && offered == 0U && request->part == NULL) {
		report_part_absent(job->part);
		return 0;
	}

	/* Says why none fits. */
	if (error == EINVAL) {
		fprintf(stderr, "sysinst: the description of the releases is not understood\n");
	} else if (error == ENOMEM) {
		fprintf(stderr, "sysinst: out of memory\n");
	} else if (offered == 0U) {
		fprintf(stderr, "sysinst: no release has the %s for this machine\n", job->part);
	} else if (request->version != NULL) {
		fprintf(stderr, "sysinst: no release named %s has the %s\n", request->version, job->part);
	} else if (request->nightly) {
		fprintf(stderr, "sysinst: no nightly build has the %s\n", job->part);
	} else {
		fprintf(stderr, "sysinst: no release offered (use -p)\n");
	}

	/* No release is chosen. */
	return 1;
}

/*
 * Tells whether the part of a job is served by the other part's download: the
 * root file system when both parts are wanted and are of one release that has
 * only the tarball of the whole system.
 */
static int
base_shares_tarball(
	const struct base_job *jobs,
	int i)
{
	int difference;

	/* Only the root file system comes after the kernel. */
	if (i != BASE_JOB_ROOTFS)
		return 0;
	if (!jobs[BASE_JOB_KERNEL].wanted)
		return 0;
	if (!jobs[BASE_JOB_KERNEL].target.legacy || !jobs[i].target.legacy)
		return 0;

	/* The same release. */
	difference = strcmp(jobs[BASE_JOB_KERNEL].target.asset.tag, jobs[i].target.asset.tag);
	if (difference != 0)
		return 0;

	/* The one tarball serves both. */
	return 1;
}

/* Writes the line of the plan for each part that would be upgraded. */
static void
base_plan_parts(
	const struct base_job *jobs)
{
	const char *old;
	int i;

	/* The parts. */
	for (i = 0;
	     i < BASE_JOB_COUNT;
	     i++) {
		if (!jobs[i].wanted)
			continue;

		/* A part whose release is not recorded has none to tell. */
		old = "unknown";
		if (jobs[i].state.known)
			old = jobs[i].state.version.tag;
		report_plan_part(jobs[i].part, old, jobs[i].target.asset.tag, jobs[i].target.asset.name, jobs[i].target.asset.size,
				 base_shares_tarball(jobs, i));
	}
}

/*
 * Tells what an upgrade would do and changes nothing: a line of the plan for each
 * part that would be upgraded (with the release's tag and the asset it would
 * be taken from), one for the boot loader that would be fetched by itself, and
 * one for each package that would be updated.  Returns 0, or 1 when the loader
 * or the packages cannot be looked at.
 */
static int
base_plan(
	int root_fd,
	const struct base_job *jobs,
	int packages)
{
	struct release_config config;
	struct base_job loader;
	const char *old;
	unsigned changed;
	int behind;
	int status;
	int error;

	/* The parts. */
	base_plan_parts(jobs);

	/* A loader older than a kernel that stays is fetched by itself; one that comes with a new kernel is not told. */
	if (!jobs[BASE_JOB_KERNEL].wanted) {
		memset(&loader, 0, sizeof(loader));
		loader.part = "kernel";
		error = base_loader_behind(root_fd, &config, &loader, &behind);
		if (error != 0) {
			report_warning("the boot loader could not be looked at");
			return 1;
		}
		if (behind) {
			old = "unknown";
			if (loader.state.known)
				old = loader.state.version.tag;
			report_plan_part("loader", old, loader.target.asset.tag, loader.target.asset.name, loader.target.asset.size, 0);
		}
	}

	/* The default packages the system lacks, and the packages. */
	if (packages || jobs[BASE_JOB_ROOTFS].wanted) {
		status = su_defaults_run(1, &changed);
		if (status != 0) {
			report_warning("the default packages could not be listed");
			return 1;
		}
	}
	if (packages) {
		status = pkgcmd_upgrade_all(1, &changed);
		if (status != 0) {
			report_warning("the packages could not be listed");
			return 1;
		}
	}
	report_plan_end(1);

	/* Succeeded: the plan is told. */
	return 0;
}

/*
 * Writes the path of a downloaded tarball (or its partial download) in the
 * helper's directory: kernel.tar, rootfs.tar, system.tar.
 */
static void
base_tarball_path(
	const char *name,
	const char *suffix,
	char *path,
	size_t size)
{
	/* The helper's directory and the name. */
	snprintf(path, size, "%s/%s%s", PAYLOAD_DIRECTORY, name, suffix);
}

/* Tells the progress of a part's download to a person. */
static void
base_download_progress(
	void *context,
	uint64_t done,
	uint64_t total)
{
	/* The download was begun with its whole size, and there is nothing to keep. */
	(void)context;
	(void)total;
	report_progress(done);
}

/*
 * Fetches the tarball of each part that is to be upgraded, reads them, and
 * stages the parts: the root file system's units are unpacked into the stage,
 * the kernel is copied to the stage.  A release that has only the whole
 * system's tarball gives both parts from the one download.  The system is not
 * changed.  Reports its steps.  Returns 0 or 1.
 */
static int
base_prepare(
	int root_fd,
	const struct release_config *config,
	struct base_job *jobs,
	struct base_stage *stage,
	int *downloaded)
{
	char partial[BASE_PATH_MAX];
	const char *name;
	const char *reason;
	FILE *sink;
	int error;
	int i;

	/* Fetches each tarball. */
	for (i = 0;
	     i < BASE_JOB_COUNT;
	     i++) {
		if (!jobs[i].wanted)
			continue;

		/* The tarball of the whole system serves both parts when they are of one release. */
		if (base_shares_tarball(jobs, i)) {
			jobs[i].shared = 1;
			memcpy(jobs[i].tarball, jobs[BASE_JOB_KERNEL].tarball, sizeof(jobs[i].tarball));
			jobs[i].loaded = jobs[BASE_JOB_KERNEL].loaded;
			continue;
		}

		/* The tarball is the part's own, or the whole system's. */
		name = jobs[i].part;
		if (jobs[i].target.legacy)
			name = "system";
		base_tarball_path(name, ".part", partial, sizeof(partial));
		base_tarball_path(name, ".tar", jobs[i].tarball, sizeof(jobs[i].tarball));
		report_download(jobs[i].part, jobs[i].target.asset.tag, jobs[i].target.asset.size);
		*downloaded = 1;

		/* The download's BYTES and FAIL lines are a program's; a person is not given them. */
		if (report_is_machine()) {
			error = payload_fetch_asset(stdout, -1, config, &jobs[i].target.asset, partial, jobs[i].tarball, NULL, NULL);
		} else {
			sink = fopen("/dev/null", "w");
			if (sink == NULL) {
				fprintf(stderr, "sysinst: /dev/null: %s\n", strerror(errno));
				return 1;
			}
			error = payload_fetch_asset(sink, -1, config, &jobs[i].target.asset, partial, jobs[i].tarball, base_download_progress, NULL);
			fclose(sink);
		}

		/* The line of the download is ended before anything else is written. */
		report_progress_end(error == 0);
		if (error != 0) {
			/* A person is told in words of a file that is not the release's. */
			reason = strerror(error);
			if (!report_is_machine() && error == EBADMSG)
				reason = "the download does not match the release's SHA-256";
			fprintf(stderr, "sysinst: download failed: %s\n", reason);
			syslog(LOG_ERR, "sysinst: download failed: %s", strerror(error));
			return 1;
		}

		/* Reads its members and its index. */
		jobs[i].loaded = calloc(1, sizeof(*jobs[i].loaded));
		if (jobs[i].loaded == NULL) {
			fprintf(stderr, "sysinst: out of memory\n");
			return 1;
		}
		error = payload_load_from(jobs[i].tarball, &jobs[i].loaded->payload, &jobs[i].loaded->index, jobs[i].loaded->text,
					  sizeof(jobs[i].loaded->text));
		if (error != 0) {
			fprintf(stderr, "sysinst: payload load failed: %s\n", strerror(error));
			syslog(LOG_ERR, "sysinst: payload load failed: %s", strerror(error));
			return 1;
		}
	}

	/* Stages the root file system: a tarball with no unit has none. */
	report_step(REPORT_STEP_STAGING);
	if (jobs[BASE_JOB_ROOTFS].wanted) {
		if (jobs[BASE_JOB_ROOTFS].loaded->index.unit_count == 0U) {
			fprintf(stderr, "sysinst: the tarball has no root file system\n");
			syslog(LOG_ERR, "sysinst: the tarball has no root file system");
			return 1;
		}
		error = base_stage_units(root_fd, jobs[BASE_JOB_ROOTFS].tarball, jobs[BASE_JOB_ROOTFS].loaded, stage);
		if (error != 0) {
			fprintf(stderr, "sysinst: stage failed: %s\n", strerror(error));
			syslog(LOG_ERR, "sysinst: stage failed: %s", strerror(error));
			return 1;
		}
	}

	/* Stages the kernel. */
	if (jobs[BASE_JOB_KERNEL].wanted) {
		error = base_stage_kernel(root_fd, jobs[BASE_JOB_KERNEL].tarball, jobs[BASE_JOB_KERNEL].loaded);
		if (error != 0)
			return 1;
	}

	/* Succeeded: everything is fetched and staged. */
	return 0;
}

/*
 * Lets go of what an upgrade fetched and staged: the tarballs' memory, the
 * planned operations, the staged kernel and tree, and the downloads in the
 * helper's directory with what an older sysinst left there.  The staged tree
 * stays when a journal says that "resume" needs it.
 */
static void
base_release(
	int root_fd,
	struct base_job *jobs,
	struct base_stage *stage,
	int downloaded)
{
	unsigned removed;
	int journal;
	int i;

	/* The tarballs; one that serves both parts is freed once. */
	for (i = 0;
	     i < BASE_JOB_COUNT;
	     i++) {
		if (!jobs[i].shared)
			free(jobs[i].loaded);
		jobs[i].loaded = NULL;
	}

	/* The operations. */
	free(stage->ops);
	stage->ops = NULL;
	stage->count = 0;

	/* The staged kernel, and the staged tree unless an unfinished switch needs it. */
	(void)unlinkat(root_fd, BASE_STAGE_KERNEL_REL, 0);
	(void)unlinkat(root_fd, BASE_STAGE_LOADER_REL, 0);
	journal = faccessat(root_fd, BASE_JOURNAL_REL, F_OK, 0);
	if (journal != 0)
		base_clear_stage_tree(root_fd);

	/* The downloads. */
	if (downloaded) {
		removed = 0;
		su_clean_helper(&removed);
	}
}

/*
 * Asks the root file system for what it could not write.  One that has no such
 * request answers that nothing failed.  Returns 0 or an errno value.
 */
static int
base_root_sync(
	int root_fd)
{
	int status;

	/* Its own answer. */
	status = fsync(root_fd);
	if (status != 0 && errno != EINVAL && errno != EOPNOTSUPP)
		return errno;

	/* Succeeded: the root file system is on the disk. */
	return 0;
}

/*
 * Writes out what a step changed.  The root file system answers for itself,
 * and a failure of it fails the step: its names may be the old ones after the
 * next start.  A failure of another file system, which may have nothing to do
 * with the upgrade, is only told.  The root's own answer is about its names
 * and not about the content of other files, each of which was written out by
 * itself before it was put in place.  Returns 0 or an errno value.
 */
static int
base_write_out(
	int root_fd)
{
	int error;

	/* Every file system; this sync() leaves its error in errno. */
	errno = 0;
	sync();
	error = errno;
	if (error != 0) {
		fprintf(stderr, "sysinst: a file system could not be written out: %s\n", strerror(error));
		syslog(LOG_WARNING, "sysinst: a file system could not be written out: %s", strerror(error));
	}

	/* The root file system, for its own answer. */
	error = base_root_sync(root_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: the root file system could not be written out: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: the root file system could not be written out: %s", strerror(error));
		return error;
	}

	/* Succeeded: the step is on the disk. */
	return 0;
}

/*
 * Puts the staged units in their places and records the release the root file
 * system is of.  The kernel keeps its own record before that, so that it stays
 * known as the release it came from.  Reports its step.  Returns 0, 1 when it
 * failed, or SU_EXIT_PARTIAL when the units are in their places and could not
 * be written out.
 */
static int
base_place_rootfs(
	int root_fd,
	const struct base_job *job,
	const struct base_stage *stage)
{
	struct su_version version;
	int error;

	/* The kernel keeps the record of its own. */
	su_base_keep_kernel_record(root_fd);

	/* Puts the units in their places. */
	report_step(REPORT_STEP_APPLYING);
	error = base_apply_rootfs(root_fd, stage);
	if (error != 0) {
		fprintf(stderr, "sysinst: apply failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: apply failed: %s", strerror(error));
		return 1;
	}

	/* Records the release the root file system is of; the kernel's record is its own. */
	base_fill_version(&job->target.asset, &version);
	(void)su_version_write(root_fd, SYSINST_VERSION_REL, &version);
	(void)su_records_write_unit_version(root_fd, SYSINST_BASE_PKG, job->target.asset.tag);

	/* The switch is done: its journal and the stage are not needed. */
	(void)unlinkat(root_fd, BASE_JOURNAL_REL, 0);
	base_clear_stage_tree(root_fd);

	/* Everything is written out before the upgrade is told to have worked. */
	error = base_write_out(root_fd);
	if (error != 0)
		return SU_EXIT_PARTIAL;

	/* Succeeded: the root file system is upgraded. */
	return 0;
}

/*
 * Puts the staged kernel in place and keeps its records.
 *
 * The kernel it replaces becomes /boot/vmunix.old, with its record as
 * kernel.old, unless it has never been started (the mark of an unstarted
 * kernel is there): then the backup, which is the last kernel known to start,
 * stays.  A kernel that is replaced is marked as not started.  Reports its
 * step.  Returns 0, 1 when it failed, or SU_EXIT_PARTIAL when the kernel is in
 * place and could not be written out.
 */
static int
base_place_kernel(
	int root_fd,
	const struct base_job *job)
{
	struct su_base_state before;
	struct su_version version;
	char identification[SU_KERNEL_ID_MAX];
	char digest[65];
	int keep_previous;
	int replaced;
	int error;

	/* What is known of the kernel that is there, and whether it ever started. */
	report_step(REPORT_STEP_KERNEL);
	su_base_read(root_fd, "kernel", &before);
	keep_previous = su_kernel_unbooted(root_fd);

	/* The new kernel's build identification, which the boot service looks for once it runs. */
	identification[0] = '\0';
	error = su_kernel_build_id(root_fd, BASE_STAGE_KERNEL_REL, identification, sizeof(identification));
	if (error != 0)
		identification[0] = '\0';

	/* Puts the kernel in place. */
	error = su_kernel_apply(root_fd, BASE_STAGE_KERNEL_REL, keep_previous, &replaced);
	(void)unlinkat(root_fd, BASE_STAGE_KERNEL_REL, 0);
	if (error != 0) {
		fprintf(stderr, "sysinst: kernel apply failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: kernel apply failed: %s", strerror(error));
		return 1;
	}

	/* The kernel that was in place has its record kept for the backup it became. */
	if (replaced && !keep_previous) {
		if (before.known)
			error = su_version_write(root_fd, SYSINST_KERNEL_OLD_REL, &before.version);
		else
			error = unlinkat(root_fd, SYSINST_KERNEL_OLD_REL, 0);
		if (error != 0 && errno != ENOENT)
			syslog(LOG_WARNING, "sysinst: the previous kernel's record cannot be kept: %s", strerror(errno));
	}

	/* The kernel's own record: the release it is of and its SHA-256. */
	base_fill_version(&job->target.asset, &version);
	base_kernel_digest_hex(root_fd, digest);
	snprintf(version.kernel_sha256, sizeof(version.kernel_sha256), "%s", digest);
	error = su_version_write(root_fd, SYSINST_KERNEL_REL, &version);
	if (error != 0)
		syslog(LOG_WARNING, "sysinst: the kernel's record cannot be written: %s", strerror(error));

	/* A kernel that was put in place has not started yet. */
	if (replaced) {
		error = su_kernel_mark_write(root_fd, digest, identification);
		if (error != 0)
			syslog(LOG_WARNING, "sysinst: the unstarted kernel cannot be marked: %s", strerror(error));
	}

	/* The kernel and its records are written out. */
	error = base_write_out(root_fd);
	if (error != 0)
		return SU_EXIT_PARTIAL;

	/* Succeeded: the kernel is upgraded. */
	return 0;
}

/*
 * Copies a file (from root_fd at stage_rel: a staged one, or the loader for
 * its copy) into a directory under the name it is to have: written beside it
 * as a temporary name, flushed, read back and checked against the digest, and
 * then renamed over the old file, so that a failure leaves the old file as it
 * was.  Returns 0 or an errno value; the temporary name is not left.
 */
static int
base_replace_file(
	int directory_fd,
	const char *name,
	const char *temporary,
	int root_fd,
	const char *stage_rel,
	const uint8_t digest[32])
{
	uint8_t buffer[8192];
	uint8_t written_digest[32];
	ssize_t count;
	int source_fd;
	int new_fd;
	int difference;
	int error;

	/* The staged file, and the temporary file for the new one. */
	source_fd = openat(root_fd, stage_rel, O_RDONLY | O_NOFOLLOW);
	if (source_fd < 0)
		return errno;
	new_fd = openat(directory_fd, temporary, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (new_fd < 0) {
		error = errno;
		close(source_fd);
		return error;
	}

	/* Copies the bytes and flushes them. */
	error = 0;
	for (;;) {
		count = read(source_fd, buffer, sizeof(buffer));
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			error = errno;
			break;
		}
		if (count == 0)
			break;
		error = base_write_all(new_fd, buffer, (size_t)count);
		if (error != 0)
			break;
	}
	close(source_fd);
	if (error == 0 && fsync(new_fd) != 0)
		error = errno;
	close(new_fd);

	/* What was written is what was staged. */
	if (error == 0) {
		error = su_records_sha256_file(directory_fd, temporary, written_digest);
		if (error == 0) {
			difference = memcmp(written_digest, digest, sizeof(written_digest));
			if (difference != 0)
				error = EBADMSG;
		}
	}

	/* The new file takes the old one's place. */
	if (error == 0 && renameat(directory_fd, temporary, directory_fd, name) != 0)
		error = errno;
	if (error != 0) {
		(void)unlinkat(directory_fd, temporary, 0);
		return error;
	}

	/* The rename is written out; a file system that has no flush of a directory leaves it to the caller's. */
	if (fsync(directory_fd) != 0 && errno != EINVAL && errno != EOPNOTSUPP)
		return errno;

	/* Succeeded: the file is replaced. */
	return 0;
}

/*
 * Tells whether a file holds the mark of zedBSD's loader: the path of its
 * configuration file, "\ZEDBSD.CFG", in UTF-16LE, which only that loader
 * carries.  A file that cannot be read, or is larger than a loader is, does not.
 */
static int
base_has_loader_mark(
	int directory_fd,
	const char *name)
{
	static const char mark[] = BASE_LOADER_MARK;
	uint8_t pattern[2U * sizeof(mark)];
	struct stat status;
	uint8_t *content;
	size_t pattern_length;
	size_t length;
	size_t offset;
	size_t at;
	ssize_t count;
	int fd;
	int found;
	int difference;

	/* The mark as UTF-16LE: each character and a zero byte. */
	pattern_length = 0;
	for (at = 0;
	     mark[at] != '\0';
	     at++) {
		pattern[pattern_length++] = (uint8_t)mark[at];
		pattern[pattern_length++] = 0;
	}

	/* The file, of a size a loader can be. */
	fd = openat(directory_fd, name, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return 0;
	if (fstat(fd, &status) != 0 || status.st_size < (off_t)pattern_length || status.st_size > (off_t)BASE_LOADER_BYTES_MAX) {
		close(fd);
		return 0;
	}
	length = (size_t)status.st_size;
	content = malloc(length);
	if (content == NULL) {
		close(fd);
		return 0;
	}

	/* Reads it whole. */
	offset = 0;
	while (offset < length) {
		count = read(fd, content + offset, length - offset);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			break;
		offset += (size_t)count;
	}
	close(fd);

	/* Looks for the mark at each place it can start. */
	found = 0;
	for (at = 0;
	     offset == length && at + pattern_length <= length;
	     at++) {
		difference = memcmp(content + at, pattern, pattern_length);
		if (difference == 0) {
			found = 1;
			break;
		}
	}
	free(content);

	/* Reports whether the mark is there. */
	return found;
}

/*
 * Tells why the loader was not put in place, and that the upgrade goes on: a
 * note in the output.
 */
static void
base_loader_note(
	const char *reason)
{
	report_loader_kept(reason);
	syslog(LOG_NOTICE, "sysinst: the loader was not updated: %s", reason);
}

/*
 * The clusters a file of a directory takes, not following a link.  Returns 0;
 * ENOENT when there is no such file, with no clusters; or another errno value.
 */
static int
base_file_clusters(
	int directory_fd,
	const char *name,
	uint64_t cluster,
	uint64_t *clusters)
{
	struct stat status;

	/* A file that is not there takes none. */
	*clusters = 0;
	if (fstatat(directory_fd, name, &status, AT_SYMLINK_NOFOLLOW) != 0)
		return errno;

	/* Its size, rounded up to whole clusters. */
	*clusters = ((uint64_t)status.st_size + cluster - 1U) / cluster;

	/* Succeeded: the clusters are counted. */
	return 0;
}

/*
 * Keeps the loader in the ESP as BOOTX64.OLD before it is replaced, so that a
 * machine the new one does not start can be given the old one back.
 *
 * The copy is written under another name, flushed, checked and renamed, so
 * that a cut leaves no part of a copy as BOOTX64.OLD.  A BOOTX64.OLD that is
 * not empty and does not hold zedBSD's mark is not zedBSD's and is never
 * touched.  When the ESP has room neither for both nor for the new loader
 * alone, the copy from before is removed if that makes room, and only when
 * both it and the loader hold the mark, so that the last good loader is never
 * removed.  The files are those of names, which may be written in another case
 * than here.  digest is the loader's SHA-256.  Returns 1 when BOOTX64.OLD is
 * the loader, else 0 and in *reason why; the loader is replaced either way.
 */
static int
base_keep_loader(
	int directory_fd,
	int root_fd,
	const struct base_loader_names *names,
	const uint8_t digest[32],
	const char **reason)
{
	static const char no_room[] = "not enough room in the ESP";
	static const char foreign_full[] = "not enough room in the ESP, and BOOTX64.OLD is not zedBSD's";
	struct statvfs volume;
	uint8_t older_digest[32];
	uint64_t cluster;
	uint64_t current;
	uint64_t wanted;
	uint64_t older;
	uint64_t left;
	uint64_t free_clusters;
	uint64_t room;
	int older_present;
	int older_marked;
	int foreign;
	int marked;
	int new_fits;
	int copy_fits;
	int difference;
	int made;
	int fd;
	int error;

	/* Clears away a copy that a cut left unfinished. */
	(void)unlinkat(directory_fd, names->old_added, 0);

	/* Asks for the free room of the ESP, which is counted in its clusters. */
	error = fstatvfs(directory_fd, &volume);
	if (error != 0) {
		*reason = strerror(errno);
		return 0;
	}
	cluster = 1U;
	if (volume.f_frsize != 0)
		cluster = (uint64_t)volume.f_frsize;

	/* Counts the loader and the new one. */
	error = base_file_clusters(directory_fd, names->loader, cluster, &current);
	if (error == 0)
		error = base_file_clusters(root_fd, BASE_STAGE_LOADER_REL, cluster, &wanted);
	if (error != 0) {
		*reason = strerror(error);
		return 0;
	}

	/* Counts the copy from before, which may not be there. */
	older_present = 1;
	error = base_file_clusters(directory_fd, names->old, cluster, &older);
	if (error == ENOENT) {
		older_present = 0;
	} else if (error != 0) {
		*reason = strerror(error);
		return 0;
	}

	/* Counts a new file left over, which may not be there. */
	error = base_file_clusters(directory_fd, names->added, cluster, &left);
	if (error != 0 && error != ENOENT) {
		*reason = strerror(error);
		return 0;
	}

	/* Asks whose the loader and the copy are; one that cannot be read is not zedBSD's. */
	marked = base_has_loader_mark(directory_fd, names->loader);
	older_marked = 0;
	if (older_present)
		older_marked = base_has_loader_mark(directory_fd, names->old);

	/* A copy with something in it and no mark is another's. */
	foreign = 0;
	if (older != 0 && !older_marked)
		foreign = 1;

	/*
	 * The write of the new loader empties a new file left over, so its
	 * clusters are free for that write, but not yet for the copy.
	 */
	free_clusters = (uint64_t)volume.f_bfree;
	room = free_clusters + left;
	new_fits = 0;
	if (room >= wanted)
		new_fits = 1;
	copy_fits = 0;
	if (free_clusters >= current && room + older >= current + wanted)
		copy_fits = 1;

	/* With no room for the new loader, only zedBSD's copy of a whole loader is given up, and only when that is enough. */
	if (!copy_fits && !new_fits) {
		*reason = no_room;
		if (foreign)
			*reason = foreign_full;
		if (!marked || !older_marked || room + older < wanted)
			return 0;

		/* Removes the copy and writes the directory out, so that its clusters are free. */
		error = unlinkat(directory_fd, names->old, 0);
		if (error != 0) {
			*reason = strerror(errno);
			return 0;
		}
		(void)fsync(directory_fd);

		/* Reports that the loader is not kept, for lack of room. */
		return 0;
	}

	/* The copy from before may be the loader already. */
	if (older_present) {
		error = su_records_sha256_file(directory_fd, names->old, older_digest);
		if (error == 0) {
			difference = memcmp(older_digest, digest, sizeof(older_digest));
			if (difference == 0)
				return 1;
		}
	}

	/* A loader that is not whole is not copied over a good copy. */
	if (!marked) {
		*reason = "the loader is not a whole one";
		return 0;
	}

	/* Another's file is not written over. */
	if (foreign) {
		*reason = "BOOTX64.OLD is not zedBSD's";
		if (!new_fits)
			*reason = foreign_full;
		return 0;
	}

	/* The copy has to fit beside the one from before. */
	if (!copy_fits) {
		*reason = no_room;
		return 0;
	}

	/* Makes an empty file first when there is no copy, so that the rename of the new one replaces a file. */
	made = 0;
	if (!older_present) {
		fd = openat(directory_fd, names->old, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
		if (fd < 0) {
			*reason = strerror(errno);
			return 0;
		}
		close(fd);
		made = 1;
	}

	/* Writes the copy beside, checks it and renames it over. */
	error = base_replace_file(directory_fd, names->old, names->old_added, directory_fd, names->loader, digest);
	if (error != 0) {
		*reason = strerror(error);

		/* The empty file made for the copy does not stay. */
		if (made) {
			error = base_file_clusters(directory_fd, names->old, cluster, &older);
			if (error == 0 && older == 0)
				(void)unlinkat(directory_fd, names->old, 0);
		}

		/* Reports that there is no copy of this loader. */
		return 0;
	}

	/* Succeeded: BOOTX64.OLD is the loader that was there. */
	return 1;
}

/*
 * Finds a file beside the loader whatever the case of its name, and gives the
 * name it is to have when it is not there.  Returns 0 or an errno value.
 */
static int
base_name_beside(
	int directory_fd,
	const char *name,
	char *found,
	size_t size)
{
	int error;

	/* The name the file has, or the one it is made under. */
	error = esp_path_find(directory_fd, name, found, size);
	if (error == ENOENT) {
		snprintf(found, size, "%s", name);
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: found is the name of the file that is there. */
	return 0;
}

/*
 * Finds the loader in the ESP (/boot/efi, which the kernel publishes) that may
 * be replaced, and the names beside it.
 *
 * The installer puts the loader at EFI/BOOT/BOOTX64.EFI, or at
 * EFI/ZEDBSD/BOOTX64.EFI when another system's loader is at the first.  The
 * second is taken if it is there; the first only when it holds the mark of
 * zedBSD's loader, so that another system's is never touched.  Returns 0 with
 * *directory_fd the directory of the loader and *outcome BASE_LOADER_CURRENT;
 * or 0 with -1, and in *outcome and *reason why there is none; or an errno
 * value, which is told on the standard error.
 */
static int
base_find_loader(
	int root_fd,
	int *directory_fd,
	struct base_loader_names *names,
	enum base_loader_outcome *outcome,
	const char **reason)
{
	char directory[BASE_PATH_MAX];
	char *slash;
	int is_default;
	int marked;
	int esp_fd;
	int fd;
	int error;

	/* Nothing is found yet. */
	memset(names, 0, sizeof(*names));
	*directory_fd = -1;
	*outcome = BASE_LOADER_CURRENT;
	*reason = NULL;

	/* The ESP: a system started by BIOS, or a kernel with no FAT, has none. */
	esp_fd = openat(root_fd, BASE_ESP_REL, O_RDONLY | O_DIRECTORY);
	if (esp_fd < 0) {
		error = errno;
		if (error == ENOENT || error == ENOTDIR) {
			*outcome = BASE_LOADER_NO_ESP;
			*reason = "no ESP at /boot/efi";
			return 0;
		}
		fprintf(stderr, "sysinst: /boot/efi: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: /boot/efi: %s", strerror(error));
		return error;
	}

	/* The loader that is there: the one beside another system's, else the default one. */
	is_default = 0;
	error = esp_path_find(esp_fd, BASE_LOADER_OWN_DIR "/" BASE_LOADER_NAME, names->path, sizeof(names->path));
	if (error == ENOENT) {
		is_default = 1;
		error = esp_path_find(esp_fd, BASE_LOADER_DEFAULT_DIR "/" BASE_LOADER_NAME, names->path, sizeof(names->path));
	}
	if (error == ENOENT) {
		close(esp_fd);
		*outcome = BASE_LOADER_ABSENT;
		*reason = "no loader in the ESP";
		return 0;
	}
	if (error != 0) {
		close(esp_fd);
		fprintf(stderr, "sysinst: /boot/efi: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: /boot/efi: %s", strerror(error));
		return error;
	}

	/* Splits the path as it is found into the directory and the loader's name. */
	snprintf(directory, sizeof(directory), "%s", names->path);
	slash = strrchr(directory, '/');
	*slash = '\0';
	snprintf(names->loader, sizeof(names->loader), "%s", slash + 1);

	/* Opens the directory of the loader. */
	error = 0;
	fd = openat(esp_fd, directory, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		error = errno;
	close(esp_fd);
	if (fd < 0) {
		fprintf(stderr, "sysinst: /boot/efi/%s: %s\n", directory, strerror(error));
		syslog(LOG_ERR, "sysinst: /boot/efi/%s: %s", directory, strerror(error));
		return error;
	}

	/* The default place may hold another system's loader, which is not ours to replace. */
	if (is_default) {
		marked = base_has_loader_mark(fd, names->loader);
		if (!marked) {
			close(fd);
			*outcome = BASE_LOADER_ABSENT;
			*reason = "the loader in the ESP is not zedBSD's";
			return 0;
		}
	}

	/* The names of the files beside it, as they are or as they are to be made. */
	error = base_name_beside(fd, BASE_LOADER_NEW, names->added, sizeof(names->added));
	if (error == 0)
		error = base_name_beside(fd, BASE_LOADER_OLD, names->old, sizeof(names->old));
	if (error == 0)
		error = base_name_beside(fd, BASE_LOADER_OLD_NEW, names->old_added, sizeof(names->old_added));
	if (error != 0) {
		close(fd);
		fprintf(stderr, "sysinst: /boot/efi/%s: %s\n", directory, strerror(error));
		syslog(LOG_ERR, "sysinst: /boot/efi/%s: %s", directory, strerror(error));
		return error;
	}

	/* Succeeded: the caller has the directory of the loader. */
	*directory_fd = fd;
	return 0;
}

/*
 * Puts the staged loader in the ESP.
 *
 * The loader that is replaced is the one base_find_loader() takes.  A loader is
 * never made new, and one that already is the staged one is left alone.  The
 * one replaced is kept as BOOTX64.OLD when it can be (base_keep_loader()).
 * Returns 0 (also when nothing was to be done, with a note) or an errno value;
 * *outcome tells what became of the loader when 0 is returned.
 */
static int
base_place_efi_loader(
	int root_fd,
	enum base_loader_outcome *outcome)
{
	struct base_loader_names names;
	uint8_t wanted[32];
	uint8_t current[32];
	const char *reason;
	int kept;
	int directory_fd;
	int difference;
	int error;

	/* Finds the loader that may be replaced; why there is none is told. */
	error = base_find_loader(root_fd, &directory_fd, &names, outcome, &reason);
	if (error != 0)
		return error;
	if (directory_fd < 0) {
		base_loader_note(reason);
		return 0;
	}

	/* The staged loader's digest. */
	error = su_records_sha256_file(root_fd, BASE_STAGE_LOADER_REL, wanted);
	if (error != 0) {
		close(directory_fd);
		fprintf(stderr, "sysinst: the staged loader: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: the staged loader: %s", strerror(error));
		return error;
	}

	/* One that is the staged loader already is left as it is. */
	error = su_records_sha256_file(directory_fd, names.loader, current);
	if (error != 0) {
		close(directory_fd);
		fprintf(stderr, "sysinst: /boot/efi/%s: %s\n", names.path, strerror(error));
		syslog(LOG_ERR, "sysinst: /boot/efi/%s: %s", names.path, strerror(error));
		return error;
	}
	difference = memcmp(current, wanted, sizeof(current));
	if (difference == 0) {
		close(directory_fd);
		return 0;
	}

	/* Keeps the loader being replaced; the upgrade goes on without the copy. */
	kept = base_keep_loader(directory_fd, root_fd, &names, current, &reason);
	if (!kept) {
		report_loader_not_kept(reason);
		syslog(LOG_NOTICE, "sysinst: the previous boot loader was not kept: %s", reason);
	}

	/* Puts the new loader in place. */
	error = base_replace_file(directory_fd, names.loader, names.added, root_fd, BASE_STAGE_LOADER_REL, wanted);
	close(directory_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: the loader cannot be put in /boot/efi/%s: %s\n", names.path, strerror(error));
		syslog(LOG_ERR, "sysinst: the loader cannot be put in /boot/efi/%s: %s", names.path, strerror(error));

		/* A full ESP is one the user can do something about. */
		if (error == ENOSPC)
			fprintf(stderr, "Free some space in /boot/efi and run the upgrade again.\n");
		return error;
	}

	/* Succeeded: the loader is the release's. */
	report_loader_updated(names.path);
	*outcome = BASE_LOADER_REPLACED;
	return 0;
}

/*
 * Puts the staged loader in the ESP, after the kernel was put in place.  The
 * tarball of a platform with no loader stages none, and then this does nothing
 * and prints nothing.  A loader
 * that cannot be put in place is told as an error and as a warning, and fails the step: the
 * kernel is already in place, so the upgrade ends in part (exit status 3).
 * Reports its step.  Returns 0 or 1.  *outcome tells what became of the loader;
 * BASE_LOADER_REPLACED says that the new one is in the ESP even when it could
 * not be written out.
 */
static int
base_place_loader(
	int root_fd,
	enum base_loader_outcome *outcome)
{
	int staged;
	int failed;
	int error;

	/* What the stage holds; with no loader there, there is nothing to do. */
	*outcome = BASE_LOADER_CURRENT;
	staged = (faccessat(root_fd, BASE_STAGE_LOADER_REL, F_OK, 0) == 0);
	if (!staged)
		return 0;
	report_step(REPORT_STEP_LOADER);

	/* Puts it in its place. */
	failed = 0;
	error = base_place_efi_loader(root_fd, outcome);
	if (error != 0)
		failed = 1;
	(void)unlinkat(root_fd, BASE_STAGE_LOADER_REL, 0);

	/* What was put in place is written out. */
	error = base_write_out(root_fd);
	if (error != 0)
		failed = 1;

	/* A failure is told where the packages' failures are. */
	if (failed)
		report_warning("the loader was not updated");

	/* Reports whether it was put in place. */
	return failed;
}

/*
 * Records that the loader is the one of the release the kernel in place is of,
 * so that it is fetched again only when the kernel's release changes.  A kernel
 * of no known release leaves no record.
 */
static void
base_record_loader(
	int root_fd)
{
	struct su_base_state state;
	int error;

	/* The release of the kernel. */
	su_base_read(root_fd, "kernel", &state);
	if (!state.known)
		return;

	/* Written as the loader's; without it the loader is only looked at again. */
	error = su_version_write(root_fd, SYSINST_LOADER_REL, &state.version);
	if (error != 0)
		syslog(LOG_WARNING, "sysinst: the loader's record cannot be written: %s", strerror(error));
}

/*
 * Tells how to replace by hand a loader that sysinst leaves alone, with the one
 * of the release of the given tag.
 */
static void
base_loader_advice(
	const char *tag)
{
	char text[BASE_PATH_MAX];

	/* The loader is a boot file of the kernel's tarball of that release. */
	snprintf(text, sizeof(text), "The machine still starts with the boot loader it has. Take boot/BOOTX64.EFI out of zedbsd-kernel-x86_64.tar of the release %s and copy it over the file in /boot/efi that the firmware starts.", tag);
	report_loader_advice(text);
}

/*
 * Tells whether the loader has to be fetched because it is older than the
 * kernel in place, and chooses the tarball: the one of the kernel's own
 * release, from the description of the releases that was kept.
 *
 * With *behind set, job is the kernel's part with that release, and its state
 * is the loader's record when there is one.  A loader that cannot be replaced
 * is told with what to do, and nothing is to be fetched.  Returns 0 or an errno
 * value, which is told on the standard error.
 */
static int
base_loader_behind(
	int root_fd,
	struct release_config *config,
	struct base_job *job,
	int *behind)
{
	struct base_loader_names names;
	struct su_base_state kernel;
	enum base_loader_outcome outcome;
	const char *reason;
	char note[192];
	char *text;
	size_t length;
	unsigned offered;
	int directory_fd;
	int difference;
	int error;

	/* Only the releases for x86_64 have a boot loader. */
	*behind = 0;
#if !defined(__x86_64__)
	return 0;
#endif

	/* A kernel of no known release has no loader that goes with it. */
	su_base_read(root_fd, "kernel", &kernel);
	if (!kernel.known)
		return 0;

	/* A loader that is the kernel's release's or newer stays, as after the way back to the previous kernel. */
	job->state.known = 0;
	error = su_version_read(root_fd, SYSINST_LOADER_REL, &job->state.version);
	if (error == 0) {
		job->state.known = 1;
		difference = su_version_compare(&kernel.version, &job->state.version);
		if (difference <= 0)
			return 0;
	}

	/* Nothing is fetched for a loader that could not be put in place. */
	error = base_find_loader(root_fd, &directory_fd, &names, &outcome, &reason);
	if (error != 0)
		return error;
	if (directory_fd < 0) {
		/* A machine with no ESP has no loader to speak of. */
		if (outcome == BASE_LOADER_ABSENT) {
			base_loader_note(reason);
			base_loader_advice(kernel.version.tag);
		}
		return 0;
	}
	close(directory_fd);

	/* Chooses the tarball of the kernel's release. */
	error = payload_settings(config);
	if (error != 0) {
		fprintf(stderr, "sysinst: %s cannot be read: %s\n", RELEASE_CONFIG, strerror(error));
		return error;
	}
	text = NULL;
	length = 0;
	error = su_kept_releases(root_fd, &text, &length);
	if (error == 0) {
		error = su_base_choose(text, length, config, "kernel", 0, kernel.version.tag, &job->target, &offered);
		free(text);
	}
	if (error == ENOENT) {
		snprintf(note, sizeof(note), "release %s is no longer offered", kernel.version.tag);
		base_loader_note(note);
		base_loader_advice(kernel.version.tag);
		return 0;
	}
	if (error != 0) {
		fprintf(stderr, "sysinst: the release of the boot loader cannot be chosen: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: the release of the boot loader cannot be chosen: %s", strerror(error));
		return error;
	}

	/* Succeeded: the kernel's tarball of that release is to be fetched. */
	job->wanted = 1;
	*behind = 1;
	return 0;
}

/*
 * Brings the loader up to the release of the kernel in place when the kernel
 * was not put in place by this upgrade or its loader was not: the kernel's
 * tarball is fetched and only its loader is used.  *replaced is set when the
 * loader in the ESP was replaced.  A failure is told as a warning and leaves no
 * record, so that the next upgrade tries again.  Returns 0 or 1.
 */
static int
base_follow_loader(
	int *replaced)
{
	struct release_config config;
	struct base_job jobs[BASE_JOB_COUNT];
	struct base_stage stage;
	enum base_loader_outcome outcome;
	int downloaded;
	int behind;
	int staged;
	int failed;
	int root_fd;
	int status;
	int error;

	/* Nothing is wanted but what the loader needs. */
	*replaced = 0;
	memset(jobs, 0, sizeof(jobs));
	jobs[BASE_JOB_KERNEL].part = "kernel";
	jobs[BASE_JOB_ROOTFS].part = "rootfs";
	memset(&stage, 0, sizeof(stage));

	/* Opens the base system. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(errno));
		report_warning("the loader was not updated");
		return 1;
	}

	/* Asks whether the loader is older than the kernel. */
	error = base_loader_behind(root_fd, &config, &jobs[BASE_JOB_KERNEL], &behind);
	if (error != 0) {
		close(root_fd);
		report_warning("the loader was not updated");
		return 1;
	}
	if (!behind) {
		close(root_fd);
		return 0;
	}

	/* The places to work in, which the new sysinst may not have made yet. */
	error = base_ensure_dirs(root_fd);
	if (error != 0) {
		close(root_fd);
		fprintf(stderr, "sysinst: cannot create work dirs: %s\n", strerror(error));
		report_warning("the loader was not updated");
		return 1;
	}

	/* Fetches and stages the kernel's tarball; the kernel in it is not used. */
	downloaded = 0;
	failed = 0;
	status = base_prepare(root_fd, &config, jobs, &stage, &downloaded);
	if (status != 0) {
		report_warning("the loader was not updated");
		failed = 1;
	} else {
		staged = 0;
		status = faccessat(root_fd, BASE_STAGE_LOADER_REL, F_OK, 0);
		if (status == 0)
			staged = 1;
		if (!staged) {
			/* A release with no loader is recorded, so that it is not fetched again. */
			base_loader_note("the release has no boot loader");
			base_record_loader(root_fd);
		} else {
			/* Puts the loader in place; a failure of it is warned of there. */
			status = base_place_loader(root_fd, &outcome);
			if (status != 0)
				failed = 1;
			else if (outcome == BASE_LOADER_CURRENT || outcome == BASE_LOADER_REPLACED)
				base_record_loader(root_fd);
			if (outcome == BASE_LOADER_REPLACED)
				*replaced = 1;
		}
	}

	/* What was fetched and staged is not kept. */
	base_release(root_fd, jobs, &stage, downloaded);
	close(root_fd);

	/* Reports a loader that could not be brought up. */
	if (failed)
		return 1;

	/* Succeeded: the loader follows the kernel, or nothing had to be done. */
	return 0;
}

/*
 * Exchanges the record of the kernel with the record of its backup.  A record
 * that is not there is exchanged as absence.
 */
static void
base_swap_records(
	int root_fd)
{
	int has_kernel;
	int has_backup;
	int error;

	/* Which records there are. */
	has_kernel = (faccessat(root_fd, SYSINST_KERNEL_REL, F_OK, 0) == 0);
	has_backup = (faccessat(root_fd, SYSINST_KERNEL_OLD_REL, F_OK, 0) == 0);

	/* The kernel's record moves aside, the backup's takes its place, and the first becomes the backup's. */
	if (has_kernel) {
		error = renameat(root_fd, SYSINST_KERNEL_REL, root_fd, SYSINST_KERNEL_REL ".swap");
		if (error != 0)
			return;
	}
	if (has_backup) {
		error = renameat(root_fd, SYSINST_KERNEL_OLD_REL, root_fd, SYSINST_KERNEL_REL);
		if (error != 0)
			syslog(LOG_WARNING, "sysinst: the records of the kernels cannot be exchanged: %s", strerror(errno));
	}
	if (has_kernel) {
		error = renameat(root_fd, SYSINST_KERNEL_REL ".swap", root_fd, SYSINST_KERNEL_OLD_REL);
		if (error != 0)
			syslog(LOG_WARNING, "sysinst: the records of the kernels cannot be exchanged: %s", strerror(errno));
	}
}

/*
 * Goes on with the upgrade in the sysinst that the root file system's upgrade
 * brought: runs it as "__after-rootfs", with the lock's descriptor in its
 * environment (the lock stays held across the start), and waits for it.  The
 * program may be one that does not know the command (it answers 2) or cannot
 * be started; then this process does what the command does.  Returns the
 * upgrade's exit status.
 */
static int
base_hand_over(
	int lock_fd,
	int packages,
	int failed)
{
	char lock_text[16];
	char *argument[5];
	pid_t child;
	pid_t waited;
	int status;
	int count;
	int code;

	/* The arguments: what the new sysinst is to do after the root file system. */
	count = 0;
	argument[count++] = (char *)SYSINST_PROGRAM;
	argument[count++] = (char *)"__after-rootfs";
	if (packages)
		argument[count++] = (char *)"-a";
	if (failed)
		argument[count++] = (char *)"-e";
	argument[count] = NULL;
	snprintf(lock_text, sizeof(lock_text), "%d", lock_fd);

	/* Nothing the new program writes comes before what this one has written. */
	fflush(stdout);
	fflush(stderr);

	/* Starts it. */
	child = fork();
	if (child < 0) {
		fprintf(stderr, "sysinst: cannot start the new sysinst: %s\n", strerror(errno));
		return su_base_after(1, packages, 1, failed);
	}
	if (child == 0) {
		/* The lock is held through the start: its descriptor stays open and is named. */
		(void)fcntl(lock_fd, F_SETFD, 0);
		(void)setenv("SYSINST_LOCK_FD", lock_text, 1);

		/* The new program writes in the form this one does; without a word it writes the lines for a program. */
		if (report_is_machine())
			(void)unsetenv(REPORT_ENVIRONMENT);
		else
			(void)setenv(REPORT_ENVIRONMENT, REPORT_ENVIRONMENT_PERSON, 1);
		execv(SYSINST_PROGRAM, argument);
		_exit(127);
	}

	/* Waits for it. */
	for (;;) {
		waited = waitpid(child, &status, 0);
		if (waited < 0 && errno == EINTR)
			continue;
		break;
	}
	if (waited < 0) {
		fprintf(stderr, "sysinst: cannot wait for the new sysinst: %s\n", strerror(errno));
		return SU_EXIT_PARTIAL;
	}

	/* A program that did not run the command is replaced by this process doing it. */
	if (WIFEXITED(status)) {
		code = WEXITSTATUS(status);
		if (code != SU_EXIT_USAGE && code != 127)
			return code;
		fprintf(stderr, "sysinst: the new sysinst cannot go on; going on with this one\n");
		return su_base_after(1, packages, 1, failed);
	}

	/* A program that was killed leaves the upgrade done in part. */
	fprintf(stderr, "sysinst: the new sysinst was stopped\n");
	return SU_EXIT_PARTIAL;
}
