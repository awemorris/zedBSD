/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The packages the system's image has by default.
 *
 * The root file system of a release lists them, one name a line, in
 * /usr/share/zedbsd/image-packages.  An upgrade of the root file system
 * replaces the files of the image but not the packages that are not in it
 * (they come from the package repository), so after an upgrade the system may
 * lack a default package that the new image has, or that the old image did not
 * have.  This step installs the ones that are missing, from the repository's
 * newest version.
 *
 * A package that was installed once is not installed again after the person
 * takes it off: the names handled are kept in
 * /var/db/sysinst/image-packages.done, one name a line.  A name is handled
 * when its package is installed (at the time of a step) or was installed by a
 * step.  A package that is not installed and not in the file is a candidate.
 */

#include "pkg.h"
#include "report.h"
#include "sysinst.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

/* The most the list of the image's packages, and the record of the handled ones, may hold; the names in either, and the longest one. */
#define DEFAULTS_LIST_MAX	8192U
#define DEFAULTS_NAMES_MAX	128U

/* The files, under the base system's root. */
#define DEFAULTS_LIST_REL	"usr/share/zedbsd/image-packages"
#define DEFAULTS_DONE_REL	"var/db/sysinst/image-packages.done"

/*
 * A list of package names read from a file, each a line.
 *
 * The names point into the text, which is cut up in place.
 */
struct defaults_names {
	char text[DEFAULTS_LIST_MAX + 1U];
	char *name[DEFAULTS_NAMES_MAX];
	unsigned count;
};

static int defaults_read(int root_fd, const char *rel, struct defaults_names *names);
static int defaults_has(const struct defaults_names *names, const char *name);
static int defaults_write_done(int root_fd, const struct defaults_names *handled);

/*
 * Installs the default packages that the system lacks.
 *
 * With dry_run the ones that would be installed are only listed, a line each of
 * the plan.  installed is set to the number of packages installed
 * (or listed).  A failure is told with a warning that names the packages and
 * the command that installs them, and is logged.  Returns 0 when every default
 * package is handled (or there is no list), and 1 when a package could not be
 * installed or the repository could not be read.
 */
int
su_defaults_run(
	int dry_run,
	unsigned *installed)
{
	struct pkg_conf conf;
	struct defaults_names *list;
	struct defaults_names *done;
	char *candidate[DEFAULTS_NAMES_MAX];
	char failed[DEFAULTS_LIST_MAX];
	unsigned wanted;
	unsigned i;
	size_t used;
	int root_fd;
	int present;
	int handled;
	int status;
	int error;

	/* Nothing is installed yet. */
	*installed = 0;
	status = 0;

	/* The base system and the two lists. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return 0;
	list = calloc(1, sizeof(*list));
	done = calloc(1, sizeof(*done));
	if (list == NULL || done == NULL) {
		free(list);
		free(done);
		close(root_fd);
		fprintf(stderr, "sysinst: out of memory\n");
		return 1;
	}
	error = defaults_read(root_fd, DEFAULTS_LIST_REL, list);
	if (error != 0 || list->count == 0U) {
		free(list);
		free(done);
		close(root_fd);
		return 0;
	}
	(void)defaults_read(root_fd, DEFAULTS_DONE_REL, done);

	/* The configuration of the packages of the base system. */
	umask(022);
	error = conf_init(&conf, su_package_root(NULL), NULL);
	if (error != 0) {
		free(list);
		free(done);
		close(root_fd);
		return 1;
	}

	/* Each name: one that is installed is handled, one handled before and taken off is left, any other is wanted. */
	wanted = 0;
	for (i = 0;
	     i < list->count;
	     i++) {
		present = db_exists(&conf, list->name[i]);
		handled = defaults_has(done, list->name[i]);
		if (present) {
			if (!handled && done->count < DEFAULTS_NAMES_MAX) {
				done->name[done->count] = list->name[i];
				done->count++;
			}
			continue;
		}
		if (handled)
			continue;
		candidate[wanted] = list->name[i];
		wanted++;
	}

	/* Lists what would be installed. */
	if (dry_run) {
		for (i = 0;
		     i < wanted;
		     i++)
			report_plan_default(candidate[i]);
		*installed = wanted;
		free(list);
		free(done);
		close(root_fd);
		return 0;
	}

	/* Installs the wanted packages, with what they need, from the repository's newest versions. */
	if (wanted > 0U) {
		error = conf_require_writer(&conf);
		if (error == 0)
			error = repo_install(&conf, candidate, (int)wanted);
		if (error != 0)
			status = 1;

		/* One that cannot be had must not keep the others out: after a failure each one that is still missing is tried by itself. */
		if (error != 0 && wanted > 1U) {
			for (i = 0;
			     i < wanted;
			     i++) {
				present = db_exists(&conf, candidate[i]);
				if (!present)
					(void)repo_install(&conf, &candidate[i], 1);
			}
		}
	}

	/* Each wanted package that is installed now is handled; the others are told. */
	failed[0] = '\0';
	used = 0;
	for (i = 0;
	     i < wanted;
	     i++) {
		present = db_exists(&conf, candidate[i]);
		if (present) {
			if (done->count < DEFAULTS_NAMES_MAX) {
				done->name[done->count] = candidate[i];
				done->count++;
			}
			(*installed)++;
			continue;
		}
		if (used + strlen(candidate[i]) + 2U < sizeof(failed)) {
			if (used > 0U) {
				failed[used] = ' ';
				used++;
			}
			memcpy(failed + used, candidate[i], strlen(candidate[i]) + 1U);
			used += strlen(candidate[i]);
		}
	}

	/* Keeps the names that are handled. */
	error = defaults_write_done(root_fd, done);
	if (error != 0)
		syslog(LOG_WARNING, "sysinst: the default packages' record cannot be written: %s", strerror(error));

	/* Tells the packages that could not be installed. */
	if (failed[0] != '\0') {
		report_warning("default packages not installed: %s (run sysinst install %s)", failed, failed);
		syslog(LOG_WARNING, "sysinst: default packages not installed: %s", failed);
		status = 1;
	}
	free(list);
	free(done);
	close(root_fd);

	/* Reports whether every default package is handled. */
	return status;
}

