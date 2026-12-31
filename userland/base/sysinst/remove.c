/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Removing an installed package.
 *
 * A package that another installed package needs is not removed (-f
 * removes it anyway).  Each regular file the manifest lists is removed only
 * when its SHA-256 is still the recorded one: a file someone changed is
 * kept, with a warning, because it holds the user's work.  Symbolic links
 * are removed when they still point where the manifest says.  The
 * directories the install made (+DIRS) are removed when they are empty,
 * the innermost first, and the record goes last.  The package file of
 * that version that a repository download left in the cache is removed too.
 */

#include "pkg.h"
#include "report.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int uninstall_check_dependents(const struct pkg_conf *conf, const char *name);
static void uninstall_directories(const struct pkg_conf *conf, const char *name);

/*
 * Removes an installed package.
 *
 * Returns 0 when the package is removed (even if some changed files were
 * kept), and an errno value, after saying why, when it is not.
 */
int
uninstall_package(
	const struct pkg_conf *conf,
	const char *name)
{
	struct pkg_manifest manifest;
	struct pkg_meta meta;
	unsigned kept;
	size_t i;
	int installed;
	int meta_read;
	int error;

	/* The package has to be installed. */
	installed = db_exists(conf, name);
	if (!installed) {
		pkg_error("%s is not installed", name);
		return ENOENT;
	}

	/* A package another one needs stays, unless -f. */
	error = uninstall_check_dependents(conf, name);
	if (error != 0)
		return error;

	/*
	 * Reads the record.  A +META that cannot be read does not stop the
	 * removal (it may be what is wrong with the record); only the
	 * version is lost from the last line.
	 */
	meta_read = 1;
	error = db_load_meta(conf, name, &meta);
	if (error != 0) {
		meta_read = 0;
		memset(&meta, 0, sizeof(meta));
		memcpy(meta.name, name, strlen(name) + 1U);
		memcpy(meta.version, "?", 2U);
	}
	error = db_load_manifest(conf, name, &manifest);
	if (error != 0)
		return error;

	/* Removes each file and link the manifest lists. */
	kept = 0;
	for (i = 0; i < manifest.count; i++)
		kept += remove_entry(conf, name, &manifest.entry[i]);
	manifest_free(&manifest);

	/* Removes the directories the install made, when empty. */
	uninstall_directories(conf, name);

	/* Removes the record, which makes the package no longer installed. */
	error = db_remove(conf, name);
	if (error != 0)
		return error;

	/*
	 * Removes the package file the repository download left in the cache,
	 * which nothing needs now.  The version is known only when the record
	 * could be read.
	 */
	if (meta_read)
		repo_cache_forget_version(conf, meta.name, meta.version);

	/* Says what was done. */
	report_package_removed(meta.name, meta.version);
	if (kept > 0U)
		pkg_warning("%s: %u changed files were left in place", name, kept);

	/* Succeeded: the package is removed. */
	return 0;
}

/* Refuses to remove a package that another installed package needs, unless -f. */
static int
uninstall_check_dependents(
	const struct pkg_conf *conf,
	const char *name)
{
	struct pkg_names dependents;
	size_t i;
	int error;

	/* Finds the packages that list this one as a need. */
	memset(&dependents, 0, sizeof(dependents));
	error = db_dependents(conf, name, &dependents);
	if (error != 0) {
		pkg_names_free(&dependents);
		return error;
	}

	/* None needs it. */
	if (dependents.count == 0U) {
		pkg_names_free(&dependents);
		return 0;
	}

	/* -f goes on, and says what it breaks. */
	if (conf->force) {
		pkg_warning("%s is needed by %s", name, dependents.item[0]);
		if (dependents.count > 1U)
			pkg_warning("%s is needed by %lu more packages", name, (unsigned long)(dependents.count - 1U));
		pkg_names_free(&dependents);
		return 0;
	}

	/* Otherwise names them and stops. */
	fprintf(stderr, "sysinst: %s is needed by:", name);
	for (i = 0; i < dependents.count; i++)
		fprintf(stderr, " %s", dependents.item[i]);
	fprintf(stderr, " (-f removes it anyway)\n");
	pkg_names_free(&dependents);
	return EBUSY;
}

/*
 * Removes one file or link of a package.
 *
 * Returns 1 when the path was kept (it has changed since the install, or
 * could not be removed), else 0.  An update uses it for the files the new
 * version no longer has.
 */
unsigned
remove_entry(
	const struct pkg_conf *conf,
	const char *name,
	const struct pkg_entry *entry)
{
	char full[PKG_PATH_MAX];
	char target[PKG_PATH_MAX];
	struct stat status;
	uint8_t digest[32];
	ssize_t length;
	int difference;
	int error;

	/* Names the path in the system. */
	error = pkg_join(full, sizeof(full), conf->root, entry->path);
	if (error != 0)
		return 0;

	/* A path that is gone already is nothing to do. */
	error = lstat(full, &status);
	if (error != 0)
		return 0;

	/* A link is removed when it still points where the package made it. */
	if (entry->kind == PKG_ENTRY_LINK) {
		if (!S_ISLNK(status.st_mode)) {
			pkg_warning("%s: %s is no longer a link; left in place", name, entry->path);
			return 1;
		}
		length = readlink(full, target, sizeof(target) - 1U);
		if (length < 0) {
			pkg_warning("%s: %s: %s; left in place", name, entry->path, strerror(errno));
			return 1;
		}
		target[length] = '\0';
		difference = strcmp(target, entry->target);
		if (difference != 0) {
			pkg_warning("%s: %s points elsewhere now; left in place", name, entry->path);
			return 1;
		}
		error = unlink(full);
		if (error != 0) {
			pkg_warning("%s: %s: %s", name, entry->path, strerror(errno));
			return 1;
		}
		return 0;
	}

	/* A file is removed when it is still the file that was installed. */
	if (!S_ISREG(status.st_mode)) {
		pkg_warning("%s: %s is no longer a regular file; left in place", name, entry->path);
		return 1;
	}
	error = pkg_sha256_file(full, digest);
	if (error != 0) {
		pkg_warning("%s: %s: %s; left in place", name, entry->path, strerror(error));
		return 1;
	}
	difference = memcmp(digest, entry->digest, sizeof(digest));
	if (difference != 0) {
		pkg_warning("%s: %s has changed since the install; left in place", name, entry->path);
		return 1;
	}
	error = unlink(full);
	if (error != 0) {
		pkg_warning("%s: %s: %s", name, entry->path, strerror(errno));
		return 1;
	}

	/* The file is removed. */
	return 0;
}

/* Removes the directories the install made, the innermost first, those that are empty. */
static void
uninstall_directories(
	const struct pkg_conf *conf,
	const char *name)
{
	char full[PKG_PATH_MAX];
	struct pkg_names dirs;
	size_t i;
	int error;

	/* Reads +DIRS, one path a line; a record with none has no directory to remove. */
	memset(&dirs, 0, sizeof(dirs));
	error = db_load_dirs(conf, name, &dirs);
	if (error != 0) {
		pkg_names_free(&dirs);
		return;
	}

	/* Puts the paths in order, so that a directory comes after the ones inside it. */
	pkg_names_sort(&dirs);

	/* Removes each from the last, ignoring one that is not empty. */
	for (i = dirs.count; i > 0U; i--) {
		error = pkg_join(full, sizeof(full), conf->root, dirs.item[i - 1U]);
		if (error != 0)
			continue;
		(void)rmdir(full);
	}
	pkg_names_free(&dirs);
}
