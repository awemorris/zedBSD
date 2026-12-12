/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Synchronisation with the repositories, and what is known after it.
 *
 *   sysinst update          fetch the releases' description and the package INDEX
 *   sysinst list [-u]       list the base system and the packages with what is new
 *   sysinst clean           remove what was downloaded
 *
 * The releases' description (the list the project's release server gives) is
 * kept in /var/db/sysinst/releases.json and the package INDEX in the package
 * cache, so that "list" can tell what is new without the network.  Both are
 * written by an administrator only: an ordinary user's "list -u" looks at the
 * repositories and keeps nothing.
 *
 * "list" prints a line a part of the base system ("kernel", "rootfs") and a
 * line a package, the fields separated by one tab:
 *
 *   NAME  VERSION  AVAILABLE  COMMENT
 *
 * AVAILABLE is "-" when the installed one is the newest, the newest version
 * when it is newer than the installed one, and "?" when the cache cannot say.
 */

#include "pkg.h"
#include "sysinst.h"
#include "../../desktop/installer/admin/payload.h"
#include "../../desktop/installer/admin/pkgcache.h"
#include "../../desktop/installer/admin/release.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The names of a release's assets are "zedbsd-system-ARCH.tar", "zedbsd-kernel-ARCH.tar" and so on. */
#define SYNC_SYSTEM_PREFIX	"zedbsd-system-"

/* The most the cached description of the releases may be (the largest one the fetch takes). */
#define SYNC_RELEASES_MAX	RELEASE_TEXT_MAX

/* The files the installer helper keeps in its directory, which "clean" removes. */
static const char *const sync_helper_files[] = {
	"system.tar",
	"system.part",
	"kernel.tar",
	"kernel.part",
	"rootfs.tar",
	"rootfs.part",
	"index",
	"index.new"
};

static int sync_fetch_releases(char **text, size_t *length, unsigned *count);
static int sync_store_releases(int root_fd, const char *text, size_t length);
static int sync_read_releases(int root_fd, char **text, size_t *length);
static int sync_ensure_directory(int root_fd);
static int sync_target(const char *text, size_t length, const struct release_config *config, const char *part, struct release_asset *target, unsigned *offered);
static void sync_available(int cached, unsigned offered, const struct su_base_state *state, const struct release_asset *target, char *available, size_t capacity);
static void sync_base_rows(int root_fd, const char *text, size_t length, int cached);
static void sync_package_rows(const struct pkg_conf *conf, const struct pkg_index *index, int have_index);
static void sync_print_field(const char *text);
static void sync_clean_helper(unsigned *removed);

/*
 * Gives the root the package commands work under.
 *
 * The root a user named with -r, or NULL for the running system; a test
 * build that moves the base system gives the package commands the same tree.
 */
const char *
su_package_root(
	const char *given)
{
	const char *root;
	int difference;

	/* A root the user named is used as it is. */
	if (given != NULL)
		return given;

	/* The running system is the empty root. */
	root = su_root();
	difference = strcmp(root, "/");
	if (difference == 0)
		return NULL;

	/* A test build's tree. */
	return root;
}

/*
 * Tells whether the user named a root for the packages: with -r, or in PKG_ROOT.
 */
int
su_root_given(
	const char *given)
{
	const char *environment;

	/* The option. */
	if (given != NULL && given[0] != '\0')
		return 1;

	/* The environment. */
	environment = getenv("PKG_ROOT");
	if (environment != NULL && environment[0] != '\0')
		return 1;

	/* The running system. */
	return 0;
}

/*
 * Fetches the releases' description and the package INDEX, and keeps both.
 *
 * One failing does not stop the other.  Returns 0 when both were fetched and
 * 1 when either failed, after saying which.
 */
