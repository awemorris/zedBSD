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
 * longer came from the release the record names.
 *
 * "info" and "verify" of the two parts, which the package commands refuse to
 * take as packages, are answered here from these records.
 */

#include "sysinst.h"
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
#include <sys/utsname.h>
#include <syslog.h>
#include <unistd.h>

/* The start of the name of the whole system's asset; the parts' assets are named after it. */
#define BASE_SYSTEM_PREFIX	"zedbsd-system-"

/* Where the upgrade stages what it unpacks and what it journals, relative to the base system's root. */
#define BASE_STAGE_TREE_REL	"var/db/sysinst/work/stage/tree"
#define BASE_STAGE_KERNEL_REL	"var/db/sysinst/work/stage/vmunix"
#define BASE_JOURNAL_REL	"var/db/sysinst/work/journal"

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
static int base_stage_units(int root_fd, const char *tarball, const struct base_tarball *loaded, struct base_stage *stage);
static int base_stage_kernel(int root_fd, const char *tarball, const struct base_tarball *loaded);
static int base_apply_rootfs(int root_fd, const struct base_stage *stage);
static void base_finish_rootfs(int root_fd);
static void base_fill_version(const struct release_asset *release, struct su_version *version);
static void base_kernel_digest_hex(int root_fd, char digest[65]);
static int base_query_latest(int prereleases, struct release_asset *latest);
static void base_tarball_path(const char *name, const char *suffix, char *path, size_t size);
static int base_choose_release(const char *part, int nightly, const char *version, struct release_config *config, struct su_base_target *target);
static int base_part_is_current(int root_fd, const char *part, const struct release_asset *target, int named, struct su_base_state *state);
static void base_keep_kernel_record(int root_fd);
static int base_place_rootfs(int root_fd, const char *tarball, const struct base_tarball *loaded, const struct release_asset *release);
static int base_place_kernel(int root_fd, const char *tarball, const struct base_tarball *loaded, const struct release_asset *release);
static int base_part_run(const char *part, int nightly, const char *version, int force, int dry_run, int *downloaded);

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
 * Upgrades one part of the base system, "kernel" or "rootfs", to a release.
 *
 * The release is the newest that is not a nightly build; nightly asks for the
 * newest nightly build and version for the release of that tag, which are
 * named and so are taken even when older.  Without force a part that is at the
 * release (or at a nightly build newer than a release asked for by no name) is
 * left alone.  With dry_run only the plan is told.  The tarball is downloaded
 * and checked, the part staged, and only then put in its place; what was
 * downloaded is removed at the end.  Reports its steps on the standard output
 * (STEP, BYTES, PLAN and DONE lines) and the reason of a failure on the
 * standard error.  Returns 0, or 1 when the part is not changed or the change
 * failed.
 */
int
su_base_upgrade_part(
	const char *part,
	int nightly,
	const char *version,
	int force,
	int dry_run)
{
	unsigned removed;
	int downloaded;
	int status;

	/* Does the upgrade. */
	downloaded = 0;
	status = base_part_run(part, nightly, version, force, dry_run, &downloaded);

	/* What was downloaded, and what an older sysinst left, is not kept. */
	if (downloaded) {
		removed = 0;
		su_clean_helper(&removed);
	}

	/* Reports whether the part was upgraded. */
	return status;
}

/*
 * Upgrades the kernel and the root file system together, from the tarball of
 * the whole system of the newest release (the nightly builds too when
 * prereleases is set).
 *
 * This is the form of "upgrade" with no operand.  Returns 0, or 1 on failure.
 */
