/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Installing a package file.
 *
 * The package is read whole and its +META and +MANIFEST are taken from the
 * front.  Before anything of the system is touched, the package is checked
 * (the machine and ABI it is for, that it is not installed, that what it
 * needs is installed, that none of its files is already there or belongs to
 * another package) and unpacked under ROOT/var/pkg/tmp, where each file's
 * SHA-256 is compared with the manifest's.  Only then is each file moved
 * into place with rename, which is why the work directory is on the same
 * file system as the system.  Every file placed, every file set aside (-f
 * replaces a file that is there) and every directory made is kept in a
 * journal, so that a failure at any step puts the system back as it was.
 * The record is written last, whole, by db_write.
 */

#include "pkg.h"

#include "../../desktop/installer/admin/index.h"
#include "../../desktop/installer/admin/unpack.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Where the unpacking is done, below the root. */
#define INSTALL_WORK_DIRECTORY	"/var/pkg/tmp"

/*
 * One file the install has moved into place, or has set aside to make room
 * for: what the undo needs to put it back.  backed_up says the file that was
 * there is kept in the work directory; in_place says the package's own file
 * is now at the path.
 */
struct install_placed {
	size_t entry;
	int backed_up;
	int in_place;
};

/*
 * One install in progress: the package read from its file, the work
 * directory it is unpacked in, and the journal of what has been changed in
 * the system.
 */
struct install_state {
	const struct pkg_conf *conf;
	uint8_t *archive;
	size_t archive_length;
	char *meta_text;
	size_t meta_length;
	char *manifest_text;
	size_t manifest_length;
	struct pkg_meta meta;
	struct pkg_manifest manifest;
	char work[PKG_PATH_MAX];
	int work_made;
	char backup[PKG_PATH_MAX];
	int backup_made;
	struct install_placed *placed;
	size_t placed_count;
	struct pkg_names dirs;
};

/*
 * The set-ID files a package may carry: none.
 *
 * The unpacking code asks an index which set-user-ID and set-group-ID files
 * a unit may have; a package has no such index, so this one is empty and
 * the unpacking refuses any file with either bit.  It is never written to.
 */
static struct installer_index install_no_setid;

static int install_read_member(const struct install_state *state, const char *member, char **text, size_t *length);
static int install_check_platform(const struct install_state *state);
static int install_check_depends(const struct install_state *state);
static int install_check_conflicts(const struct install_state *state);
static int install_check_owners(const struct install_state *state, unsigned *conflicts);
static int install_extract(struct install_state *state);
static int install_entry_done(void *context, const char *path, enum unpack_kind kind, uint64_t bytes);
static int install_verify_extracted(const struct install_state *state);
static int install_place_all(struct install_state *state);
static int install_place_entry(struct install_state *state, size_t index);
static int install_set_aside(struct install_state *state, size_t index, const char *full, struct install_placed *placed);
static void install_undo(struct install_state *state);
static int install_write_record(const struct install_state *state, const char *file);
static void install_release(struct install_state *state);

/*
 * Installs a package from a file on disk.
 *
 * Returns 0 when the package is installed and its record written, and an
 * errno value, after saying why, when it is not; a failure leaves the
 * system as it was.
 */