int
su_cmd_update(
	void)
{
	struct pkg_conf conf;
	struct pkg_index index;
	char *text;
	size_t length;
	unsigned count;
	int root_fd;
	int failed;
	int error;

	/* Opens the base system's root. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		error = errno;
		fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(error));
		return 1;
	}

	/* Makes the place the description is kept. */
	failed = 0;
	error = sync_ensure_directory(root_fd);
	if (error != 0) {
		fprintf(stderr, "sysinst: /var/db/sysinst: %s\n", strerror(error));
		close(root_fd);
		return 1;
	}

	/* Fetches the releases' description, and keeps it only when it is one. */
	error = sync_fetch_releases(&text, &length, &count);
	if (error != 0) {
		failed = 1;
	} else {
		error = sync_store_releases(root_fd, text, length);
		free(text);
		if (error != 0) {
			fprintf(stderr, "sysinst: the releases could not be kept: %s\n", strerror(error));
			failed = 1;
		} else {
			printf("releases: %u for this machine\n", count);
		}
	}
	close(root_fd);

	/* Fetches the INDEX of the packages; the repository load keeps it in the cache. */
	error = conf_init(&conf, su_package_root(NULL), NULL);
	if (error == 0)
		error = repo_load_index(&conf, &index);
	if (error != 0) {
		failed = 1;
	} else {
		printf("index: %lu packages\n", (unsigned long)index.count);
		meta_index_free(&index);
	}

	/* One failure is the command's. */
	if (failed)
		return 1;

	/* Succeeded: both are kept. */
	return 0;
}

/*
 * Lists the base system and the packages.
 *
 * root and settings are the options -r and -c (NULL when not given).  With
 * sync set the repositories are asked first: an administrator keeps what
 * comes back, any other user does not.  What is read otherwise is what an
 * earlier update kept.  A root given with -r is a tree being prepared and has
 * no base system to list.  Returns 0, or 1 when the packages cannot be read
 * or the asked synchronisation failed (the lines are printed all the same).
 */
int
su_cmd_list(
	const char *root,
	const char *settings,
	int sync)
{
	struct pkg_conf conf;
	struct pkg_index index;
	char *text;
	size_t length;
	unsigned count;
	int root_fd;
	int have_index;
	int have_text;
	int named;
	int writer;
	int failed;
	int error;

	/* Reads the settings of the packages. */
	error = conf_init(&conf, su_package_root(root), settings);
	if (error != 0)
		return 1;

	/* An administrator's synchronisation is kept; a root that was named has no base system. */
	named = su_root_given(root);
	writer = 0;
	if (geteuid() == 0 && !named)
		writer = 1;

	/* Opens the base system's root. */
	root_fd = -1;
	text = NULL;
	length = 0;
	have_text = 0;
	failed = 0;
	if (!named) {
		root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
		if (root_fd < 0) {
			error = errno;
			fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(error));
			return 1;
		}
	}

	/* Asks the release server first, when asked to. */
	if (sync && !named) {
		error = sync_fetch_releases(&text, &length, &count);
		if (error != 0) {
			failed = 1;
		} else {
			have_text = 1;
			if (writer) {
				error = sync_ensure_directory(root_fd);
				if (error == 0)
					error = sync_store_releases(root_fd, text, length);
				if (error != 0)
					fprintf(stderr, "sysinst: the releases could not be kept: %s\n", strerror(error));
			}
		}
	}

	/* Otherwise, or when that failed, takes what an update kept. */
	if (!have_text && !named) {
		error = sync_read_releases(root_fd, &text, &length);
		if (error == 0)
			have_text = 1;
	}

	/* Asks the repository for its INDEX, or reads the one kept. */
	have_index = 0;
	memset(&index, 0, sizeof(index));
	if (sync) {
		error = repo_load_index(&conf, &index);
		if (error == 0)
			have_index = 1;
		else
			failed = 1;
	}
	if (!have_index) {
		error = repo_cached_index(&conf, &index);
		if (error == 0)
			have_index = 1;
	}

	/* The base system's lines come first. */
	if (!named)
		sync_base_rows(root_fd, text, length, have_text);

	/* Then the packages'. */
	sync_package_rows(&conf, &index, have_index);

	/* Releases what was read. */
	if (have_index)
		meta_index_free(&index);
	free(text);
	if (root_fd >= 0)
		close(root_fd);
	fflush(stdout);

	/* A synchronisation that was asked for and failed is the command's failure. */
	if (failed)
		return 1;

	/* Succeeded: the lines are printed. */
	return 0;
}

