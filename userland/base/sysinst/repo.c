/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The repository: where packages come from.
 *
 * A repository is a directory with a subdirectory for each machine
 * (REPO/ARCH/).  That holds the INDEX, which lists the packages the
 * repository has (one line each, see meta.c), and the package files the
 * INDEX names.  Trust is as follows: the INDEX is taken over TLS (an
 * https URL; fetch checks the server's certificate), and each package file
 * is accepted only when its size and SHA-256 are the INDEX's, so a
 * package cannot be replaced without the INDEX being changed.  There is no
 * separate checksum of the INDEX.
 *
 * Downloads are made by the fetch program, run as a child process with
 * posix_spawn and the arguments "-q -o FILE URL"; sysinst does not speak
 * HTTP or TLS itself.  A download goes to a ".part" or ".tmp" name in the
 * cache, ROOT/var/pkg/cache/ARCH/, and is renamed to its name only when it
 * is whole and checked, so the cache never holds a half-made file under a
 * real name.  A user who does not write the system (searching, as an
 * ordinary user) gets a private directory under /tmp instead, which is
 * removed again.
 *
 * A file: URL (file:///dir) is a repository on a local disk and is read in
 * place, with no copy and no fetch.
 */

#include "pkg.h"
#include "report.h"

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The longest URL the tool builds: the repository, the machine and a file name. */
#define REPO_URL_MAX		1024U

/* The cache and the scratch directory of a user who does not write the system. */
#define REPO_CACHE_DIRECTORY	"/var/pkg/cache"
#define REPO_SCRATCH_PARENT	"/tmp"

/* How often the size of a file being downloaded is looked at, in nanoseconds. */
#define REPO_PROGRESS_NSEC	200000000L

/* The places the download program is looked for when the settings do not name it. */
#define REPO_FETCH_FIRST	"/bin/fetch"
#define REPO_FETCH_SECOND	"/usr/bin/fetch"

/*
 * The environment the download program runs with: only a search path.
 * The program needs nothing else, and a variable of the user's (a proxy
 * or a library path, say) does not leak into it.
 */
static char *const repo_fetch_environment[] = {
	"PATH=/bin:/usr/bin:/sbin:/usr/sbin",
	NULL
};

/* Where a repository is, as the tool uses it. */
enum repo_kind {
	REPO_REMOTE,
	REPO_LOCAL
};

static void repo_drop_reserved(struct pkg_index *index);
static int repo_kind_of(const struct pkg_conf *conf, enum repo_kind *kind);
static int repo_arch_valid(const char *arch);
static int repo_build_url(const struct pkg_conf *conf, const char *file, char *url, size_t capacity);
static int repo_local_path(const struct pkg_conf *conf, const char *file, char *path, size_t capacity);
static int repo_cache_path(const struct pkg_conf *conf, const char *file, char *path, size_t capacity);
static int repo_cache_prepare(const struct pkg_conf *conf, char *directory, size_t capacity, int *scratch);
static int repo_download(const struct pkg_conf *conf, const char *file, const char *output, const struct pkg_index_entry *entry);
static int repo_run_fetch(const struct pkg_conf *conf, const char *url, const char *output, const struct pkg_index_entry *entry);
static int repo_find_fetch(const struct pkg_conf *conf, const char **program);
static int repo_verify_package(const char *path, const struct pkg_index_entry *entry);
static void repo_unlink_quietly(const char *path);
static void repo_cache_unlink(const char *path);

/*
 * Loads the repository's INDEX for this machine into a structure.
 *
 * A remote repository's INDEX is downloaded to ROOT/var/pkg/cache/ARCH/
 * INDEX.tmp, read and, only if it is well formed, renamed to INDEX; a
 * malformed one is thrown away.  The command loads it once and hands it
 * to what needs it, so one run downloads it once.  The caller frees the
 * index with meta_index_free.  Returns an errno value, after saying why,
 * when it cannot be had.
 */
int
repo_load_index(
	const struct pkg_conf *conf,
	struct pkg_index *index)
{
	char directory[PKG_PATH_MAX];
	char temporary[PKG_PATH_MAX];
	char final[PKG_PATH_MAX];
	char *text;
	size_t length;
	enum repo_kind kind;
	int scratch;
	int error;

	/* Starts with no packages. */
	memset(index, 0, sizeof(*index));

	/* Checks the repository's URL and the machine's name, and sees what kind of place it is. */
	error = repo_kind_of(conf, &kind);
	if (error != 0)
		return error;

	/* A repository on a local disk is read where it is. */
	if (kind == REPO_LOCAL) {
		error = repo_local_path(conf, "INDEX", final, sizeof(final));
		if (error != 0)
			return error;
		error = pkg_read_file(final, PKG_INDEX_FILE_MAX, &text, &length);
		if (error != 0)
			return error;
		error = meta_index_parse(text, length, index);
		free(text);
		if (error != 0) {
			meta_index_free(index);
			return error;
		}
		repo_drop_reserved(index);

		/* Succeeded: the index of the local repository is read. */
		return 0;
	}

	/* Finds a directory to download into. */
	error = repo_cache_prepare(conf, directory, sizeof(directory), &scratch);
	if (error != 0)
		return error;

	/* Names the temporary and the final file there. */
	error = pkg_join(temporary, sizeof(temporary), directory, "/INDEX.tmp");
	if (error != 0)
		return error;
	error = pkg_join(final, sizeof(final), directory, "/INDEX");
	if (error != 0)
		return error;

	/* Downloads the index. */
	repo_unlink_quietly(temporary);
	error = repo_download(conf, "INDEX", temporary, NULL);
	if (error != 0) {
		repo_unlink_quietly(temporary);
		if (scratch)
			(void)pkg_remove_tree(directory);
		return error;
	}

	/* Reads it. */
	error = pkg_read_file(temporary, PKG_INDEX_FILE_MAX, &text, &length);
	if (error != 0) {
		repo_unlink_quietly(temporary);
		if (scratch)
			(void)pkg_remove_tree(directory);
		return error;
	}
	error = meta_index_parse(text, length, index);
	free(text);
	if (error != 0) {
		pkg_error("the repository's INDEX is damaged; it was not used");
		meta_index_free(index);
		repo_unlink_quietly(temporary);
		if (scratch)
			(void)pkg_remove_tree(directory);
		return error;
	}

	/* The names of the base system are not packages. */
	repo_drop_reserved(index);

	/* Keeps the good index in the cache; a scratch directory is only for this run. */
	if (scratch) {
		(void)pkg_remove_tree(directory);
	} else {
		error = rename(temporary, final);
		if (error != 0) {
			error = errno;
			pkg_warning("%s: the index could not be kept: %s", final, strerror(error));
		}
	}

	/* Succeeded: the repository's index is read. */
	return 0;
}

/*
 * Loads the INDEX that an earlier load kept, without going to the network.
 *
 * A repository on a local disk is read where it is.  For a remote one the
 * file is ROOT/var/pkg/cache/ARCH/INDEX; a system that never loaded one has
 * none, and then nothing is said and ENOENT is returned.  The caller frees
 * the index with meta_index_free.
 */
int
repo_cached_index(
	const struct pkg_conf *conf,
	struct pkg_index *index)
{
	char path[PKG_PATH_MAX];
	struct stat status;
	char *text;
	size_t length;
	enum repo_kind kind;
	int error;

	/* Starts with no packages. */
	memset(index, 0, sizeof(*index));

	/* Checks the repository's URL and the machine's name, and sees what kind of place it is. */
	error = repo_kind_of(conf, &kind);
	if (error != 0)
		return error;

	/* Names the file: where the local repository is, or where the cache keeps it. */
	if (kind == REPO_LOCAL)
		error = repo_local_path(conf, "INDEX", path, sizeof(path));
	else
		error = repo_cache_path(conf, "INDEX", path, sizeof(path));
	if (error != 0)
		return error;

	/* A cache that was never filled is not a failure to report. */
	error = stat(path, &status);
	if (error != 0 && errno == ENOENT)
		return ENOENT;

	/* Reads and parses it. */
	error = pkg_read_file(path, PKG_INDEX_FILE_MAX, &text, &length);
	if (error != 0)
		return error;
	error = meta_index_parse(text, length, index);
	free(text);
	if (error != 0) {
		meta_index_free(index);
		return error;
	}

	/* The names of the base system are not packages. */
	repo_drop_reserved(index);

	/* Succeeded: the index is read. */
	return 0;
}

/*
 * Gets a package file of the repository and checks it against the INDEX.
 *
 * The file's size and SHA-256 must be the entry's.  A remote file is
 * downloaded into the cache (one already there that is right is used
 * again) and the path in the cache is given back; a file of a local
 * repository is checked where it is and its own path is given back.  A
 * download that is wrong is removed.  Returns EBADMSG for a file that does
 * not match, and another errno value for other failures, after saying why.
 */
int
repo_fetch_package(
	const struct pkg_conf *conf,
	const struct pkg_index_entry *entry,
	char *path,
	size_t capacity)
{
	char part[PKG_PATH_MAX];
	char directory[PKG_PATH_MAX];
	struct stat status;
	enum repo_kind kind;
	int scratch;
	int length;
	int error;

	/* Checks the repository's URL and the machine's name, and sees what kind of place it is. */
	error = repo_kind_of(conf, &kind);
	if (error != 0)
		return error;

	/* A file of a local repository is used where it is. */
	if (kind == REPO_LOCAL) {
		error = repo_local_path(conf, entry->file, path, capacity);
		if (error != 0)
			return error;
		error = repo_verify_package(path, entry);
		if (error != 0)
			return error;

		/* Succeeded: the local file is the package the INDEX describes. */
		return 0;
	}

	/* Makes sure the cache is there (a package is only fetched by a user who writes the system). */
	error = repo_cache_prepare(conf, directory, sizeof(directory), &scratch);
	if (error != 0)
		return error;
	if (scratch) {
		(void)pkg_remove_tree(directory);
		pkg_error("packages are downloaded by a user who may write the system");
		return EPERM;
	}

	/* Names the file in the cache and the download's own name. */
	error = repo_cache_path(conf, entry->file, path, capacity);
	if (error != 0)
		return error;
	length = snprintf(part, sizeof(part), "%s.part", path);
	if (length < 0 || (size_t)length >= sizeof(part)) {
		pkg_error("%s: path too long", path);
		return ENAMETOOLONG;
	}

	/* A copy from an earlier run that is still right is used again. */
	error = lstat(path, &status);
	if (error == 0) {
		error = repo_verify_package(path, entry);
		if (error == 0)
			return 0;

		/* One that is not right is thrown away and fetched again. */
		repo_unlink_quietly(path);
	}

	/* Downloads the file. */
	repo_unlink_quietly(part);
	error = repo_download(conf, entry->file, part, entry);
	if (error != 0) {
		repo_unlink_quietly(part);
		return error;
	}

	/* Accepts it only when it is the package the INDEX describes. */
	error = repo_verify_package(part, entry);
	if (error != 0) {
		repo_unlink_quietly(part);
		return error;
	}

	/* Gives it its real name. */
	error = rename(part, path);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		repo_unlink_quietly(part);
		return error;
	}

	/* Succeeded: the package file is in the cache and is the one the INDEX describes. */
	return 0;
}

/*
 * Removes one package file from the cache, and the partial download of it.
 *
 * The cache keeps a package file only until the package is installed
 * and no longer needs it again; the commands that remove or replace an
 * installed package call this for the files of the versions concerned.
 * Only the one named file (and its ".part") is removed, never the INDEX or
 * another package's file.  A file that is not there is fine, and one that
 * cannot be removed is a warning: the command that asked still succeeds.
 */
void
repo_cache_forget(
	const struct pkg_conf *conf,
	const char *file)
{
	char path[PKG_PATH_MAX];
	char part[PKG_PATH_MAX];
	const char *dots;
	const char *slash;
	int valid;
	int length;
	int error;

	/* The machine's name has to be a plain word, since it is a path component. */
	valid = repo_arch_valid(conf->arch);
	if (!valid)
		return;

	/* The name has to be one plain component, never another place. */
	slash = strchr(file, '/');
	dots = strstr(file, "..");
	if (file[0] == '\0' || slash != NULL || dots != NULL)
		return;

	/* Names the file in the cache and its download's own name. */
	error = repo_cache_path(conf, file, path, sizeof(path));
	if (error != 0)
		return;
	length = snprintf(part, sizeof(part), "%s.part", path);
	if (length < 0 || (size_t)length >= sizeof(part))
		return;

	/* Removes the file, then the partial download. */
	repo_cache_unlink(path);
	repo_cache_unlink(part);
}

/*
 * Removes the cached package file of one name and version.
 *
 * The file is named NAME-VERSION.tar.gz, as the repository names it.
 */
void
repo_cache_forget_version(
	const struct pkg_conf *conf,
	const char *name,
	const char *version)
{
	char file[PKG_FIELD_MAX];
	int length;

	/* Names the package file. */
	length = snprintf(file, sizeof(file), "%s-%s.tar.gz", name, version);
	if (length < 0 || (size_t)length >= sizeof(file))
		return;

	/* Removes it from the cache. */
	repo_cache_forget(conf, file);
}

/*
 * Drops the lines of an INDEX that name the base system.
 *
 * "kernel" and "rootfs" are the names of the two parts of the base system, and
 * a package of either name would be mistaken for them, so a line that has one
 * is warned of and left out.
 */
static void
repo_drop_reserved(
	struct pkg_index *index)
{
	size_t kept;
	size_t i;
	int kernel;
	int rootfs;

	/* Keeps each entry whose name is a package's. */
	kept = 0;
	for (i = 0; i < index->count; i++) {
		kernel = strcmp(index->entry[i].name, "kernel");
		rootfs = strcmp(index->entry[i].name, "rootfs");
		if (kernel == 0 || rootfs == 0) {
			pkg_warning("INDEX: '%s' is a name of the base system; the line is ignored", index->entry[i].name);
			continue;
		}
		if (kept != i)
			index->entry[kept] = index->entry[i];
		kept++;
	}
	index->count = kept;
}

/*
 * Checks the repository setting and the machine name, and tells which kind
 * of repository it is.
 *
 * The URL has to be https, http or a file:/// one with no space or control
 * character, and the machine's name has to be a plain word, since both
 * become parts of a URL and a path.
 */
static int
repo_kind_of(
	const struct pkg_conf *conf,
	enum repo_kind *kind)
{
	size_t length;
	size_t i;
	int valid;
	int difference;

	/* The machine's name is a path component and a URL component. */
	valid = repo_arch_valid(conf->arch);
	if (!valid) {
		pkg_error("'%s' is not a machine name", conf->arch);
		return EINVAL;
	}

	/* A repository is set. */
	length = strlen(conf->repo);
	if (length == 0U) {
		pkg_error("no repository is set (REPO in /etc/pkg.conf)");
		return EINVAL;
	}

	/* The URL has no space or control character, which an argument or a path would mis-read. */
	for (i = 0; i < length; i++) {
		if ((unsigned char)conf->repo[i] <= 0x20U ||
		    (unsigned char)conf->repo[i] == 0x7fU) {
			pkg_error("REPO: the URL has a space or a control character");
			return EINVAL;
		}
	}

	/* A file: URL is a local disk. */
	difference = strncmp(conf->repo, "file:///", 8U);
	if (difference == 0) {
		*kind = REPO_LOCAL;
		return 0;
	}

	/* A web URL is fetched. */
	difference = strncmp(conf->repo, "https://", 8U);
	if (difference == 0) {
		*kind = REPO_REMOTE;
		return 0;
	}
	difference = strncmp(conf->repo, "http://", 7U);
	if (difference == 0) {
		*kind = REPO_REMOTE;
		return 0;
	}

	/* Any other kind is not one the tool reads. */
	pkg_error("REPO: '%s' is not an https, http or file URL", conf->repo);
	return EINVAL;
}

/* Tells whether a machine name is one plain word: letters, digits and the marks _ . -. */
static int
repo_arch_valid(
	const char *arch)
{
	size_t length;
	size_t i;
	char character;

	/* The word is not empty and is not too long. */
	length = strlen(arch);
	if (length == 0U || length > 32U)
		return 0;

	/* Looks at each character. */
	for (i = 0; i < length; i++) {
		character = arch[i];
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (i == 0U)
			return 0;
		if (character == '_' ||
		    character == '-' ||
		    character == '.')
			continue;
		return 0;
	}

	/* The word is usable. */
	return 1;
}

/* Builds the URL of a file of this machine's directory: REPO/ARCH/FILE. */
static int
repo_build_url(
	const struct pkg_conf *conf,
	const char *file,
	char *url,
	size_t capacity)
{
	size_t length;
	int written;

	/* The repository's URL without the slashes at its end. */
	length = strlen(conf->repo);
	while (length > 0U && conf->repo[length - 1U] == '/')
		length--;

	/* Joins the three parts. */
	written = snprintf(url, capacity, "%.*s/%s/%s", (int)length, conf->repo, conf->arch, file);
	if (written < 0 || (size_t)written >= capacity) {
		pkg_error("%s: the URL is too long", file);
		return ENAMETOOLONG;
	}

	/* Succeeded: the URL is built. */
	return 0;
}

/* Builds the path of a file of a local repository: the directory after "file://", the machine, the file. */
static int
repo_local_path(
	const struct pkg_conf *conf,
	const char *file,
	char *path,
	size_t capacity)
{
	size_t length;
	int written;

	/* The directory is what follows "file://", without the slashes at its end. */
	length = strlen(conf->repo);
	while (length > 8U && conf->repo[length - 1U] == '/')
		length--;

	/* Joins the three parts. */
	written = snprintf(path, capacity, "%.*s/%s/%s", (int)(length - 7U), conf->repo + 7, conf->arch, file);
	if (written < 0 || (size_t)written >= capacity) {
		pkg_error("%s: the path is too long", file);
		return ENAMETOOLONG;
	}

	/* Succeeded: the path is built. */
	return 0;
}

/* Builds the path of a file in the cache: ROOT/var/pkg/cache/ARCH/FILE. */
static int
repo_cache_path(
	const struct pkg_conf *conf,
	const char *file,
	char *path,
	size_t capacity)
{
	int written;

	/* Joins the parts. */
	written = snprintf(path, capacity, "%s%s/%s/%s", conf->root, REPO_CACHE_DIRECTORY, conf->arch, file);
	if (written < 0 || (size_t)written >= capacity) {
		pkg_error("%s: the cache path is too long", file);
		return ENAMETOOLONG;
	}

	/* Succeeded: the path is built. */
	return 0;
}

/*
 * Finds the directory a download goes into, and makes it.
 *
 * A user who writes the system (root, or one who gave -r) uses the cache,
 * ROOT/var/pkg/cache/ARCH.  Any other gets a new private directory under
 * /tmp; scratch tells the caller to remove it when done.
 */
static int
repo_cache_prepare(
	const struct pkg_conf *conf,
	char *directory,
	size_t capacity,
	int *scratch)
{
	char relative[PKG_PATH_MAX];
	uid_t user;
	int written;
	int error;

	/* The system's own cache is for a user who may write it. */
	user = geteuid();
	if (conf->root_given || user == 0) {
		*scratch = 0;
		written = snprintf(relative, sizeof(relative), "%s/%s", REPO_CACHE_DIRECTORY, conf->arch);
		if (written < 0 || (size_t)written >= sizeof(relative)) {
			pkg_error("%s: the cache path is too long", conf->arch);
			return ENAMETOOLONG;
		}
		error = pkg_mkdir_p(conf->root, relative, NULL);
		if (error != 0)
			return error;
		error = pkg_join(directory, capacity, conf->root, relative);
		if (error != 0)
			return error;

		/* Succeeded: the cache directory is there. */
		return 0;
	}

	/* Anyone else gets a private directory, made new so that no one else's name is used. */
	*scratch = 1;
	written = snprintf(directory, capacity, "%s/pkg-%lu-%lu", REPO_SCRATCH_PARENT, (unsigned long)user, (unsigned long)getpid());
	if (written < 0 || (size_t)written >= capacity) {
		pkg_error("the scratch path is too long");
		return ENAMETOOLONG;
	}
	error = mkdir(directory, 0700);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", directory, strerror(error));
		return error;
	}

	/* Succeeded: the scratch directory is made. */
	return 0;
}

