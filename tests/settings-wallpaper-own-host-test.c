/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of the keeping of a picture of the user's own
 * (userland/desktop/settings/wallpaper-own.c), in a folder of its own
 * ($1): the copy's bytes and mode, the original left as it is, the same
 * picture kept once, another of the same name numbered, a file that is no
 * picture refused with nothing left, one already in the folder used where
 * it is, a long name cut at a character, and a folder that cannot be
 * written leaving no temporary file.
 */

#include "userland/desktop/settings/wallpaper-own.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { printf("FAIL line %d: %s\n", __LINE__, #condition); failed++; } else { passed++; } } while (0)

static int passed;
static int failed;

/* Writes a file of the given bytes. */
static void
put(const char *path, const void *bytes, size_t length)
{
	FILE *file;

	file = fopen(path, "wb");
	assert(file != NULL);
	assert(fwrite(bytes, 1U, length, file) == length);
	assert(fclose(file) == 0);
}

/* Tells whether a file holds exactly the bytes. */
static int
holds(const char *path, const void *bytes, size_t length)
{
	static unsigned char got[65536];
	FILE *file;
	size_t count;

	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	count = fread(got, 1U, sizeof(got), file);
	(void)fclose(file);
	return count == length && memcmp(got, bytes, length) == 0;
}

/* Counts the entries of a folder, hidden ones included. */
static int
entries(const char *folder)
{
	DIR *directory;
	struct dirent *entry;
	int count;

	directory = opendir(folder);
	if (directory == NULL)
		return -1;
	count = 0;
	while ((entry = readdir(directory)) != NULL) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		count++;
	}
	(void)closedir(directory);
	return count;
}

/* Gives a path's last part. */
static const char *
base(const char *path)
{
	return strrchr(path, '/') + 1;
}

/* Tells whether bytes are whole UTF-8 characters. */
static int
whole_utf8(const char *text)
{
	const unsigned char *at;
	int more;

	for (at = (const unsigned char *)text; *at != 0U; at++) {
		if (*at < 0x80U)
			continue;
		more = (*at >= 0xf0U) ? 3 : (*at >= 0xe0U) ? 2 : (*at >= 0xc0U) ? 1 : -1;
		if (more < 0)
			return 0;
		while (more-- > 0) {
			at++;
			if ((*at & 0xc0U) != 0x80U)
				return 0;
		}
	}
	return 1;
}