/*
 * Removes what sysinst downloaded.
 *
 * The package files and the INDEX of the package cache go, under the root
 * given with -r or the running system.  Without -r, and when no upgrade is
 * half done, the base system's downloads in the helper's directory go too.
 * Returns 0 or 1.
 */
int
su_cmd_clean(
	const char *root,
	const char *settings)
{
	struct pkg_conf conf;
	char cache[PKG_PATH_MAX];
	unsigned removed;
	unsigned helper_removed;
	struct stat status;
	int root_fd;
	int failed;
	int error;

	/* Reads the settings and sees that the user may write. */
	error = conf_init(&conf, su_package_root(root), settings);
	if (error != 0)
		return 1;
	error = conf_require_writer(&conf);
	if (error != 0)
		return 1;

	/* Removes the package cache's files. */
	failed = 0;
	error = pkg_join(cache, sizeof(cache), conf.root, "/var/pkg/cache");
	if (error != 0)
		return 1;
	removed = 0;
	error = pkgcache_clean(cache, &removed);
	if (error != 0) {
		fprintf(stderr, "sysinst: %s: %s\n", cache, strerror(error));
		failed = 1;
	}

	/* The base system's downloads are removed from the running system, unless an upgrade waits to be resumed. */
	helper_removed = 0;
	if (!su_root_given(root)) {
		root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
		if (root_fd < 0) {
			fprintf(stderr, "sysinst: %s: %s\n", su_root(), strerror(errno));
			return 1;
		}
		error = fstatat(root_fd, "var/db/sysinst/work/journal", &status, AT_SYMLINK_NOFOLLOW);
		if (error == 0)
			fprintf(stderr, "sysinst: an upgrade is not finished (sysinst resume); its downloads are kept\n");
		else
			sync_clean_helper(&helper_removed);
		close(root_fd);
	}

	/* Says how much went. */
	printf("removed %u files\n", removed + helper_removed);
	if (failed)
		return 1;

	/* Succeeded: what was downloaded is gone. */
	return 0;
}

/*
 * Fetches the releases' description and checks it is one.
 *
 * On success the text (which the caller frees) and its length are given, and
 * count is the number of releases that have the system for this machine.
 * Says why on failure and returns an errno value.
 */
static int
sync_fetch_releases(
	char **text,
	size_t *length,
	unsigned *count)
{
	struct release_config config;
	struct release_asset *list;
	FILE *quiet;
	int error;

	/* The settings of the releases. */
	error = payload_settings(&config);
	if (error != 0) {
		fprintf(stderr, "sysinst: %s cannot be read: %s\n", RELEASE_CONFIG, strerror(error));
		return error;
	}

	/* Fetches the description; the helper's FAIL lines are not for this command's reader. */
	quiet = fopen("/dev/null", "w");
	if (quiet == NULL) {
		error = errno;
		fprintf(stderr, "sysinst: /dev/null: %s\n", strerror(error));
		return error;
	}
	error = payload_release_text(quiet, -1, &config, text, length);
	fclose(quiet);
	if (error != 0) {
		fprintf(stderr, "sysinst: the releases could not be fetched from %s: %s\n", config.api, strerror(error));
		return error;
	}

	/* Reads it, which tells whether it is a description; the pre-releases count as well. */
	list = calloc(RELEASE_LIST_MAX, sizeof(*list));
	if (list == NULL) {
		free(*text);
		*text = NULL;
		fprintf(stderr, "sysinst: out of memory\n");
		return ENOMEM;
	}
	config.prereleases = 1;
	error = release_list(*text, *length, &config, list, RELEASE_LIST_MAX, count);
	free(list);
	if (error != 0) {
		free(*text);
		*text = NULL;
		fprintf(stderr, "sysinst: the description of the releases is not understood\n");
		return error;
	}

	/* Succeeded: the description is the server's. */
	return 0;
}