/* Downloads a file of this machine's directory to a path; entry is the package's, or NULL for the INDEX. */
static int
repo_download(
	const struct pkg_conf *conf,
	const char *file,
	const char *output,
	const struct pkg_index_entry *entry)
{
	char url[REPO_URL_MAX];
	int error;

	/* Names the file's URL. */
	error = repo_build_url(conf, file, url, sizeof(url));
	if (error != 0)
		return error;

	/* Runs the download program. */
	error = repo_run_fetch(conf, url, output, entry);
	if (error != 0)
		return error;

	/* Succeeded: the file is at the path. */
	return 0;
}

/*
 * Runs the download program: PROGRAM -q -o FILE URL.
 *
 * Succeeds when the program exits with status 0.  The program says why
 * on its own error output when it fails.  When a package (entry) is downloaded
 * a person is told how far it is, by the size of the file as it grows.
 */
static int
repo_run_fetch(
	const struct pkg_conf *conf,
	const char *url,
	const char *output,
	const struct pkg_index_entry *entry)
{
	const char *program;
	char *argument[6];
	char what[PKG_NAME_MAX + PKG_VERSION_MAX];
	struct stat downloaded;
	struct timespec pause;
	pid_t child;
	pid_t waited;
	int status;
	int error;
	int follow;
	int complete;

	/* Finds the program. */
	error = repo_find_fetch(conf, &program);
	if (error != 0)
		return error;

	/* Builds the argument list. */
	argument[0] = (char *)program;
	argument[1] = "-q";
	argument[2] = "-o";
	argument[3] = (char *)output;
	argument[4] = (char *)url;
	argument[5] = NULL;

	/* Starts it, with only a search path in its environment. */
	error = posix_spawn(&child, program, NULL, NULL, argument, repo_fetch_environment);
	if (error != 0) {
		pkg_error("%s: %s", program, strerror(error));
		return error;
	}

	/* Starts the telling of a package's download. */
	follow = 0;
	if (entry != NULL) {
		snprintf(what, sizeof(what), "%s %s", entry->name, entry->version);
		report_progress_begin(what, entry->size);
		follow = report_on_terminal();
	}

	/* Waits for it to end, looking at the file's size meanwhile when a person can see it change. */
	pause.tv_sec = 0;
	pause.tv_nsec = REPO_PROGRESS_NSEC;
	for (;;) {
		if (follow) {
			waited = waitpid(child, &status, WNOHANG);
		} else {
			waited = waitpid(child, &status, 0);
		}
		if (waited < 0 && errno == EINTR)
			continue;
		if (waited != 0)
			break;

		/* It is still going: the bytes that are there so far. */
		error = lstat(output, &downloaded);
		if (error == 0)
			report_progress((uint64_t)downloaded.st_size);
		(void)nanosleep(&pause, NULL);
	}
	if (waited < 0) {
		error = errno;
		report_progress_end(0);
		pkg_error("waiting for %s: %s", program, strerror(error));
		return error;
	}

	/* The line of the download is ended before anything else is written. */
	complete = 0;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		complete = 1;
	report_progress_end(complete);

	/* Only an ordinary exit with status 0 is a download. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		pkg_error("downloading %s failed", url);
		return EIO;
	}

	/* Succeeded: the download program exited with status 0. */
	return 0;
}

