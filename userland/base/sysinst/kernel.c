/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel file and its backup.
 *
 * A new kernel is put in /boot/vmunix and the one it replaces is kept as
 * /boot/vmunix.old, which the boot loader starts when the Alt key is held.  A
 * kernel that was put in place but has not been started yet is marked by
 * /var/db/sysinst/kernel-unbooted, which holds its SHA-256 and the build
 * identification that the kernel reports as kern.osversion.  While the mark is
 * there the kernel that is being replaced has never been started, so it is not
 * kept as the backup: the backup stays the kernel that was last known to start.
 * The boot service removes the mark once the running kernel is the marked one.
 */

#include "sysinst.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<sys/sysctl.h>)
#include <sys/sysctl.h>
#define KERNEL_HAVE_SYSCTL 1
#endif
#endif

/* The largest kernel file whose build identification is looked for. */
#define KERNEL_SIZE_MAX		(512LL * 1024LL * 1024LL)

/* The name every kernel's build identification starts with. */
#define KERNEL_ID_PREFIX	"zedBSD "

/* The most the mark's file may hold. */
#define KERNEL_MARK_MAX		1024U

static int kernel_copy(int root_fd, const char *source, const char *destination, uint32_t mode);
static int kernel_id_dated(const char *text);
static int kernel_id_shaped(const char *text, size_t length);
static int kernel_swap_files(int root_fd, const char *first, const char *second, const char *scratch);

/*
 * Installs a kernel file to boot/vmunix.
 *
 * The previous kernel is backed up to boot/vmunix.old only when its SHA-256
 * differs and keep_previous is 0; with keep_previous set the backup is left as
 * it is.  replaced is set to 1 when /boot/vmunix is now another file than it
 * was, and to 0 when the kernel was the one there.  Returns 0 or an errno
 * value.
 */
int
su_kernel_apply(
	int root_fd,
	const char *new_kernel_rel,
	int keep_previous,
	int *replaced)
{
	uint8_t current_sha[32];
	uint8_t new_sha[32];
	int has_current;
	int difference;
	int error;

	/* Nothing is replaced yet. */
	*replaced = 0;
	if (new_kernel_rel == NULL)
		return EINVAL;

	/* The new kernel's digest, and the one there now. */
	error = su_records_sha256_file(root_fd, new_kernel_rel, new_sha);
	if (error != 0)
		return error;
	has_current = 0;
	error = su_records_sha256_file(root_fd, "boot/vmunix", current_sha);
	if (error == 0)
		has_current = 1;

	/* The kernel that is there is left as it is. */
	if (has_current) {
		difference = memcmp(current_sha, new_sha, 32U);
		if (difference == 0)
			return 0;
	}

	/* The new kernel is written beside the old one first. */
	error = kernel_copy(root_fd, new_kernel_rel, "boot/vmunix.new", 0644U);
	if (error != 0)
		return error;

	/* The kernel that is there becomes the backup, unless the backup is to stay. */
	if (has_current && !keep_previous) {
		error = unlinkat(root_fd, "boot/vmunix.old.tmp", 0);
		if (error != 0 && errno != ENOENT)
			return errno;
		error = linkat(root_fd, "boot/vmunix", root_fd, "boot/vmunix.old.tmp", 0);
		if (error != 0) {
			error = kernel_copy(root_fd, "boot/vmunix", "boot/vmunix.old.tmp", 0644U);
			if (error != 0)
				return error;
		}
		error = renameat(root_fd, "boot/vmunix.old.tmp", root_fd, "boot/vmunix.old");
		if (error != 0)
			return errno;
	}

	/* The new kernel takes the place. */
	error = renameat(root_fd, "boot/vmunix.new", root_fd, "boot/vmunix");
	if (error != 0)
		return errno;

	/* Succeeded: /boot/vmunix is the new kernel. */
	*replaced = 1;
	return 0;
}

/*
 * Exchanges the kernel and the backup (their files, not their records), so
 * that the next start runs the other.  Returns 0 or an errno value; ENOENT
 * when there is no backup.
 */
int
su_kernel_swap_previous(
	int root_fd)
{
	uint8_t old_sha[32];
	int error;

	/* There has to be a backup. */
	error = su_records_sha256_file(root_fd, "boot/vmunix.old", old_sha);
	if (error != 0)
		return ENOENT;

	/* The exchange is made by renames, so that a kernel is always in place. */
	error = kernel_swap_files(root_fd, "boot/vmunix", "boot/vmunix.old", "boot/vmunix.swap");
	if (error != 0)
		return error;

	/* Succeeded: the files are exchanged. */
	return 0;
}