int
install_package(
	const struct pkg_conf *conf,
	const char *file)
{
	struct install_state state;
	int installed;
	int error;

	/* Starts a fresh install. */
	memset(&state, 0, sizeof(state));
	state.conf = conf;

	/* Reads the package whole, as a plain ustar archive. */
	error = archive_load(file, &state.archive, &state.archive_length);
	if (error != 0)
		goto cleanup;

	/* Takes +META and +MANIFEST from the front of the archive and reads them. */
	error = install_read_member(&state, "+META", &state.meta_text, &state.meta_length);
	if (error != 0)
		goto cleanup;
	error = meta_parse(state.meta_text, state.meta_length, &state.meta);
	if (error != 0)
		goto cleanup;
	error = install_read_member(&state, "+MANIFEST", &state.manifest_text, &state.manifest_length);
	if (error != 0)
		goto cleanup;
	error = manifest_parse(state.manifest_text, state.manifest_length, state.meta.prefix, &state.manifest);
	if (error != 0)
		goto cleanup;

	/* Refuses a package made for another machine or ABI. */
	error = install_check_platform(&state);
	if (error != 0)
		goto cleanup;

	/* Refuses a package that is installed already. */
	installed = db_exists(conf, state.meta.name);
	if (installed) {
		pkg_error("%s is already installed; use update to change its version", state.meta.name);
		error = EEXIST;
		goto cleanup;
	}

	/* Refuses a package whose needs are not installed. */
	error = install_check_depends(&state);
	if (error != 0)
		goto cleanup;

	/* Refuses a package that would overwrite a file. */
	error = install_check_conflicts(&state);
	if (error != 0)
		goto cleanup;

	/* Unpacks the package into the work directory. */
	error = install_extract(&state);
	if (error != 0)
		goto cleanup;

	/* Compares every unpacked file with the manifest. */
	error = install_verify_extracted(&state);
	if (error != 0)
		goto cleanup;

	/* Moves the files into the system. */
	error = install_place_all(&state);
	if (error != 0)
		goto cleanup;

	/* Writes the record, which makes the package installed. */
	error = install_write_record(&state, file);
	if (error != 0)
		goto cleanup;

	/* Says what was installed. */
	printf("installed %s-%s\n", state.meta.name, state.meta.version);

cleanup:
	/* A failure puts back what the install changed. */
	if (error != 0)
		install_undo(&state);

	/* Releases the memory and the work directory. */
	install_release(&state);

	/* Reports whether the package is installed. */
	return error;
}