/*
 * Finds the download program.
 *
 * The settings' FETCH names it, if set.  Otherwise it is /bin/fetch, or
 * /usr/bin/fetch where the base system keeps it in /usr.  The paths are
 * the running system's, never relative to a root given with -r.
 */
static int
repo_find_fetch(
	const struct pkg_conf *conf,
	const char **program)
{
	int error;

	/* The settings name it. */
	if (conf->fetch[0] != '\0') {
		error = access(conf->fetch, X_OK);
		if (error != 0) {
			error = errno;
			pkg_error("%s: %s", conf->fetch, strerror(error));
			return error;
		}
		*program = conf->fetch;

		/* Succeeded: the program is the one the settings name. */
		return 0;
	}

	/* The base system's place. */
	error = access(REPO_FETCH_FIRST, X_OK);
	if (error == 0) {
		*program = REPO_FETCH_FIRST;
		return 0;
	}

	/* The place a /usr layout keeps it in. */
	error = access(REPO_FETCH_SECOND, X_OK);
	if (error == 0) {
		*program = REPO_FETCH_SECOND;
		return 0;
	}

	/* It is in neither. */
	pkg_error("no fetch program: neither %s nor %s can be run", REPO_FETCH_FIRST, REPO_FETCH_SECOND);
	return ENOENT;
}