/*
 * Keeps the releases' description under the base system's root: written to a
 * file of another name and renamed, so that a reader never sees half of it.
 * Returns 0 or an errno value.
 */
static int
sync_store_releases(
	int root_fd,
	const char *text,
	size_t length)
{
	size_t done;
	ssize_t written;
	int fd;
	int error;

	/* The new file. */
	fd = openat(root_fd, SYSINST_RELEASES_REL ".tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0)
		return errno;

	/* Writes the text whole. */
	done = 0;
	while (done < length) {
		written = write(fd, text + done, length - done);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0) {
			error = (written < 0) ? errno : EIO;
			close(fd);
			(void)unlinkat(root_fd, SYSINST_RELEASES_REL ".tmp", 0);
			return error;
		}
		done += (size_t)written;
	}

	/* Makes it durable before it is the file. */
	error = fsync(fd);
	if (error != 0) {
		error = errno;
		close(fd);
		(void)unlinkat(root_fd, SYSINST_RELEASES_REL ".tmp", 0);
		return error;
	}
	close(fd);

	/* Puts it in place. */
	error = renameat(root_fd, SYSINST_RELEASES_REL ".tmp", root_fd, SYSINST_RELEASES_REL);
	if (error != 0)
		return errno;

	/* Succeeded: the description is kept. */
	return 0;
}

/*
 * Reads the description an update kept.  Returns ENOENT, without a word,
 * when there is none, or another errno value.
 */
static int
sync_read_releases(
	int root_fd,
	char **text,
	size_t *length)
{
	struct stat status;
	char *buffer;
	size_t done;
	ssize_t count;
	int fd;
	int error;

	/* Opens the file. */
	fd = openat(root_fd, SYSINST_RELEASES_REL, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;

	/* Its size has to be one the fetch would have taken. */
	error = fstat(fd, &status);
	if (error != 0 || !S_ISREG(status.st_mode) || status.st_size <= 0 || (unsigned long long)status.st_size >= SYNC_RELEASES_MAX) {
		close(fd);
		return EINVAL;
	}

	/* Reads it whole. */
	buffer = malloc((size_t)status.st_size);
	if (buffer == NULL) {
		close(fd);
		return ENOMEM;
	}
	done = 0;
	while (done < (size_t)status.st_size) {
		count = read(fd, buffer + done, (size_t)status.st_size - done);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			error = (count < 0) ? errno : EIO;
			free(buffer);
			close(fd);
			return error;
		}
		done += (size_t)count;
	}
	close(fd);

	/* Succeeded: the caller owns the text. */
	*text = buffer;
	*length = done;
	return 0;
}

/* Makes /var/db/sysinst under the root, with the directories above it. */
static int
sync_ensure_directory(
	int root_fd)
{
	static const char *const directories[] = { "var", "var/db", "var/db/sysinst" };
	size_t i;
	int error;

	/* Each directory that is not there. */
	for (i = 0; i < sizeof(directories) / sizeof(directories[0]); i++) {
		error = mkdirat(root_fd, directories[i], 0755);
		if (error != 0 && errno != EEXIST)
			return errno;
	}

	/* Succeeded: the place is there. */
	return 0;
}

/*
 * Finds the newest release that is not a pre-release for a part of the base
 * system.
 *
 * A release has the part if it has the part's own asset or the whole
 * system's; the newer of the two found is the target.  offered is the number
 * of releases that have either, pre-releases included, so that "no release at
 * all for this machine" is told from "none but nightly builds".  Returns 0
 * with the release in target, ENOENT when no release that is not a
 * pre-release has the part, or EINVAL for a description that is not one.
 */
