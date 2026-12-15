/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The package tool's configuration.
 *
 * The root is the directory every path of the system is under: empty for
 * the running system, or the directory a new system is being made in (-r
 * or PKG_ROOT, as the installer uses it, like DESTDIR).  The machine and
 * ABI a package must be made for are the running system's (uname), and
 * ROOT/etc/pkg.conf (or the file -c names, which is read as it is, not
 * under the root) may name the repository and override both:
 *
 *   REPO=URL
 *   ARCH=machine
 *   ABI=zedbsd:MAJOR
 *   FETCH=/path/of/the/download/program
 *
 * The repository defaults to the project's public package bucket.  PKG_REPO
 * in the environment overrides the file's REPO.
 */

#include "pkg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

/* The running system's base ABI is asked of the kernel where there is a sysctl to ask. */
#if defined(__has_include)
#if __has_include(<sys/sysctl.h>)
#include <sys/sysctl.h>
#define CONF_HAVE_SYSCTL 1
#endif
#endif

/* The file of settings, under the root. */
#define CONF_FILE		"/etc/pkg.conf"

/* The most the file may hold. */
#define CONF_FILE_MAX		(64U * 1024U)

/* The file that holds the base ABI version, under the root, and the most it may hold. */
#ifndef CONF_ABI_FILE
#define CONF_ABI_FILE		"/usr/share/zedbsd/abi-version"
#endif
#define CONF_ABI_FILE_MAX	64U

/* Where the packages are fetched from when nothing says otherwise. */
#define CONF_DEFAULT_REPO	"https://pub-963f6fc4b65f454bbbe43eb2389d3a1b.r2.dev/packages"

static unsigned conf_abi_from_kernel(void);
static unsigned conf_abi_from_file(const char *root);
static int conf_set_defaults(struct pkg_conf *conf);
static int conf_read_file(struct pkg_conf *conf, const char *settings);
static int conf_apply_line(struct pkg_conf *conf, char *line);
static int conf_store(char *target, size_t capacity, const char *value, const char *key);

/*
 * Fills the configuration in from the options, the environment and the
 * settings file.
 *
 * root is the argument of -r, or NULL for none; PKG_ROOT is used when
 * there is none.  settings is the argument of -c, the file of settings to
 * read in place of ROOT/etc/pkg.conf, or NULL for none; a file that is
 * named has to exist.
 */
int
conf_init(
	struct pkg_conf *conf,
	const char *root,
	const char *settings)
{
	const char *environment;
	size_t length;
	int error;

	/* Clears the configuration. */
	memset(conf, 0, sizeof(*conf));

	/* Takes the root from the option, else from the environment. */
	if (root == NULL || root[0] == '\0')
		root = getenv("PKG_ROOT");
	if (root != NULL && root[0] != '\0') {
		length = strlen(root);
		if (length >= PKG_PATH_MAX / 2U) {
			pkg_error("%s: root path too long", root);
			return ENAMETOOLONG;
		}
		memcpy(conf->root, root, length + 1U);
		conf->root_given = 1;

		/* A root's trailing slashes are not part of it ("/" alone is the empty root). */
		while (length > 0U && conf->root[length - 1U] == '/') {
			conf->root[length - 1U] = '\0';
			length--;
		}
	}

	/* Takes the running system's machine and ABI. */
	error = conf_set_defaults(conf);
	if (error != 0)
		return error;

	/* Reads the settings file, which may be absent. */
	error = conf_read_file(conf, settings);
	if (error != 0)
		return error;

	/* The environment's repository overrides the file's. */
	environment = getenv("PKG_REPO");
	if (environment != NULL && environment[0] != '\0') {
		error = conf_store(conf->repo, sizeof(conf->repo), environment, "PKG_REPO");
		if (error != 0)
			return error;
	}

	/* Succeeded: the configuration is complete. */
	return 0;
}

/*
 * Refuses a command that writes the system unless the user may.
 *
 * Writing the running system is root's.  When a root was asked for, the
 * directory is the user's own to write and any user may.
 */
int
conf_require_writer(
	const struct pkg_conf *conf)
{
	uid_t user;

	/* A root directory of the user's own needs no privilege. */
	if (conf->root_given)
		return 0;

	/* The running system is root's. */
	user = geteuid();
	if (user != 0) {
		pkg_error("this command writes the system: run it as root, or give -r ROOT");
		return EPERM;
	}

	/* Succeeded: the user may write. */
	return 0;
}