/*
 * Finds the build identification in a kernel file: the string the kernel
 * reports as kern.osversion, "zedBSD VERSION (COMMIT DATE/COMPILER)", or
 * "zedBSD VERSION (COMMIT DATE)" of a kernel that does not name its compiler.
 * rel is the file's path under the root.  The identification is copied to id
 * (size bytes with the NUL).  The kernel is read whole, which is how large one
 * is.
 * Returns 0, ENOENT when the file has none, or an errno value.
 */
int
su_kernel_build_id(
	int root_fd,
	const char *rel,
	char *id,
	size_t size)
{
	struct stat status;
	uint8_t *data;
	uint8_t *position;
	uint8_t *end;
	size_t file_size;
	size_t used;
	size_t length;
	size_t prefix_length;
	ssize_t count;
	int fd;
	int difference;
	int error;

	/* The kernel file, which has to be of a size a kernel has. */
	fd = openat(root_fd, rel, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	error = fstat(fd, &status);
	if (error != 0) {
		error = errno;
		close(fd);
		return error;
	}
	if (!S_ISREG(status.st_mode) || status.st_size <= 0 || status.st_size > KERNEL_SIZE_MAX) {
		close(fd);
		return EINVAL;
	}
	file_size = (size_t)status.st_size;

	/* The file, whole, with a NUL after it so that a string at its end ends. */
	data = malloc(file_size + 1U);
	if (data == NULL) {
		close(fd);
		return ENOMEM;
	}
	used = 0;
	error = 0;
	while (used < file_size) {
		count = read(fd, data + used, file_size - used);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			error = errno;
			break;
		}
		if (count == 0)
			break;
		used += (size_t)count;
	}
	close(fd);
	if (error != 0) {
		free(data);
		return error;
	}
	data[used] = 0;

	/* Looks at each place the first byte of the prefix is, for a string of the shape. */
	prefix_length = strlen(KERNEL_ID_PREFIX);
	position = data;
	end = data + used;
	for (;;) {
		position = memchr(position, KERNEL_ID_PREFIX[0], (size_t)(end - position));
		if (position == NULL)
			break;
		difference = strncmp((const char *)position, KERNEL_ID_PREFIX, prefix_length);
		if (difference == 0) {
			length = strnlen((const char *)position, size);
			if (length < size && kernel_id_shaped((const char *)position, length)) {
				memcpy(id, position, length);
				id[length] = '\0';
				free(data);
				return 0;
			}
		}
		position++;
	}

	/* The kernel has no identification. */
	free(data);
	return ENOENT;
}

/*
 * Asks the running kernel for kern.osversion.  The text is copied to id (size
 * bytes with the NUL).  Returns 0, or an errno value when the kernel does not
 * say.
 */
int
su_kernel_running_id(
	char *id,
	size_t size)
{
#ifdef SYSINST_TEST_ENV
	const char *environment;

	/* A test names the running kernel in the environment. */
	environment = getenv("SYSINST_OSVERSION");
	if (environment == NULL)
		return ENOENT;
	if (strlen(environment) >= size)
		return ENOSPC;
	memcpy(id, environment, strlen(environment) + 1U);
	return 0;
#elif defined(KERNEL_HAVE_SYSCTL)
	int mib[2];
	size_t length;
	int error;

	/* Reads the string kern.osversion. */
	mib[0] = CTL_KERN;
	mib[1] = KERN_OSVERSION;
	length = size - 1U;
	error = sysctl(mib, 2U, id, &length, NULL, 0U);
	if (error != 0)
		return errno;
	id[length] = '\0';

	/* Succeeded: the running kernel is named. */
	return 0;
#else
	(void)id;
	(void)size;
	return ENOSYS;
#endif
}

/*
 * Reads the mark of a kernel that has not been started yet.  Returns 0 with
 * the mark, ENOENT when there is none, or an errno value.
 */
int
su_kernel_mark_read(
	int root_fd,
	struct su_kernel_mark *mark)
{
	char text[KERNEL_MARK_MAX + 1U];
	char *line;
	char *next;
	ssize_t count;
	int fd;
	int error;