/* Copies a regular file of the archive into memory as text. */
static int
install_read_member(
	const struct install_state *state,
	const char *member,
	char **text,
	size_t *length)
{
	const uint8_t *data;
	uint64_t bytes;
	char *copy;
	int error;

	/* Finds the member in the archive. */
	error = unpack_tar_member(state->archive, state->archive_length, member, &data, &bytes);
	if (error != 0) {
		pkg_error("the package has no usable %s (%s)", member, strerror(error));
		return error;
	}

	/* A member the tool reads is a small text. */
	if (bytes > PKG_RECORD_FILE_MAX) {
		pkg_error("%s is too large", member);
		return EFBIG;
	}

	/* Copies it with a NUL after it. */
	copy = malloc((size_t)bytes + 1U);
	if (copy == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	memcpy(copy, data, (size_t)bytes);
	copy[bytes] = '\0';

	/* Hands the copy to the caller. */
	*text = copy;
	*length = (size_t)bytes;

	/* Succeeded: the member is in memory. */
	return 0;
}

/* Refuses a package made for another machine or ABI, unless -f. */
static int
install_check_platform(
	const struct install_state *state)
{
	int difference;

	/* The machine. */
	difference = strcmp(state->meta.arch, state->conf->arch);
	if (difference != 0 && !state->conf->force) {
		pkg_error("%s is made for %s, this system is %s (-f installs it anyway)", state->meta.name, state->meta.arch, state->conf->arch);
		return EINVAL;
	}

	/* The ABI. */
	difference = strcmp(state->meta.abi, state->conf->abi);
	if (difference != 0 && !state->conf->force) {
		pkg_error("%s is made for %s, this system is %s (-f installs it anyway)", state->meta.name, state->meta.abi, state->conf->abi);
		return EINVAL;
	}

	/* Succeeded: the package is for this system. */
	return 0;
}

/* Refuses a package when a package it needs is not installed. */
static int
install_check_depends(
	const struct install_state *state)
{
	struct pkg_names missing;
	char name[PKG_NAME_MAX];
	const char *cursor;
	size_t i;
	int installed;
	int more;
	int error;

	/* Goes through the names the package needs. */
	memset(&missing, 0, sizeof(missing));
	cursor = state->meta.depends;
	for (;;) {
		more = meta_next_depend(&cursor, name, sizeof(name));
		if (more < 0) {
			pkg_error("%s: +META depends has a word that is not a package name", state->meta.name);
			pkg_names_free(&missing);
			return EINVAL;
		}
		if (more == 0)
			break;

		/* A need that is not installed is listed. */
		installed = db_exists(state->conf, name);
		if (!installed) {
			error = pkg_names_add(&missing, name);
			if (error != 0) {
				pkg_names_free(&missing);
				return error;
			}
		}
	}

	/* Names the packages that are missing. */
	if (missing.count > 0U) {
		fprintf(stderr, "pkg: %s needs packages that are not installed:", state->meta.name);
		for (i = 0; i < missing.count; i++)
			fprintf(stderr, " %s", missing.item[i]);
		fputc('\n', stderr);
		pkg_names_free(&missing);
		return ENOENT;
	}

	/* Succeeded: everything it needs is installed. */
	pkg_names_free(&missing);
	return 0;
}

/*
 * Refuses a package whose files are in the way.
 *
 * A path that is there already refuses the install unless -f; a directory
 * where a file goes, and a path that another package's record lists, refuse
 * it always.
 */
static int
install_check_conflicts(
	const struct install_state *state)
{
	char full[PKG_PATH_MAX];
	const struct pkg_entry *entry;
	struct stat status;
	unsigned conflicts;
	size_t i;
	int error;

	/* Looks at each path the package would make. */
	conflicts = 0;
	for (i = 0; i < state->manifest.count; i++) {
		entry = &state->manifest.entry[i];
		error = pkg_join(full, sizeof(full), state->conf->root, entry->path);
		if (error != 0)
			return error;
		error = lstat(full, &status);
		if (error != 0) {
			if (errno == ENOENT || errno == ENOTDIR)
				continue;
			error = errno;
			pkg_error("%s: %s", full, strerror(error));
			return error;
		}

		/* A directory cannot be replaced by a file. */
		if (S_ISDIR(status.st_mode)) {
			pkg_error("%s is a directory", entry->path);
			conflicts++;
		} else if (!state->conf->force) {
			pkg_error("%s exists already (-f replaces it)", entry->path);
			conflicts++;
		}
	}

	/* Looks for paths another package lists. */
	error = install_check_owners(state, &conflicts);
	if (error != 0)
		return error;

	/* Any conflict refuses the install. */
	if (conflicts > 0U) {
		pkg_error("%s: %u files are in the way; nothing was installed", state->meta.name, conflicts);
		return EEXIST;
	}

	/* Succeeded: no file is in the way. */
	return 0;
}

/* Counts the paths of the package that another installed package lists. */
static int
install_check_owners(
	const struct install_state *state,
	unsigned *conflicts)
{
	struct pkg_names installed;
	struct pkg_manifest other;
	const struct pkg_entry *found;
	size_t i;
	size_t j;
	int error;

	/* Lists the installed packages. */
	memset(&installed, 0, sizeof(installed));
	error = db_list(state->conf, &installed);
	if (error != 0) {
		pkg_names_free(&installed);
		return error;
	}

	/* Looks at each one's manifest for the paths of this package. */
	for (i = 0; i < installed.count; i++) {
		error = db_load_manifest(state->conf, installed.item[i], &other);
		if (error != 0) {
			pkg_warning("%s: its files could not be checked for conflicts", installed.item[i]);
			continue;
		}

		/* Each path of the other package is looked for in this one. */
		for (j = 0; j < other.count; j++) {
			found = manifest_find(&state->manifest, other.entry[j].path);
			if (found != NULL) {
				pkg_error("%s is installed by %s", other.entry[j].path, installed.item[i]);
				(*conflicts)++;
			}
		}
		manifest_free(&other);
	}

	/* Frees the list. */
	pkg_names_free(&installed);

	/* Succeeded: the conflicts are counted. */
	return 0;
}

/* Unpacks the whole archive into a new work directory. */
static int
install_extract(
	struct install_state *state)
{
	struct stat status;
	int length;
	int fd;
	int error;

	/* A root that is not there yet is made. */
	if (state->conf->root[0] != '\0') {
		error = pkg_mkdir_all(state->conf->root);
		if (error != 0)
			return error;
	}

	/* Makes sure the work area is there. */
	error = pkg_mkdir_p(state->conf->root, INSTALL_WORK_DIRECTORY, NULL);
	if (error != 0)
		return error;

	/* Names this install's work directory by the package and the process. */
	length = snprintf(state->work, sizeof(state->work), "%s%s/%s.%ld", state->conf->root, INSTALL_WORK_DIRECTORY, state->meta.name, (long)getpid());
	if (length < 0 || (size_t)length >= sizeof(state->work)) {
		pkg_error("%s: work path too long", state->meta.name);
		return ENAMETOOLONG;
	}

	/* A directory an earlier run of the same number left is cleared. */
	error = lstat(state->work, &status);
	if (error == 0) {
		error = pkg_remove_tree(state->work);
		if (error != 0)
			return error;
	}

	/* Makes the directory, which only the owner may enter. */
	error = mkdir(state->work, 0700);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", state->work, strerror(error));
		return error;
	}
	state->work_made = 1;

	/* Opens it for the unpacking. */
	fd = open(state->work, O_RDONLY | O_DIRECTORY);
	if (fd < 0) {
		error = errno;
		pkg_error("%s: %s", state->work, strerror(error));
		return error;
	}

	/* Unpacks every entry, each checked as it is made. */
	error = unpack_tar(fd, state->archive, state->archive_length, &install_no_setid, 0, install_entry_done, state);
	(void)close(fd);
	if (error != 0) {
		pkg_error("%s: cannot unpack: %s", state->meta.name, strerror(error));
		return error;
	}

	/* Succeeded: the package is unpacked. */
	return 0;
}