/*
 * Checks a downloaded package file against its INDEX line.
 *
 * Its size is checked first, so a wrong file is refused before it is
 * read, then its SHA-256.  Returns EBADMSG for a mismatch.
 */
static int
repo_verify_package(
	const char *path,
	const struct pkg_index_entry *entry)
{
	struct stat status;
	uint8_t digest[32];
	int difference;
	int error;

	/* The file has to be there and be a regular file. */
	error = lstat(path, &status);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}
	if (!S_ISREG(status.st_mode)) {
		pkg_error("%s: not a regular file", path);
		return EBADMSG;
	}

	/* Its size has to be the INDEX's. */
	if ((uint64_t)status.st_size != entry->size) {
		pkg_error("%s: the size is %llu bytes, the INDEX says %llu; the file was refused", entry->file, (unsigned long long)status.st_size, (unsigned long long)entry->size);
		return EBADMSG;
	}

	/* Its contents have to be the INDEX's. */
	error = pkg_sha256_file(path, digest);
	if (error != 0) {
		pkg_error("%s: %s", path, strerror(error));
		return error;
	}
	difference = memcmp(digest, entry->digest, sizeof(digest));
	if (difference != 0) {
		pkg_error("%s: the SHA-256 is not the INDEX's; the file was refused", entry->file);
		return EBADMSG;
	}

	/* Succeeded: the file is the package the INDEX describes. */
	return 0;
}

/* Removes a file the tool made, saying nothing when it is not there. */
static void
repo_unlink_quietly(
	const char *path)
{
	/* A file that is not there needs no removing. */
	(void)unlink(path);
}

/* Removes one file of the cache; a file that is not there is fine, any other failure is a warning. */
static void
repo_cache_unlink(
	const char *path)
{
	int error;

	/* Removes the file. */
	error = unlink(path);
	if (error == 0)
		return;

	/* A file that is not there needs no removing. */
	if (errno == ENOENT)
		return;

	/* The command goes on; the file stays in the cache. */
	pkg_warning("%s: %s", path, strerror(errno));
}