static int
sync_target(
	const char *text,
	size_t length,
	const struct release_config *config,
	const char *part,
	struct release_asset *target,
	unsigned *offered)
{
	struct release_config asked;
	struct release_asset *list;
	struct release_asset best;
	unsigned count;
	unsigned i;
	unsigned round;
	int found;
	int newer;
	int difference;
	int error;

	/* The names of the assets that have the part: its own first, then the whole system's. */
	*offered = 0;
	found = 0;
	memset(&best, 0, sizeof(best));
	list = calloc(RELEASE_LIST_MAX, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Looks for each name; the pre-releases are listed so that they can be counted. */
	for (round = 0; round < 2U; round++) {
		asked = *config;
		asked.prereleases = 1;
		if (round == 0U) {
			difference = strncmp(config->asset, SYNC_SYSTEM_PREFIX, sizeof(SYNC_SYSTEM_PREFIX) - 1U);
			if (difference != 0)
				continue;
			snprintf(asked.asset, sizeof(asked.asset), "zedbsd-%s-%s", part, config->asset + sizeof(SYNC_SYSTEM_PREFIX) - 1U);
		}
		error = release_list(text, length, &asked, list, RELEASE_LIST_MAX, &count);
		if (error != 0) {
			free(list);
			return error;
		}
		*offered += count;

		/* The first that is not a pre-release is the newest of this name. */
		for (i = 0; i < count; i++) {
			if (list[i].prerelease)
				continue;
			newer = 0;
			if (!found)
				newer = 1;
			else if (strcmp(list[i].published, best.published) > 0)
				newer = 1;
			if (newer) {
				best = list[i];
				found = 1;
			}
			break;
		}
	}
	free(list);

	/* No release that is not a pre-release has the part. */
	if (!found)
		return ENOENT;

	/* Succeeded: the newest is the target. */
	*target = best;
	return 0;
}

/*
 * Works out the AVAILABLE field of a part of the base system.
 *
 * "?" when nothing is cached or only nightly builds are offered; "-" when no
 * release has the part or the installed one is the target or was published
 * after it (a nightly build above the last release is not an old one); the
 * target's tag otherwise.  A part with no record that fits counts as old.
 */
static void
sync_available(
	int cached,
	unsigned offered,
	const struct su_base_state *state,
	const struct release_asset *target,
	char *available,
	size_t capacity)
{
	int difference;

	/* Without the description nothing is known. */
	if (!cached) {
		snprintf(available, capacity, "?");
		return;
	}

	/* No release has the part: nothing is newer. */
	if (offered == 0U) {
		snprintf(available, capacity, "-");
		return;
	}

	/* Releases there are, but none that is not a pre-release. */
	if (target == NULL) {
		snprintf(available, capacity, "?");
		return;
	}

	/* The installed one is the target. */
	if (state->known) {
		difference = strcmp(state->version.tag, target->tag);
		if (difference == 0) {
			snprintf(available, capacity, "-");
			return;
		}

		/* The installed one is newer than the target. */
		if (state->version.published[0] != '\0' && target->published[0] != '\0') {
			difference = strcmp(state->version.published, target->published);
			if (difference > 0) {
				snprintf(available, capacity, "-");
				return;
			}
		}
	}

	/* The target is the newer. */
	snprintf(available, capacity, "%s", target->tag);
}

/* Prints the lines of the kernel and the root file system. */
static void
sync_base_rows(
	int root_fd,
	const char *text,
	size_t length,
	int cached)
{
	static const char *const parts[] = { "kernel", "rootfs" };
	static const char *const comments[] = { "zedBSD kernel", "zedBSD root file system" };
	struct release_config config;
	struct release_asset target;
	struct su_base_state state;
	char available[RELEASE_TAG_MAX];
	const char *version;
	unsigned offered;
	size_t i;
	int has_target;
	int error;

	/* The settings name the machine's assets; the defaults do when they cannot be read. */
	error = payload_settings(&config);
	if (error != 0)
		release_config_default(&config);

	/* Each part. */
	for (i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
		/* The record that fits, and the release that is the target. */
		su_base_read(root_fd, parts[i], &state);
		offered = 0;
		has_target = 0;
		if (cached) {
			error = sync_target(text, length, &config, parts[i], &target, &offered);
			if (error == 0)
				has_target = 1;
		}

		/* A machine that has neither a record nor a release has no base system to list. */
		if (!state.known && offered == 0U)
			continue;

		/* The line. */
		sync_available(cached, offered, &state, has_target ? &target : NULL, available, sizeof(available));
		version = "unknown";
		if (state.known)
			version = state.version.tag;
		printf("%s\t%s\t%s\t%s", parts[i], version, available, comments[i]);
		if (state.known && state.version.prerelease)
			printf(" (nightly)");
		printf("\n");
	}
}

/* Prints the line of each installed package. */
static void
sync_package_rows(
	const struct pkg_conf *conf,
	const struct pkg_index *index,
	int have_index)
{
	struct pkg_names names;
	struct pkg_meta meta;
	const struct pkg_index_entry *entry;
	const char *available;
	size_t i;
	int order;
	int error;

	/* Lists the records. */
	memset(&names, 0, sizeof(names));
	error = db_list(conf, &names);
	if (error != 0) {
		pkg_names_free(&names);
		return;
	}

	/* Each package, one whose record is damaged said so. */
	for (i = 0; i < names.count; i++) {
		error = db_load_meta(conf, names.item[i], &meta);
		if (error != 0) {
			printf("%s\t?\t?\t(record damaged)\n", names.item[i]);
			continue;
		}

		/* What the INDEX has of it. */
		available = "?";
		if (have_index) {
			entry = meta_index_find(index, meta.name);
			if (entry != NULL) {
				order = version_compare(entry->version, meta.version);
				if (order > 0)
					available = entry->version;
				else
					available = "-";
			}
		}

		/* The line; the comment may not break it. */
		printf("%s\t%s\t%s\t", meta.name, meta.version, available);
		sync_print_field(meta.comment);
		printf("\n");
	}

	/* Frees the list. */
	pkg_names_free(&names);
}

/* Prints a field with each tab or line end in it as a blank, so that the line keeps its fields. */
static void
sync_print_field(
	const char *text)
{
	const char *position;

	/* Each character. */
	for (position = text; *position != '\0'; position++) {
		if (*position == '\t' || *position == '\n' || *position == '\r')
			putchar(' ');
		else
			putchar(*position);
	}
}

/*
 * Removes the downloads of the installer helper's directory.
 *
 * The directory is PAYLOAD_DIRECTORY.  The files of the tarballs, their
 * partial downloads, the index and the licences go; removed counts the files
 * that were there.
 */
static void
sync_clean_helper(
	unsigned *removed)
{
	char path[PKG_PATH_MAX];
	struct stat status;
	size_t i;
	int written;
	int error;

	/* The files by name. */
	for (i = 0; i < sizeof(sync_helper_files) / sizeof(sync_helper_files[0]); i++) {
		written = snprintf(path, sizeof(path), "%s/%s", PAYLOAD_DIRECTORY, sync_helper_files[i]);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		error = unlink(path);
		if (error == 0)
			(*removed)++;
	}

	/* The licences' directory, with what is in it. */
	written = snprintf(path, sizeof(path), "%s/licenses", PAYLOAD_DIRECTORY);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;
	error = lstat(path, &status);
	if (error == 0 && S_ISDIR(status.st_mode)) {
		error = pkg_remove_tree(path);
		if (error == 0)
			(*removed)++;
	}
}