/*
 * Tells the base ABI version of the system the packages are for.
 *
 * It is the version the root's files carry: ROOT/usr/share/zedbsd/abi-version,
 * where the root is the argument of -r or PKG_ROOT, or the running system's
 * own files when there is none.  The base ABI is mostly the C library's
 * symbols, headers and structures, which belong to the files and not to the
 * kernel (the kernel is replaced by itself), so the running kernel's answer is
 * not used here.  A base that has no file (one from before the version
 * existed) is 1.
 */
unsigned
conf_base_abi(
	const struct pkg_conf *conf)
{
	unsigned version;

	/* The root's own file, or the running system's when there is no root. */
	version = conf_abi_from_file(conf->root);
	if (version == 0U)
		version = 1U;

	/* Reports the version. */
	return version;
}

/*
 * Explains a refusal for a base ABI when the running kernel is newer than the
 * system's files.
 *
 * That is the one case where the kernel's answer helps the reader: the kernel
 * was replaced and the files of the base system were not.  Nothing is written
 * for a root of its own (its files are another system's), or when the kernel
 * is not newer or does not say.
 */
void
conf_base_abi_note(
	const struct pkg_conf *conf)
{
	unsigned from_kernel;
	unsigned from_file;

	/* A root of its own is not the running system. */
	if (conf->root[0] != '\0')
		return;

	/* Asks the kernel; one that does not say has nothing to add. */
	from_kernel = conf_abi_from_kernel();
	if (from_kernel == 0U)
		return;

	/* A base without the file is 1, as conf_base_abi tells. */
	from_file = conf_base_abi(conf);
	if (from_kernel <= from_file)
		return;

	/* Tells the way out: the kernel is newer than the files. */
	fprintf(stderr, "sysinst: note: the running kernel is base ABI %u but the system's files are base ABI %u; upgrade the root file system (sysinst upgrade rootfs)\n", from_kernel, from_file);
}

/* Asks the kernel for kern.abiversion; returns 0 when it does not say. */
static unsigned
conf_abi_from_kernel(
	void)
{
#ifdef SYSINST_TEST_KERNEL_ABI
	/* A test build names the kernel's answer. */
	return (unsigned)(SYSINST_TEST_KERNEL_ABI);
#elif defined(CONF_HAVE_SYSCTL)
	int mib[2];
	int value;
	size_t size;
	int error;

	/* Reads the kernel's version, an int. */
	mib[0] = CTL_KERN;
	mib[1] = KERN_ABIVERSION;
	value = 0;
	size = sizeof(value);
	error = sysctl(mib, 2U, &value, &size, NULL, 0U);
	if (error != 0 || size != sizeof(value) || value <= 0)
		return 0U;

	/* Succeeded: the kernel's version is known. */
	return (unsigned)value;
#else
	return 0U;
#endif
}

/* Reads ROOT/usr/share/zedbsd/abi-version; returns 0 when it is absent or not a version. */
static unsigned
conf_abi_from_file(
	const char *root)
{
	char path[PKG_PATH_MAX];
	struct stat status;
	char *text;
	size_t length;
	unsigned version;
	int error;

	/* An absent file is a base from before the version existed (no complaint). */
	error = pkg_join(path, sizeof(path), root, CONF_ABI_FILE);
	if (error != 0)
		return 0U;
	error = stat(path, &status);
	if (error != 0)
		return 0U;

	/* Reads the one line. */
	error = pkg_read_file(path, CONF_ABI_FILE_MAX, &text, &length);
	if (error != 0)
		return 0U;
	while (length > 0U && (text[length - 1U] == '\n' || text[length - 1U] == '\r'))
		length--;
	error = pkg_parse_positive(text, length, &version);
	free(text);
	if (error != 0) {
		pkg_warning("%s: not a base ABI version", path);
		return 0U;
	}

	/* Succeeded: the root's version is known. */
	return version;
}

/* Takes the running system's machine and ABI from uname, and the default repository. */
static int
conf_set_defaults(
	struct pkg_conf *conf)
{
	struct utsname name;
	size_t used;
	size_t length;
	int error;

	/* Asks the system for its machine and release. */
	error = uname(&name);
	if (error != 0) {
		error = errno;
		pkg_error("uname: %s", strerror(error));
		return error;
	}

	/* The machine is the architecture a package names. */
	error = conf_store(conf->arch, sizeof(conf->arch), name.machine, "machine");
	if (error != 0)
		return error;