	/* The file. */
	memset(mark, 0, sizeof(*mark));
	fd = openat(root_fd, SYSINST_KERNEL_UNBOOTED_REL, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	count = read(fd, text, KERNEL_MARK_MAX);
	error = errno;
	close(fd);
	if (count < 0)
		return error;
	text[count] = '\0';

	/* Its two lines. */
	line = text;
	while (line != NULL && *line != '\0') {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next = '\0';
			next++;
		}
		if (strncmp(line, "sha256=", 7U) == 0)
			snprintf(mark->sha256, sizeof(mark->sha256), "%s", line + 7);
		else if (strncmp(line, "build_id=", 9U) == 0)
			snprintf(mark->build_id, sizeof(mark->build_id), "%s", line + 9);
		line = next;
	}

	/* A mark with no digest is none. */
	if (mark->sha256[0] == '\0')
		return ENOENT;

	/* Succeeded: the mark is read. */
	return 0;
}

/*
 * Writes the mark: the kernel's SHA-256 and its build identification (empty
 * when the kernel has none).  The file is written under another name and
 * renamed.  Returns 0 or an errno value.
 */
int
su_kernel_mark_write(
	int root_fd,
	const char *sha256,
	const char *build_id)
{
	char text[KERNEL_MARK_MAX];
	int fd;
	int length;
	int error;

	/* The text. */
	length = snprintf(text, sizeof(text), "sha256=%s\nbuild_id=%s\n", sha256, build_id);
	if (length < 0 || (size_t)length >= sizeof(text))
		return ENAMETOOLONG;

	/* Written whole under a new name. */
	fd = openat(root_fd, SYSINST_KERNEL_UNBOOTED_REL ".tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0)
		return errno;
	error = 0;
	if (write(fd, text, (size_t)length) != length)
		error = EIO;
	if (error == 0 && fsync(fd) != 0)
		error = errno;
	close(fd);
	if (error != 0)
		return error;

	/* Put in its place. */
	error = renameat(root_fd, SYSINST_KERNEL_UNBOOTED_REL ".tmp", root_fd, SYSINST_KERNEL_UNBOOTED_REL);
	if (error != 0)
		return errno;

	/* Succeeded: the kernel is marked. */
	return 0;
}

/*
 * Removes the mark.
 */
void
su_kernel_mark_clear(
	int root_fd)
{
	/* A mark that is not there is not a problem. */
	(void)unlinkat(root_fd, SYSINST_KERNEL_UNBOOTED_REL, 0);
}

/*
 * Tells whether the kernel in /boot/vmunix is one that has not been started:
 * there is a mark and its digest is the kernel's.  A mark of another kernel
 * (one that was swapped in by hand) says nothing.
 */
int
su_kernel_unbooted(
	int root_fd)
{
	struct su_kernel_mark mark;
	uint8_t sha[32];
	char hex[65];
	int difference;
	int error;

	/* The mark. */
	error = su_kernel_mark_read(root_fd, &mark);
	if (error != 0)
		return 0;

	/* It is of the kernel that is in place. */
	error = su_records_sha256_file(root_fd, "boot/vmunix", sha);
	if (error != 0)
		return 0;
	su_records_hex(sha, hex);
	difference = strcmp(mark.sha256, hex);
	if (difference != 0)
		return 0;

	/* The kernel in place has not been started. */
	return 1;
}

/*
 * Takes the mark away when the running kernel is the marked one: the kernel
 * started, so it is known to start.  A mark of a kernel that is not in place
 * any more is taken away too.  A mark with no build identification, or
 * when the running kernel does not say which it is, stays.
 */
void
su_kernel_check_booted(
	int root_fd)
{
	struct su_kernel_mark mark;
	char running[SU_KERNEL_ID_MAX];
	uint8_t sha[32];
	char hex[65];
	int difference;
	int error;

	/* No mark, nothing to check. */
	error = su_kernel_mark_read(root_fd, &mark);
	if (error != 0)
		return;

	/* A mark of a kernel that is not in place has no meaning. */
	error = su_records_sha256_file(root_fd, "boot/vmunix", sha);
	if (error == 0) {
		su_records_hex(sha, hex);
		difference = strcmp(mark.sha256, hex);
		if (difference != 0) {
			su_kernel_mark_clear(root_fd);
			return;
		}
	}

	/* A kernel with no identification cannot be told from the others. */
	if (mark.build_id[0] == '\0')
		return;

	/* The running kernel's identification. */
	error = su_kernel_running_id(running, sizeof(running));
	if (error != 0)
		return;

	/* The marked kernel is the one running: it started. */
	difference = strcmp(running, mark.build_id);
	if (difference == 0)
		su_kernel_mark_clear(root_fd);
}

/*
 * Copies a file of the root to another name in the root and makes it reach
 * the disk.  Returns 0 or an errno value.
 */
static int
kernel_copy(
	int root_fd,
	const char *source,
	const char *destination,
	uint32_t mode)
{
	uint8_t buffer[8192];
	ssize_t count;
	ssize_t written;
	int source_fd;
	int destination_fd;
	int error;

	/* The two files. */
	source_fd = openat(root_fd, source, O_RDONLY | O_NOFOLLOW);
	if (source_fd < 0)
		return errno;
	destination_fd = openat(root_fd, destination, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, (mode_t)mode);
	if (destination_fd < 0) {
		error = errno;
		close(source_fd);
		return error;
	}

	/* Each run of bytes. */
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
		written = write(destination_fd, buffer, (size_t)count);
		if (written != count) {
			error = EIO;
			if (written < 0)
				error = errno;
			break;
		}
	}
	close(source_fd);
	if (error == 0 && fsync(destination_fd) != 0)
		error = errno;
	close(destination_fd);

	/* Reports whether the copy is whole. */
	return error;
}