/*
 * Checks one unpacked entry's place.
 *
 * Besides +META and +MANIFEST, an entry has to be under the package's
 * prefix, or be one of the directories above it that lead there.
 */
static int
install_entry_done(
	void *context,
	const char *path,
	enum unpack_kind kind,
	uint64_t bytes)
{
	const struct install_state *state;
	int below;
	int above;
	int difference;

	(void)kind;
	(void)bytes;

	/* The two description files lie at the top. */
	state = context;
	difference = strcmp(path, "/+META");
	if (difference == 0)
		return 0;
	difference = strcmp(path, "/+MANIFEST");
	if (difference == 0)
		return 0;

	/* Everything else is under the prefix, or a directory on the way to it. */
	below = pkg_path_under(path, state->meta.prefix);
	if (below)
		return 0;
	above = pkg_path_under(state->meta.prefix, path);
	if (above)
		return 0;
	difference = strcmp(path, state->meta.prefix);
	if (difference == 0)
		return 0;

	/* Anything else is outside the package's prefix. */
	pkg_error("%s: %s is outside the prefix %s", state->meta.name, path, state->meta.prefix);
	return EPERM;
}

/*
 * Compares each unpacked file with the manifest, and gives it the manifest's mode.
 *
 * The SHA-256 of the file in the work directory must be the manifest's,
 * and a mode with a set-ID bit is refused (a package has no such files).
 */
static int
install_verify_extracted(
	const struct install_state *state)
{
	char full[PKG_PATH_MAX];
	const struct pkg_entry *entry;
	struct stat status;
	uint8_t digest[32];
	size_t i;
	int difference;
	int error;

	/* Checks each file the manifest lists. */
	for (i = 0; i < state->manifest.count; i++) {
		entry = &state->manifest.entry[i];
		if (entry->kind != PKG_ENTRY_FILE)
			continue;

		/* A package has no set-user-ID or set-group-ID file. */
		if ((entry->mode & 06000U) != 0U) {
			pkg_error("%s: %s has a set-ID mode", state->meta.name, entry->path);
			return EPERM;
		}

		/* Names the file in the work directory. */
		error = pkg_join(full, sizeof(full), state->work, entry->path);
		if (error != 0)
			return error;

		/* It has to be there, and be a regular file. */
		error = lstat(full, &status);
		if (error != 0) {
			pkg_error("%s: %s is listed but not in the package", state->meta.name, entry->path);
			return ENOENT;
		}
		if (!S_ISREG(status.st_mode)) {
			pkg_error("%s: %s is not a regular file in the package", state->meta.name, entry->path);
			return EINVAL;
		}

		/* Its contents have to be the manifest's. */
		error = pkg_sha256_file(full, digest);
		if (error != 0) {
			pkg_error("%s: %s: %s", state->meta.name, entry->path, strerror(error));
			return error;
		}
		difference = memcmp(digest, entry->digest, sizeof(digest));
		if (difference != 0) {
			pkg_error("%s: %s does not match its checksum", state->meta.name, entry->path);
			return EBADMSG;
		}

		/* The mode is the manifest's. */
		if (((unsigned)status.st_mode & 07777U) != entry->mode) {
			error = chmod(full, (mode_t)entry->mode);
			if (error != 0) {
				error = errno;
				pkg_error("%s: %s", full, strerror(error));
				return error;
			}
		}
	}

	/* Succeeded: every file is as the manifest says. */
	return 0;
}

/* Moves every file of the package into the system, in the order of the manifest. */
static int
install_place_all(
	struct install_state *state)
{
	size_t i;
	int error;

	/* Makes the journal, one slot for each entry. */
	state->placed = calloc(state->manifest.count + 1U, sizeof(state->placed[0]));
	if (state->placed == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}

	/* Places each entry. */
	for (i = 0; i < state->manifest.count; i++) {
		error = install_place_entry(state, i);
		if (error != 0)
			return error;
	}