	/* The repository is the project's, until the settings file or PKG_REPO says another. */
	error = conf_store(conf->repo, sizeof(conf->repo), CONF_DEFAULT_REPO, "REPO");
	if (error != 0)
		return error;

	/* The ABI is "zedbsd:" and the release's major number. */
	memcpy(conf->abi, "zedbsd:", 8U);
	used = strlen(conf->abi);
	length = 0;
	while (name.release[length] >= '0' && name.release[length] <= '9') {
		if (used + 1U >= sizeof(conf->abi))
			break;
		conf->abi[used] = name.release[length];
		used++;
		length++;
	}
	conf->abi[used] = '\0';

	/* A release with no leading number is the zeroth. */
	if (length == 0U)
		memcpy(conf->abi + used, "0", 2U);

	/* Succeeded: the defaults are set. */
	return 0;
}

/* Reads the file -c names, else ROOT/etc/pkg.conf when it exists. */
static int
conf_read_file(
	struct pkg_conf *conf,
	const char *settings)
{
	char path[PKG_PATH_MAX];
	struct stat status;
	char *text;
	char *line;
	char *newline;
	size_t length;
	int error;

	/* A file named by -c is read as it is, and has to be there. */
	if (settings != NULL) {
		length = strlen(settings);
		if (length >= sizeof(path)) {
			pkg_error("%s: path too long", settings);
			return ENAMETOOLONG;
		}
		memcpy(path, settings, length + 1U);
	} else {
		/* Names the file under the root. */
		error = pkg_join(path, sizeof(path), conf->root, CONF_FILE);
		if (error != 0)
			return error;

		/* A system with no settings file keeps the defaults. */
		error = stat(path, &status);
		if (error != 0 && errno == ENOENT)
			return 0;
	}

	/* Reads the file. */
	error = pkg_read_file(path, CONF_FILE_MAX, &text, &length);
	if (error != 0)
		return error;

	/* Applies each line. */
	line = text;
	while (*line != '\0') {
		newline = strchr(line, '\n');
		if (newline != NULL)
			*newline = '\0';
		error = conf_apply_line(conf, line);
		if (error != 0) {
			free(text);
			return error;
		}
		if (newline == NULL)
			break;
		line = newline + 1;
	}

	/* Frees the text. */
	free(text);

	/* Succeeded: the file's settings are applied. */
	return 0;
}

/* Applies one KEY=value line; a comment, a blank line and an unknown key are passed over. */
static int
conf_apply_line(
	struct pkg_conf *conf,
	char *line)
{
	char *value;
	char *end;
	int difference;
	int error;

	/* A blank line or a comment says nothing. */
	while (*line == ' ' || *line == '\t')
		line++;
	if (*line == '\0' || *line == '#')
		return 0;

	/* Splits the key from its value at the equals sign. */
	value = strchr(line, '=');
	if (value == NULL)
		return 0;
	*value = '\0';
	value++;

	/* Trims the spaces and the carriage return that end the value. */
	end = value + strlen(value);
	while (end > value &&
	       (end[-1] == ' ' ||
		end[-1] == '\t' ||
		end[-1] == '\r')) {
		end--;
		*end = '\0';
	}

	/* Stores the value of a key the tool knows. */
	error = 0;
	difference = strcmp(line, "REPO");
	if (difference == 0) {
		error = conf_store(conf->repo, sizeof(conf->repo), value, "REPO");
	} else {
		difference = strcmp(line, "ARCH");
		if (difference == 0) {
			error = conf_store(conf->arch, sizeof(conf->arch), value, "ARCH");
		} else {
			difference = strcmp(line, "ABI");
			if (difference == 0) {
				error = conf_store(conf->abi, sizeof(conf->abi), value, "ABI");
			} else {
				difference = strcmp(line, "FETCH");
				if (difference == 0)
					error = conf_store(conf->fetch, sizeof(conf->fetch), value, "FETCH");
			}
		}
	}
	if (error != 0)
		return error;

	/* Succeeded: the line is applied. */
	return 0;
}

/* Copies a value into a setting, refusing one that does not fit. */
static int
conf_store(
	char *target,
	size_t capacity,
	const char *value,
	const char *key)
{
	size_t length;

	/* The value and its NUL must fit. */
	length = strlen(value);
	if (length >= capacity) {
		pkg_error("%s: value too long", key);
		return ENAMETOOLONG;
	}

	/* Copies the value. */
	memcpy(target, value, length + 1U);

	/* Succeeded: the setting is stored. */
	return 0;
}