/*
 * Tells whether text starts with a build date, "YYYY-MM-DD" or "unknown",
 * followed by the slash before the compiler or the closing parenthesis.
 */
static int
kernel_id_dated(
	const char *text)
{
	static const char pattern[] = "dddd-dd-dd";
	size_t index;
	int difference;
	int digit;

	/* A build with no date to give names it unknown. */
	difference = strncmp(text, "unknown", 7U);
	if (difference == 0)
		return text[7] == '/' || text[7] == ')';

	/* Each d is a digit and the rest are as written; a NUL ends the match. */
	for (index = 0; pattern[index] != '\0'; index++) {
		if (pattern[index] == 'd') {
			digit = isdigit((unsigned char)text[index]);
			if (!digit)
				return 0;
		} else if (text[index] != pattern[index]) {
			return 0;
		}
	}

	/* The date ends here. */
	return text[index] == '/' || text[index] == ')';
}

/*
 * Tells whether a string is a kernel's build identification:
 * "zedBSD VERSION (COMMIT DATE)", or with the compiler joined to the date as
 * "(COMMIT DATE/COMPILER)", the version, commit and date being words.  The
 * date tells it from the names of drivers, which have the same outline.
 */
static int
kernel_id_shaped(
	const char *text,
	size_t length)
{
	size_t position;
	size_t words;
	size_t word_length;
	const char *date;
	int character;
	int dated;

	/* The prefix, then a version word. */
	if (length < strlen(KERNEL_ID_PREFIX) + 8U)
		return 0;
	if (strncmp(text, KERNEL_ID_PREFIX, strlen(KERNEL_ID_PREFIX)) != 0)
		return 0;
	position = strlen(KERNEL_ID_PREFIX);

	/* Every byte is printable, and the words are those of the pattern: VERSION, "(COMMIT", "DATE...)". */
	words = 0;
	word_length = 0;
	for (; position < length; position++) {
		character = (unsigned char)text[position];
		if (!isprint(character))
			return 0;
		if (character == ' ') {
			if (word_length == 0U)
				return 0;
			words++;
			word_length = 0;
		} else {
			word_length++;
		}
	}
	if (word_length == 0U)
		return 0;
	words++;
	if (words != 3U)
		return 0;

	/* The last byte closes the parenthesis that the second word opened. */
	if (text[length - 1U] != ')')
		return 0;

	/* Finds the parenthesis. */
	date = strstr(text, " (");
	if (date == NULL)
		return 0;

	/* The word after the commit is the date. */
	date = strchr(date + 2, ' ');
	if (date == NULL)
		return 0;

	/* A driver's name has no date there. */
	dated = kernel_id_dated(date + 1);
	if (!dated)
		return 0;

	/* Succeeded: the string has the shape. */
	return 1;
}

/*
 * Exchanges two files of the root by renames through a third name.  Returns 0
 * or an errno value.
 */
static int
kernel_swap_files(
	int root_fd,
	const char *first,
	const char *second,
	const char *scratch)
{
	int error;

	/* The first moves aside, the second takes its place, and the first becomes the second. */
	error = renameat(root_fd, first, root_fd, scratch);
	if (error != 0)
		return errno;
	error = renameat(root_fd, second, root_fd, first);
	if (error != 0) {
		error = errno;
		(void)renameat(root_fd, scratch, root_fd, first);
		return error;
	}
	error = renameat(root_fd, scratch, root_fd, second);
	if (error != 0)
		return errno;

	/* Succeeded: the files are exchanged. */
	return 0;
}