	/* Succeeded: every file is in the system. */
	return 0;
}

/* Puts one file or link in the system. */
static int
install_place_entry(
	struct install_state *state,
	size_t index)
{
	char parent[PKG_PATH_MAX];
	char full[PKG_PATH_MAX];
	char source[PKG_PATH_MAX];
	const struct pkg_entry *entry;
	struct install_placed *placed;
	struct stat status;
	const char *slash;
	size_t parent_length;
	int error;

	/* Names the entry's place in the system. */
	entry = &state->manifest.entry[index];
	error = pkg_join(full, sizeof(full), state->conf->root, entry->path);
	if (error != 0)
		return error;

	/* Makes the directories above it that are missing, and keeps their names for the record. */
	slash = strrchr(entry->path, '/');
	parent_length = (size_t)(slash - entry->path);
	if (parent_length > 0U) {
		memcpy(parent, entry->path, parent_length);
		parent[parent_length] = '\0';
		error = pkg_mkdir_p(state->conf->root, parent, &state->dirs);
		if (error != 0)
			return error;
	}

	/* Opens the journal's slot for this entry. */
	placed = &state->placed[state->placed_count];
	memset(placed, 0, sizeof(*placed));
	placed->entry = index;
	state->placed_count++;

	/* A file that is there (-f) is set aside before the package's takes its place. */
	error = lstat(full, &status);
	if (error == 0) {
		error = install_set_aside(state, index, full, placed);
		if (error != 0)
			return error;
	}

	/* A link is made from the manifest's target. */
	if (entry->kind == PKG_ENTRY_LINK) {
		error = symlink(entry->target, full);
		if (error != 0) {
			error = errno;
			pkg_error("%s: %s", full, strerror(error));
			return error;
		}
		placed->in_place = 1;
		return 0;
	}

	/* A file is renamed from the work directory. */
	error = pkg_join(source, sizeof(source), state->work, entry->path);
	if (error != 0)
		return error;
	error = rename(source, full);
	if (error != 0) {
		error = errno;
		if (error == EXDEV)
			pkg_error("%s: the system and %s are on different file systems", full, state->work);
		else
			pkg_error("%s: %s", full, strerror(error));
		return error;
	}
	placed->in_place = 1;

	/* Succeeded: the entry is in place. */
	return 0;
}

/* Moves a file that is in the way into the work directory, where the undo can find it. */
static int
install_set_aside(
	struct install_state *state,
	size_t index,
	const char *full,
	struct install_placed *placed)
{
	char target[PKG_PATH_MAX];
	int length;
	int error;

	/* Makes the directory the set-aside files go in, once. */
	if (!state->backup_made) {
		length = snprintf(state->backup, sizeof(state->backup), "%s/.backup", state->work);
		if (length < 0 || (size_t)length >= sizeof(state->backup)) {
			pkg_error("%s: path too long", state->work);
			return ENAMETOOLONG;
		}
		error = mkdir(state->backup, 0700);
		if (error != 0) {
			error = errno;
			pkg_error("%s: %s", state->backup, strerror(error));
			return error;
		}
		state->backup_made = 1;
	}

	/* Names the file's place there by its entry's number. */
	length = snprintf(target, sizeof(target), "%s/%lu", state->backup, (unsigned long)index);
	if (length < 0 || (size_t)length >= sizeof(target)) {
		pkg_error("%s: path too long", state->backup);
		return ENAMETOOLONG;
	}

	/* Moves it there. */
	error = rename(full, target);
	if (error != 0) {
		error = errno;
		pkg_error("%s: %s", full, strerror(error));
		return error;
	}
	placed->backed_up = 1;

	/* Succeeded: the file is set aside. */
	return 0;
}

/*
 * Puts the system back as it was before the install.
 *
 * Each file placed is removed and the one set aside for it restored, the
 * last placed first, then the directories made are removed if they are
 * empty.  Failures here are reported but do not stop the rest.
 */
static void
install_undo(
	struct install_state *state)
{
	char full[PKG_PATH_MAX];
	char saved[PKG_PATH_MAX];
	const struct pkg_entry *entry;
	const struct install_placed *placed;
	size_t i;
	int length;
	int error;