/*
 * Reads a list of names from a file of the base system, one a line.  A line
 * that is blank, a comment, or not a package name is left out.  A file that is
 * not there is an empty list.  Returns 0 or an errno value.
 */
static int
defaults_read(
	int root_fd,
	const char *rel,
	struct defaults_names *names)
{
	char *line;
	char *next;
	char *end;
	ssize_t count;
	int fd;
	int valid;
	int error;

	/* The file. */
	names->count = 0;
	fd = openat(root_fd, rel, O_RDONLY | O_NOFOLLOW);
	if (fd < 0) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}
	count = read(fd, names->text, DEFAULTS_LIST_MAX);
	error = errno;
	close(fd);
	if (count < 0)
		return error;
	names->text[count] = '\0';

	/* Each line. */
	line = names->text;
	while (*line != '\0' && names->count < DEFAULTS_NAMES_MAX) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next = '\0';
			next++;
		} else {
			next = line + strlen(line);
		}

		/* A line with blanks around the name is cut to the name. */
		while (*line == ' ' || *line == '\t')
			line++;
		end = line + strlen(line);
		while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
			end--;
			*end = '\0';
		}

		/* A package name is kept. */
		valid = 0;
		if (line[0] != '\0' && line[0] != '#')
			valid = pkg_name_valid(line);
		if (valid) {
			names->name[names->count] = line;
			names->count++;
		}
		line = next;
	}

	/* Succeeded: the names are read. */
	return 0;
}

/* Tells whether a name is among the names. */
static int
defaults_has(
	const struct defaults_names *names,
	const char *name)
{
	unsigned i;
	int difference;

	/* Compares the name with each. */
	for (i = 0;
	     i < names->count;
	     i++) {
		difference = strcmp(names->name[i], name);
		if (difference == 0)
			return 1;
	}

	/* The name is not there. */
	return 0;
}

/*
 * Writes the record of the handled names whole: to a file beside it, which is
 * then renamed over it.  Returns 0 or an errno value.
 */
static int
defaults_write_done(
	int root_fd,
	const struct defaults_names *handled)
{
	static const char *const directories[] = { "var", "var/db", "var/db/sysinst" };
	unsigned i;
	size_t length;
	ssize_t written;
	int fd;
	int error;

	/* The directory it is in. */
	for (i = 0;
	     i < sizeof(directories) / sizeof(directories[0]);
	     i++) {
		error = mkdirat(root_fd, directories[i], 0755);
		if (error != 0 && errno != EEXIST)
			return errno;
	}

	/* The file, written whole under another name. */
	(void)unlinkat(root_fd, DEFAULTS_DONE_REL ".new", 0);
	fd = openat(root_fd, DEFAULTS_DONE_REL ".new", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
	if (fd < 0)
		return errno;
	error = 0;
	for (i = 0;
	     i < handled->count && error == 0;
	     i++) {
		length = strlen(handled->name[i]);
		written = write(fd, handled->name[i], length);
		if (written != (ssize_t)length)
			error = EIO;
		if (error == 0 && write(fd, "\n", 1U) != 1)
			error = EIO;
	}
	if (error == 0 && fsync(fd) != 0)
		error = errno;
	if (close(fd) != 0 && error == 0)
		error = errno;
	if (error != 0) {
		(void)unlinkat(root_fd, DEFAULTS_DONE_REL ".new", 0);
		return error;
	}

	/* Put in its place. */
	error = renameat(root_fd, DEFAULTS_DONE_REL ".new", root_fd, DEFAULTS_DONE_REL);
	if (error != 0)
		return errno;

	/* Succeeded: the record is written. */
	return 0;
}