int
su_cmd_upgrade(
	int prereleases,
	int force,
	int dry_run)
{
	struct release_asset latest;
	struct su_version current;
	struct su_version next_version;
	struct base_tarball *loaded;
	struct base_stage stage;
	const struct payload_member *member;
	int root_fd;
	int found;
	int error;

	/* Opens the base system and makes the places the upgrade works in. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return 1;
	error = base_ensure_dirs(root_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: cannot create work dirs: %s\n", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Asks for the newest release. */
	printf("STEP checking\n");
	fflush(stdout);
	error = base_query_latest(prereleases, &latest);
	if (error != 0) {
		fprintf(stderr, "sysinst: release check failed: %s\n", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Leaves a system that is at the release alone. */
	if (!force) {
		error = su_version_read(root_fd, SYSINST_VERSION_REL, &current);
		if (error == 0 && strcmp(current.tag, latest.tag) == 0) {
			printf("DONE up-to-date\n");
			printf("%s is already at %s\n", SYSINST_BASE_PKG, latest.tag);
			close(root_fd);
			return 0;
		}
	}

	/* Downloads the tarball of the system. */
	printf("STEP downloading %s\n", latest.tag);
	fflush(stdout);
	error = payload_download_with(stdout, -1, latest.tag, prereleases);
	if (error != 0) {
		fprintf(stderr, "sysinst: download failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: download failed: %s", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Reads its members and its index. */
	loaded = calloc(1, sizeof(*loaded));
	if (loaded == NULL) {
		close(root_fd);
		return 1;
	}
	error = payload_load_from(PAYLOAD_TARBALL, &loaded->payload, &loaded->index, loaded->text, sizeof(loaded->text));
	if (error != 0) {
		fprintf(stderr, "sysinst: payload load failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: payload load failed: %s", strerror(error));
		free(loaded);
		close(root_fd);
		return 1;
	}

	/* Stages the units, and the kernel when the tarball has one. */
	printf("STEP staging\n");
	fflush(stdout);
	memset(&stage, 0, sizeof(stage));
	error = base_stage_units(root_fd, PAYLOAD_TARBALL, loaded, &stage);
	found = payload_find(&loaded->payload, "boot/vmunix", &member);
	if (error == 0 && found == 0)
		error = base_stage_kernel(root_fd, PAYLOAD_TARBALL, loaded);
	if (error != 0) {
		fprintf(stderr, "sysinst: stage failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: stage failed: %s", strerror(error));
		free(stage.ops);
		free(loaded);
		close(root_fd);
		return 1;
	}

	/* Stops at the plan when only that was asked. */
	if (dry_run) {
		printf("DRY-RUN %lu operations planned\n", (unsigned long)stage.count);
		(void)unlinkat(root_fd, BASE_STAGE_KERNEL_REL, 0);
		base_clear_stage_tree(root_fd);
		free(stage.ops);
		free(loaded);
		close(root_fd);
		return 0;
	}

	/* Puts the units in their places. */
	printf("STEP applying\n");
	fflush(stdout);
	error = base_apply_rootfs(root_fd, &stage);
	free(stage.ops);
	if (error != 0) {
		fprintf(stderr, "sysinst: apply failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: apply failed: %s", strerror(error));
		free(loaded);
		close(root_fd);
		return 1;
	}

	/* Puts the kernel in its place, the previous one kept as the old one. */
	if (found == 0) {
		error = su_kernel_apply(root_fd, BASE_STAGE_KERNEL_REL);
		if (error != 0) {
			fprintf(stderr, "sysinst: kernel apply failed: %s\n", strerror(error));
			syslog(LOG_ERR, "sysinst: kernel apply failed: %s", strerror(error));
			free(loaded);
			close(root_fd);
			return 1;
		}
	}
	free(loaded);

	/* Records the release, which both parts now are of. */
	base_fill_version(&latest, &next_version);
	base_kernel_digest_hex(root_fd, next_version.kernel_sha256);
	(void)su_version_write(root_fd, SYSINST_VERSION_REL, &next_version);
	(void)su_records_write_unit_version(root_fd, SYSINST_BASE_PKG, latest.tag);
	base_finish_rootfs(root_fd);

	/* Tells that the new kernel is for the next boot. */
	printf("DONE reboot-required\n");
	printf("Upgrade complete (%s). Please reboot to run the new kernel.\n", latest.tag);
	fflush(stdout);
	close(root_fd);

	/* Succeeded: the system is upgraded. */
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
	if (path_class == SU_CLASS_CONFIG_ETC) {
		/* An existing configuration file stays as the administrator left it; the new one is put beside it. */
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

	/* Reports whether every unit is staged. */
	return error;
}

/*
 * Copies the kernel out of a tarball to the stage, and checks the copy against
 * the index's size and SHA-256.  Returns 0 or an errno value; the system's
 * kernel is not touched.
 */
static int
base_stage_kernel(
	int root_fd,
	const char *tarball,
	const struct base_tarball *loaded)
{
	const struct index_boot *record;
	char member_name[PAYLOAD_NAME_MAX];
	uint8_t buffer[8192];
	uint8_t digest[32];
	uint64_t remaining;
	size_t chunk;
	ssize_t count;
	unsigned slot;
	int kernel_fd;
	int stage_fd;
	int difference;
	int error;

	/* The index's record of the kernel: the boot file that goes to /boot/vmunix. */
	record = NULL;
	for (slot = 0;
	     slot < loaded->index.boot_count;
	     slot++) {
		difference = strcmp(loaded->index.boot[slot].place, "/boot/vmunix");
		if (difference == 0) {
			record = &loaded->index.boot[slot];
			break;
		}
	}
	if (record == NULL) {
		fprintf(stderr, "sysinst: the tarball has no kernel\n");
		syslog(LOG_ERR, "sysinst: the tarball has no kernel");
		return ENOENT;
	}

	/* The kernel in the tarball, of the size the index gives. */
	snprintf(member_name, sizeof(member_name), "boot/%s", record->name);
	error = payload_open_from(tarball, &loaded->payload, member_name, record->bytes, &kernel_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: kernel open failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: kernel open failed: %s", strerror(error));
		return error;
	}

	/* The stage's file for it. */
	stage_fd = openat(root_fd, BASE_STAGE_KERNEL_REL, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (stage_fd < 0) {
		error = errno;
		close(kernel_fd);
		fprintf(stderr, "sysinst: kernel stage open failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: kernel stage open failed: %s", strerror(error));
		return error;
	}

	/* Copies the kernel's bytes. */
	error = 0;
	remaining = record->bytes;
	while (remaining > 0U) {
		chunk = sizeof(buffer);
		if (remaining < chunk)
			chunk = (size_t)remaining;
		count = read(kernel_fd, buffer, chunk);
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
	close(kernel_fd);
	if (error == 0 && fsync(stage_fd) != 0)
		error = errno;
	close(stage_fd);

	/* The copy is the kernel the index names. */
	if (error == 0) {
		error = su_records_sha256_file(root_fd, BASE_STAGE_KERNEL_REL, digest);
		if (error == 0) {
			difference = memcmp(digest, record->sha256, sizeof(digest));
			if (difference != 0)
				error = EBADMSG;
		}
	}
	if (error != 0) {
		(void)unlinkat(root_fd, BASE_STAGE_KERNEL_REL, 0);
		fprintf(stderr, "sysinst: kernel extract failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: kernel extract failed: %s", strerror(error));
		return error;
	}

	/* Succeeded: the kernel is staged. */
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
 * Ends the change of the root file system: forgets the journal and the stage,
 * makes the files reach the disk, and removes the old copies of the files the
 * release moved, with the lists that came with it.  A failure of the removal
 * is reported by the pass itself and does not undo the upgrade; the next boot
 * looks again.
 */
static void
base_finish_rootfs(
	int root_fd)
{
	struct su_prune_options options;
	const char *root;
	int difference;

	/* Forgets the journal and what was staged. */
	(void)unlinkat(root_fd, BASE_JOURNAL_REL, 0);
	(void)unlinkat(root_fd, BASE_STAGE_KERNEL_REL, 0);
	base_clear_stage_tree(root_fd);
	sync();

	/* The prune pass works on the root as the running system's, which is "" for "/". */
	root = su_root();
	difference = strcmp(root, "/");
	if (difference == 0)
		root = "";

	/* Removes the old copies of the files that moved. */
	printf("STEP pruning\n");
	fflush(stdout);
	memset(&options, 0, sizeof(options));
	options.root = root;
	options.force = 1;
	(void)su_prune_moved(&options);
	sync();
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
 * Asks for the newest release that has the whole system's tarball, the
 * nightly builds among them when prereleases is not 0 (whatever
 * /etc/installer-helper.conf says).  The reason of a failure goes to the
 * standard error.  Returns 0 with the release, ENOENT when none is offered, or
 * the error.
 */
static int
base_query_latest(
	int prereleases,
	struct release_asset *latest)
{
	struct release_asset *list;
	unsigned count;
	int error;

	/* The room for the releases. */
	memset(latest, 0, sizeof(*latest));
	list = calloc(RELEASE_LIST_MAX, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* The releases, newest first; the first is the newest. */
	error = payload_release_list(stderr, -1, prereleases, list, RELEASE_LIST_MAX, &count);
	if (error == 0 && count == 0U)
		error = ENOENT;
	if (error == 0)
		*latest = list[0];
	free(list);

	/* Reports why there is no release, or that there is one. */
	return error;
}

/*
 * Writes the path of a part's downloaded tarball (or its partial download)
 * in the helper's directory: kernel.tar, rootfs.tar, system.tar.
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

/*
 * Asks the release server for the description of the releases and chooses the
 * release a part is taken from.  Reports why there is none.  Returns 0 with
 * the release, or 1.
 */
static int
base_choose_release(
	const char *part,
	int nightly,
	const char *version,
	struct release_config *config,
	struct su_base_target *target)
{
	unsigned offered;
	char *text;
	size_t length;
	int error;

	/* The settings of the releases. */
	error = payload_settings(config);
	if (error != 0) {
		fprintf(stderr, "sysinst: %s cannot be read: %s\n", RELEASE_CONFIG, strerror(error));
		return 1;
	}

	/* The description of the releases. */
	error = payload_release_text(stderr, -1, config, &text, &length);
	if (error != 0) {
		fprintf(stderr, "sysinst: release check failed: %s\n", strerror(error));
		return 1;
	}

	/* The release that fits. */
	error = su_base_choose(text, length, config, part, nightly, version, target, &offered);
	free(text);
	if (error == 0)
		return 0;

	/* Says why none does. */
	if (error == EINVAL) {
		fprintf(stderr, "sysinst: the description of the releases is not understood\n");
	} else if (error == ENOMEM) {
		fprintf(stderr, "sysinst: out of memory\n");
	} else if (offered == 0U) {
		fprintf(stderr, "sysinst: no release has the %s for this machine\n", part);
	} else if (version != NULL) {
		fprintf(stderr, "sysinst: no release named %s has the %s\n", version, part);
	} else if (nightly) {
		fprintf(stderr, "sysinst: no nightly build has the %s\n", part);
	} else {
		fprintf(stderr, "sysinst: no release offered (use -p)\n");
	}

	/* No release is chosen. */
	return 1;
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
 * Keeps the record of the kernel as the kernel's own: the root file system's
 * record can say which kernel came with it only until the root file system is
 * upgraded by itself.  A kernel with no record that fits has nothing to keep.
 */
static void
base_keep_kernel_record(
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
 * Stages and puts in place the root file system of a downloaded tarball.
 * Reports its steps.  Returns 0 or 1.
 */
static int
base_place_rootfs(
	int root_fd,
	const char *tarball,
	const struct base_tarball *loaded,
	const struct release_asset *release)
{
	struct su_version version;
	struct base_stage stage;
	int error;

	/* A root file system without units is not one. */
	if (loaded->index.unit_count == 0U) {
		fprintf(stderr, "sysinst: the tarball has no root file system\n");
		syslog(LOG_ERR, "sysinst: the tarball has no root file system");
		return 1;
	}

	/* Stages the units; nothing of the system is changed yet. */
	printf("STEP staging\n");
	fflush(stdout);
	memset(&stage, 0, sizeof(stage));
	error = base_stage_units(root_fd, tarball, loaded, &stage);
	if (error != 0) {
		fprintf(stderr, "sysinst: stage failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: stage failed: %s", strerror(error));
		free(stage.ops);
		base_clear_stage_tree(root_fd);
		return 1;
	}

	/* The kernel keeps its own record before the root file system's changes. */
	base_keep_kernel_record(root_fd);

	/* Puts the units in their places. */
	printf("STEP applying\n");
	fflush(stdout);
	error = base_apply_rootfs(root_fd, &stage);
	free(stage.ops);
	if (error != 0) {
		fprintf(stderr, "sysinst: apply failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: apply failed: %s", strerror(error));
		return 1;
	}

	/* Records the release the root file system is of; the kernel's record is its own. */
	base_fill_version(release, &version);
	(void)su_version_write(root_fd, SYSINST_VERSION_REL, &version);
	(void)su_records_write_unit_version(root_fd, SYSINST_BASE_PKG, release->tag);

	/* Ends the change. */
	base_finish_rootfs(root_fd);

	/* Succeeded: the root file system is upgraded. */
	return 0;
}

/*
 * Stages and puts in place the kernel of a downloaded tarball.  Reports its
 * steps.  Returns 0 or 1.
 */
static int
base_place_kernel(
	int root_fd,
	const char *tarball,
	const struct base_tarball *loaded,
	const struct release_asset *release)
{
	struct su_version version;
	int error;

	/* Stages the kernel; nothing of the system is changed yet. */
	printf("STEP staging\n");
	fflush(stdout);
	error = base_stage_kernel(root_fd, tarball, loaded);
	if (error != 0)
		return 1;

	/* Puts the kernel in its place, the previous one kept as the old one. */
	printf("STEP kernel\n");
	fflush(stdout);
	error = su_kernel_apply(root_fd, BASE_STAGE_KERNEL_REL);
	(void)unlinkat(root_fd, BASE_STAGE_KERNEL_REL, 0);
	if (error != 0) {
		fprintf(stderr, "sysinst: kernel apply failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: kernel apply failed: %s", strerror(error));
		return 1;
	}

	/* Records the release the kernel is of. */
	base_fill_version(release, &version);
	base_kernel_digest_hex(root_fd, version.kernel_sha256);
	error = su_version_write(root_fd, SYSINST_KERNEL_REL, &version);
	if (error != 0)
		syslog(LOG_WARNING, "sysinst: the kernel's record cannot be written: %s", strerror(error));
	sync();

	/* Succeeded: the kernel is upgraded. */
	return 0;
}

/*
 * The work of su_base_upgrade_part(): sets *downloaded once something was
 * downloaded, so that the caller removes it.  Returns 0 or 1.
 */
static int
base_part_run(
	const char *part,
	int nightly,
	const char *version,
	int force,
	int dry_run,
	int *downloaded)
{
	struct release_config config;
	struct su_base_target target;
	struct su_base_state state;
	struct base_tarball *loaded;
	char partial[BASE_PATH_MAX];
	char tarball[BASE_PATH_MAX];
	const char *name;
	int named;
	int root_fd;
	int current;
	int difference;
	int status;
	int error;

	/* Opens the base system and makes the places the upgrade works in. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		error = errno;
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(error));
		return 1;
	}
	error = base_ensure_dirs(root_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: cannot create work dirs: %s\n", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Chooses the release. */
	printf("STEP checking\n");
	fflush(stdout);
	status = base_choose_release(part, nightly, version, &config, &target);
	if (status != 0) {
		close(root_fd);
		return 1;
	}

	/* Leaves a part that is already what the release is. */
	named = nightly || version != NULL;
	current = base_part_is_current(root_fd, part, &target.asset, named, &state);
	if (current && !force) {
		printf("DONE up-to-date\n");
		printf("%s is at %s\n", part, state.version.tag);
		close(root_fd);
		return 0;
	}

	/* Stops at the plan when only that was asked. */
	if (dry_run) {
		printf("PLAN %s %s %s\n", part, target.asset.tag, target.asset.name);
		close(root_fd);
		return 0;
	}

	/* Downloads the asset; the tarball of the system is the part's when the release has no tarball of its own. */
	name = part;
	if (target.legacy)
		name = "system";
	base_tarball_path(name, ".part", partial, sizeof(partial));
	base_tarball_path(name, ".tar", tarball, sizeof(tarball));
	printf("STEP download %s %s\n", part, target.asset.tag);
	fflush(stdout);
	*downloaded = 1;
	error = payload_fetch_asset(stdout, -1, &config, &target.asset, partial, tarball);
	if (error != 0) {
		fprintf(stderr, "sysinst: download failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: download failed: %s", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Reads its members and its index. */
	loaded = calloc(1, sizeof(*loaded));
	if (loaded == NULL) {
		fprintf(stderr, "sysinst: out of memory\n");
		close(root_fd);
		return 1;
	}
	error = payload_load_from(tarball, &loaded->payload, &loaded->index, loaded->text, sizeof(loaded->text));
	if (error != 0) {
		fprintf(stderr, "sysinst: payload load failed: %s\n", strerror(error));
		syslog(LOG_ERR, "sysinst: payload load failed: %s", strerror(error));
		free(loaded);
		close(root_fd);
		return 1;
	}

	/* Stages the part and puts it in place. */
	difference = strcmp(part, "kernel");
	if (difference == 0)
		status = base_place_kernel(root_fd, tarball, loaded, &target.asset);
	else
		status = base_place_rootfs(root_fd, tarball, loaded, &target.asset);
	free(loaded);
	close(root_fd);
	if (status != 0)
		return 1;

	/* Tells that the part is for the next boot. */
	printf("DONE reboot-required\n");
	printf("%s upgraded (%s). Please reboot to run it.\n", part, target.asset.tag);
	fflush(stdout);

	/* Succeeded: the part is upgraded. */
	return 0;
}