	/* Walks the journal from the end. */
	for (i = state->placed_count; i > 0U; i--) {
		placed = &state->placed[i - 1U];
		entry = &state->manifest.entry[placed->entry];
		error = pkg_join(full, sizeof(full), state->conf->root, entry->path);
		if (error != 0)
			continue;

		/* Removes the package's file, which is there only once it was placed. */
		if (placed->in_place) {
			error = unlink(full);
			if (error != 0)
				pkg_warning("%s: %s", full, strerror(errno));
		}

		/* Puts back the file that was set aside. */
		if (placed->backed_up) {
			length = snprintf(saved, sizeof(saved), "%s/%lu", state->backup, (unsigned long)placed->entry);
			if (length < 0 || (size_t)length >= sizeof(saved))
				continue;
			error = rename(saved, full);
			if (error != 0)
				pkg_warning("%s: could not be restored: %s", full, strerror(errno));
		}
	}

	/* Removes the directories the install made, the innermost first. */
	pkg_names_sort(&state->dirs);
	for (i = state->dirs.count; i > 0U; i--) {
		error = pkg_join(full, sizeof(full), state->conf->root, state->dirs.item[i - 1U]);
		if (error != 0)
			continue;
		(void)rmdir(full);
	}
}

/*
 * Writes the package's record.
 *
 * +META and +MANIFEST are the package's own text.  +DIRS lists the
 * directories made, +SOURCE says where the package came from (the port
 * when the package names one, else the file) and +DEPENDS lists the needs
 * one to a line.
 */
static int
install_write_record(
	const struct install_state *state,
	const char *file)
{
	struct pkg_record record;
	char source[PKG_PATH_MAX + 16U];
	char depends[PKG_DEPENDS_MAX + 2U];
	char name[PKG_NAME_MAX];
	const char *cursor;
	char *dirs;
	size_t dirs_length;
	size_t depends_length;
	size_t i;
	int source_length;
	int more;
	int error;

	/* Joins the directories, one to a line. */
	dirs_length = 0;
	for (i = 0; i < state->dirs.count; i++)
		dirs_length += strlen(state->dirs.item[i]) + 1U;
	dirs = malloc(dirs_length + 1U);
	if (dirs == NULL) {
		pkg_error("out of memory");
		return ENOMEM;
	}
	dirs_length = 0;
	for (i = 0; i < state->dirs.count; i++) {
		memcpy(dirs + dirs_length, state->dirs.item[i], strlen(state->dirs.item[i]));
		dirs_length += strlen(state->dirs.item[i]);
		dirs[dirs_length] = '\n';
		dirs_length++;
	}
	dirs[dirs_length] = '\0';

	/* Says where the package came from. */
	if (state->meta.origin[0] != '\0')
		source_length = snprintf(source, sizeof(source), "ports:%s\n", state->meta.origin);
	else
		source_length = snprintf(source, sizeof(source), "file:%s\n", file);
	if (source_length < 0 || (size_t)source_length >= sizeof(source)) {
		pkg_error("%s: source name too long", state->meta.name);
		free(dirs);
		return ENAMETOOLONG;
	}

	/* Lists the needs one to a line. */
	depends_length = 0;
	depends[0] = '\0';
	cursor = state->meta.depends;
	for (;;) {
		more = meta_next_depend(&cursor, name, sizeof(name));
		if (more <= 0)
			break;
		memcpy(depends + depends_length, name, strlen(name));
		depends_length += strlen(name);
		depends[depends_length] = '\n';
		depends_length++;
	}
	depends[depends_length] = '\0';

	/* Gathers the record's texts. */
	record.meta = state->meta_text;
	record.meta_length = state->meta_length;
	record.manifest = state->manifest_text;
	record.manifest_length = state->manifest_length;
	record.dirs = dirs;
	record.dirs_length = dirs_length;
	record.source = source;
	record.source_length = (size_t)source_length;
	record.depends = depends;
	record.depends_length = depends_length;

	/* Writes the record. */
	error = db_write(state->conf, state->meta.name, &record);
	free(dirs);
	if (error != 0)
		return error;

	/* Succeeded: the package is installed. */
	return 0;
}

/* Frees what the install holds and removes its work directory. */
static void
install_release(
	struct install_state *state)
{
	/* Removes the work directory, with what is left of the unpacked tree. */
	if (state->work_made)
		(void)pkg_remove_tree(state->work);

	/* Frees the memory. */
	free(state->placed);
	free(state->archive);
	free(state->meta_text);
	free(state->manifest_text);
	manifest_free(&state->manifest);
	pkg_names_free(&state->dirs);
}
