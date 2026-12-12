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

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int base_is_running_system(const char *package_root);
static int base_record_matches(int root_fd, const char *record, const char *digest, struct su_version *version);
static int base_kernel_digest(int root_fd, char digest[65]);
static void base_print_record(const char *part, const struct su_base_state *state);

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