int
main(int argc, char **argv)
{
	static const unsigned char jpeg[] = { 0xff, 0xd8, 0xff, 0xe0, 'o', 'n', 'e', 1, 2, 3, 4 };
	static const unsigned char other[] = { 0xff, 0xd8, 0xff, 0xe0, 't', 'w', 'o', 1, 2, 3, 4 };
	static const unsigned char png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 5, 6 };
	char folder[512], source[512], again[512], data[512], kept[256], second[256], path[1024], name[256];
	struct stat status;
	const char *root;
	unsigned index;
	int error;

	assert(argc == 2);
	root = argv[1];
	(void)snprintf(data, sizeof(data), "%s/data", root);
	assert(setenv("XDG_DATA_HOME", data, 1) == 0);
	(void)snprintf(folder, sizeof(folder), "%s/keiland/wallpapers", data);
	(void)snprintf(source, sizeof(source), "%s/beach.jpg", root);
	put(source, jpeg, sizeof(jpeg));

	/* The folder's name, from XDG_DATA_HOME and from HOME. */
	CHECK(se_wallpaper_own_folder(path, sizeof(path)) == 0 && strcmp(path, folder) == 0);
	assert(unsetenv("XDG_DATA_HOME") == 0 && setenv("HOME", "/home/someone", 1) == 0);
	CHECK(se_wallpaper_own_folder(path, sizeof(path)) == 0 && strcmp(path, "/home/someone/.local/share/keiland/wallpapers") == 0);
	assert(setenv("XDG_DATA_HOME", data, 1) == 0);

	/* A text file with a picture's name is refused, and nothing is made. */
	(void)snprintf(path, sizeof(path), "%s/words.png", root);
	put(path, "not a picture\n", 14U);
	CHECK(se_wallpaper_own_keep(path, kept, sizeof(kept)) == EINVAL);
	CHECK(entries(folder) <= 0);

	/* A FIFO is refused at once. */
	(void)snprintf(path, sizeof(path), "%s/pipe.jpg", root);
	assert(mkfifo(path, 0600) == 0);
	(void)alarm(5U);
	CHECK(se_wallpaper_own_keep(path, kept, sizeof(kept)) == EINVAL);
	(void)alarm(0U);

	/* A file over 64 MB is refused. */
	(void)snprintf(path, sizeof(path), "%s/huge.jpg", root);
	put(path, jpeg, sizeof(jpeg));
	assert(truncate(path, 64L * 1024L * 1024L + 1L) == 0);
	CHECK(se_wallpaper_own_keep(path, kept, sizeof(kept)) == EINVAL);
	assert(truncate(path, 0) == 0);
	CHECK(se_wallpaper_own_keep(path, kept, sizeof(kept)) == EINVAL);

	/* A JPEG is copied: the same bytes, the user's alone, the original as it was. */
	error = se_wallpaper_own_keep(source, kept, sizeof(kept));
	CHECK(error == 0);
	(void)snprintf(path, sizeof(path), "%s/beach.jpg", folder);
	CHECK(strcmp(kept, path) == 0);
	CHECK(holds(kept, jpeg, sizeof(jpeg)));
	CHECK(stat(kept, &status) == 0 && (status.st_mode & 07777) == 0600);
	CHECK(holds(source, jpeg, sizeof(jpeg)));
	CHECK(entries(folder) == 1);
	CHECK(stat(folder, &status) == 0 && (status.st_mode & 07777) == 0700);

	/* The same picture again is kept once. */
	CHECK(se_wallpaper_own_keep(source, second, sizeof(second)) == 0 && strcmp(second, kept) == 0);
	CHECK(entries(folder) == 1);

	/* Another picture of the same name gets a number; the first stays. */
	(void)snprintf(again, sizeof(again), "%s/more", root);
	assert(mkdir(again, 0700) == 0);
	(void)snprintf(again, sizeof(again), "%s/more/beach.jpg", root);
	put(again, other, sizeof(other));
	CHECK(se_wallpaper_own_keep(again, second, sizeof(second)) == 0 && strcmp(base(second), "beach-2.jpg") == 0);
	CHECK(holds(second, other, sizeof(other)) && holds(kept, jpeg, sizeof(jpeg)));
	CHECK(se_wallpaper_own_keep(again, second, sizeof(second)) == 0 && strcmp(base(second), "beach-2.jpg") == 0);
	CHECK(entries(folder) == 2);

	/* One already in the folder is used where it is. */
	CHECK(se_wallpaper_own_keep(kept, second, sizeof(second)) == 0 && strcmp(second, kept) == 0);
	CHECK(entries(folder) == 2);

	/* The ending follows what the file is, and a hidden name is not kept hidden. */
	(void)snprintf(path, sizeof(path), "%s/shot.JPEG", root);
	put(path, png, sizeof(png));
	CHECK(se_wallpaper_own_keep(path, second, sizeof(second)) == 0 && strcmp(base(second), "shot.png") == 0);
	(void)snprintf(path, sizeof(path), "%s/.secret.jpg", root);
	put(path, png, sizeof(png));
	CHECK(se_wallpaper_own_keep(path, second, sizeof(second)) == 0 && strcmp(base(second), "picture.png") == 0);

	/* A long Japanese name is cut at a character's edge. */
	name[0] = '\0';
	for (index = 0U; index < 25U; index++)
		strcat(name, "\xe5\x86\x99");
	(void)snprintf(path, sizeof(path), "%s/a%s.jpg", root, name);
	put(path, jpeg, sizeof(jpeg));
	CHECK(se_wallpaper_own_keep(path, second, sizeof(second)) == 0);
	CHECK(strlen(base(second)) == 58U + 4U && whole_utf8(base(second)));

	/* A name in the folder that points nowhere is passed over. */
	(void)snprintf(path, sizeof(path), "%s/lost.jpg", folder);
	assert(symlink("/nowhere/at/all", path) == 0);
	(void)snprintf(path, sizeof(path), "%s/lost.jpg", root);
	put(path, jpeg, sizeof(jpeg));
	CHECK(se_wallpaper_own_keep(path, second, sizeof(second)) == 0 && strcmp(base(second), "lost-2.jpg") == 0);

	/* Room too small for the path. */
	CHECK(se_wallpaper_own_keep(source, second, 8U) == ENAMETOOLONG);

	/* A folder that cannot be written: the errno value, and no temporary file. */
	if (geteuid() != 0) {
		int before;

		before = entries(folder);
		(void)snprintf(path, sizeof(path), "%s/new.jpg", root);
		put(path, other, sizeof(other));
		assert(chmod(folder, 0500) == 0);
		CHECK(se_wallpaper_own_keep(path, second, sizeof(second)) == EACCES);
		CHECK(entries(folder) == before);
		assert(chmod(folder, 0700) == 0);
	}

	printf("settings-wallpaper-own-host-test: %d passed, %d failed\n", passed, failed);
	return failed != 0;
}
