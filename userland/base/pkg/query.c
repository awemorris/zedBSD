/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands that only read the records: list, info, which and verify.
 *
 * Any user may run them.  Their answers go to the standard output; what
 * went wrong goes to the standard error stream.
 */

#include "pkg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Lists the installed packages: name, version and comment, a line each.
 */
int
query_list(
	const struct pkg_conf *conf)
{
	struct pkg_names names;
	struct pkg_meta meta;
	size_t i;
	int error;

	/* Lists the records. */
	memset(&names, 0, sizeof(names));
	error = db_list(conf, &names);
	if (error != 0) {
		pkg_names_free(&names);
		return error;
	}

	/* Prints each package; one whose record is damaged is said so and the list goes on. */
	for (i = 0; i < names.count; i++) {
		error = db_load_meta(conf, names.item[i], &meta);
		if (error != 0) {
			printf("%-24s (record damaged)\n", names.item[i]);
			continue;
		}
		printf("%-24s %-16s %s\n", meta.name, meta.version, meta.comment);
	}

	/* Frees the list. */
	pkg_names_free(&names);

	/* Succeeded: the list is printed. */
	return 0;
}

/*
 * Shows one installed package: its +META, where it came from, how many
 * files it has and how large they are, and with files set its file list.
 */
int
query_info(
	const struct pkg_conf *conf,
	const char *name,
	int files)
{
	struct pkg_manifest manifest;
	struct pkg_meta meta;
	char *source;
	size_t source_length;
	size_t i;
	int installed;
	int error;

	/* The package has to be installed. */
	installed = db_exists(conf, name);
	if (!installed) {
		pkg_error("%s is not installed", name);
		return ENOENT;
	}

	/* Reads the record. */
	error = db_load_meta(conf, name, &meta);
	if (error != 0)
		return error;
	error = db_load_manifest(conf, name, &manifest);
	if (error != 0)
		return error;

	/* Prints the description. */
	printf("Name:      %s\n", meta.name);
	printf("Version:   %s\n", meta.version);
	printf("Origin:    %s\n", meta.origin);
	printf("Arch:      %s\n", meta.arch);
	printf("ABI:       %s\n", meta.abi);
	printf("Prefix:    %s\n", meta.prefix);
	printf("Comment:   %s\n", meta.comment);
	printf("WWW:       %s\n", meta.www);
	printf("License:   %s\n", meta.license);
	printf("Depends:   %s\n", meta.depends);

	/* Prints where it came from, when the record says. */
	error = db_read_file(conf, name, "+SOURCE", &source, &source_length);
	if (error == 0) {
		while (source_length > 0U && source[source_length - 1U] == '\n') {
			source[source_length - 1U] = '\0';
			source_length--;
		}
		printf("Source:    %s\n", source);
		free(source);
	}

	/* Prints how many files it has and how large they are. */
	printf("Files:     %lu\n", (unsigned long)manifest.count);
	printf("Flat size: %llu bytes\n", (unsigned long long)meta.flatsize);

	/* Lists the files when asked. */
	if (files) {
		printf("\n");
		for (i = 0; i < manifest.count; i++)
			printf("%s\n", manifest.entry[i].path);
	}

	/* Frees the manifest. */
	manifest_free(&manifest);

	/* Succeeded: the package is shown. */
	return 0;
}

/*
 * Tells which installed package a path belongs to.
 *
 * The path is absolute, as the system sees it (without the root given with
 * -r).  Returns ENOENT when no installed package lists it.
 */
int
query_which(
	const struct pkg_conf *conf,
	const char *path)
{
	struct pkg_names names;
	struct pkg_manifest manifest;
	struct pkg_meta meta;
	const struct pkg_entry *entry;
	size_t i;
	int error;

	/* The path has to be a plain absolute one. */
	error = pkg_path_plain(path);
	if (error != 0) {
		pkg_error("%s: give the absolute path, without '..' or a trailing slash", path);
		return EINVAL;
	}

	/* Lists the records. */
	memset(&names, 0, sizeof(names));
	error = db_list(conf, &names);
	if (error != 0) {
		pkg_names_free(&names);
		return error;
	}

	/* Looks for the path in each manifest. */
	for (i = 0; i < names.count; i++) {
		error = db_load_manifest(conf, names.item[i], &manifest);
		if (error != 0)
			continue;
		entry = manifest_find(&manifest, path);
		manifest_free(&manifest);
		if (entry == NULL)
			continue;

		/* Says which package has it. */
		error = db_load_meta(conf, names.item[i], &meta);
		if (error == 0)
			printf("%s was installed by %s-%s\n", path, meta.name, meta.version);
		else
			printf("%s was installed by %s\n", path, names.item[i]);
		pkg_names_free(&names);
		return 0;
	}

	/* No package has it. */
	pkg_names_free(&names);
	pkg_error("%s: no installed package lists this path", path);
	return ENOENT;
}

/*
 * Checks installed packages against their manifests.
 *
 * With a name, that package; with none, every installed package.  Each
 * problem is printed.  Returns EINVAL (the command's failure) when any
 * was found.
 */
int
query_verify(
	const struct pkg_conf *conf,
	const char *name)
{
	struct pkg_names names;
	struct pkg_manifest manifest;
	unsigned problems;
	size_t i;
	int installed;
	int error;

	/* Gathers the packages to check. */
	memset(&names, 0, sizeof(names));
	if (name != NULL) {
		installed = db_exists(conf, name);
		if (!installed) {
			pkg_error("%s is not installed", name);
			return ENOENT;
		}
		error = pkg_names_add(&names, name);
	} else {
		error = db_list(conf, &names);
	}
	if (error != 0) {
		pkg_names_free(&names);
		return error;
	}

	/* Checks each package, counting the problems. */
	problems = 0;
	for (i = 0; i < names.count; i++) {
		error = db_load_manifest(conf, names.item[i], &manifest);
		if (error != 0) {
			problems++;
			continue;
		}
		problems += manifest_verify(conf, names.item[i], &manifest);
		manifest_free(&manifest);
	}

	/* Frees the list. */
	pkg_names_free(&names);

	/* Any problem fails the command. */
	if (problems > 0U) {
		printf("%u problems found\n", problems);
		return EINVAL;
	}

	/* Succeeded: every package is as installed. */
	return 0;
}
