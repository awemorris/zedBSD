/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * File HAL for standard C I/O
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 1996-2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * [Archive File Format]
 *
 * struct header {
 *     u64 file_count;
 *     struct file_entry {
 *         u8  file_name[256]; // Obfuscated
 *         u64 file_size;
 *         u64 file_offset;
 *     } [file_count];
 * };
 * u8 file_body[file_count][file_length]; // Obfuscated
 */

#include <strato/strato.h>

#if defined(HAL_TARGET_PC98)
/* The PC-98 port's function to call between the steps of a long job. */
extern void (*pc98_long_job_hook)(void);
#endif
#include "stdfile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#if defined(HAL_TARGET_ZEDBSD)
#include <errno.h>
#include <unistd.h>
#endif

/* Win32 */
#ifdef HAL_TARGET_WINDOWS
#include <fcntl.h>
#endif

/*
 * The "key" of obfuscation
 */

/* The key. */
#define OBFUSCATION_KEY	(0xabadcafedeadbeef)

/* The key is shuffled so that decompilers cannot read it directly. */
static volatile uint64_t key_obfuscated =
	~((((OBFUSCATION_KEY >> 56) & 0xff) << 0) |
	  (((OBFUSCATION_KEY >> 48) & 0xff) << 8) |
	  (((OBFUSCATION_KEY >> 40) & 0xff) << 16) |
	  (((OBFUSCATION_KEY >> 32) & 0xff) << 24) |
	  (((OBFUSCATION_KEY >> 24) & 0xff) << 32) |
	  (((OBFUSCATION_KEY >> 16) & 0xff) << 40) |
	  (((OBFUSCATION_KEY >> 8)  & 0xff) << 48) |
	  (((OBFUSCATION_KEY >> 0)  & 0xff) << 56));

/* Shuffled key. */
static volatile uint64_t key_reversed;

/* Use indirect addressing to avoid storing key_reserved to a register on x86. (no effect on Arm.) */
static volatile uint64_t *key_ref = &key_reversed;

/* These keys are not secret. */
static const uint64_t NEXT_MASK1 = 0xafcb8f2ff4fff33f;
static const uint64_t NEXT_MASK2 = 0xfcbfaff8f2f4f3f0;

/*
 * Package
 */

/* Maximum entries in a package. */
#if defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCTA)
#define ENTRY_SIZE		(1024)
#else
#define ENTRY_SIZE		(65536)
#endif

/* File name length for an entry. */
#define FILE_NAME_SIZE		(256)

/* Package file entry. */
struct file_entry {
	/* File name. */
	char name[FILE_NAME_SIZE];

	/* File size. */
	uint64_t size;

	/* Offset in the package file. */
	uint64_t offset;
};

/* Package file path. */
static char *package_path;

/* File entry count. */
static uint64_t entry_count;

/* File entry table. */
static struct file_entry entry[ENTRY_SIZE];

/*
 * File read stream.
 */
struct hal_rfile {
	/* Is a packaged file? */
	bool is_packaged;

	/* Is obfuscated? */
	bool is_obfuscated;

	/* stdio FILE pointer */
	FILE *fp;

	/* Obfuscation parameters */
	uint64_t next_random;
	uint64_t prev_random;

	/* Effective for a packaged file: */
	uint64_t index;
	uint64_t size;
	uint64_t offset;
	uint64_t pos;
};

/*
 * File write stream.
 */
struct hal_wfile {
	FILE *fp;
	uint64_t next_random;
};

/*
 * Forward declarations.
 */
static bool open_package(struct hal_rfile *rf, const char *path);
static bool open_real(struct hal_rfile *rf, const char *path);
static void ungetc_rfile(struct hal_rfile *rf, char c);
static void set_random_seed(uint64_t index, uint64_t *next_random);
static char get_next_random(uint64_t *next_random, uint64_t *prev_random);
static void rewind_random(uint64_t *next_random, uint64_t *prev_random);
#if defined(HAL_TARGET_ZEDBSD)
static void log_split_error(const char *file, const struct save_name *parsed);
static bool open_wfile_zedbsd(const char *file, struct hal_wfile *wf);
static bool remove_file_zedbsd(const char *file);
#endif

/*
 * Initialize the stdfile module.
 */
bool
init_file(void)
{
#if defined(HAL_TARGET_WINDOWS) && defined(HAL_USE_CONSOLE)
	/* suika3-console.exe does not use the package file. */
	return true;
#else
	FILE *fp;
	uint64_t i, next_random;
	int j;

	/* Get a real path to a package file. */
	package_path = make_real_path(HAL_PACKAGE_FILE);
	if (package_path == NULL)
		return false;

	/* Try opening a package file. */
#ifdef HAL_TARGET_WINDOWS
	_fmode = _O_BINARY;
#ifdef _UNICODE
	fp = _wfopen(win32_utf8_to_utf16(package_path), L"rb");
#else
	fp = fopen(package_path, "rb");
#endif
#else
	fp = fopen(package_path, "rb");
#endif
	if (fp == NULL) {
		/* Failed to open. */
#if defined(HAL_TARGET_IOS) || defined(HAL_TARGET_WASM)
		/* Fail: On iOS and Emscripten, we need a package file. */
		return false;
#else
		/* On other platforms, we won't use a package file. */
		free(package_path);
		package_path = NULL;
		return true;
#endif
	}

	/* Read the number of the file entries. */
	if (fread(&entry_count, sizeof(uint64_t), 1, fp) < 1) {
		hal_log_error("Corrupted package file.");
		fclose(fp);
		return false;
	}
#if !defined(HAL_TARGET_WASM)
	entry_count = hal_le_to_host_64(entry_count);
#endif
	if (entry_count > ENTRY_SIZE) {
		hal_log_error("Corrupted package file.");
		fclose(fp);
		return false;
	}

	/* Read the file entries. */
	for (i = 0; i < entry_count; i++) {
		if (fread(&entry[i].name, FILE_NAME_SIZE, 1, fp) < 1)
			break;
		set_random_seed(i, &next_random);
		for (j = 0; j < FILE_NAME_SIZE; j++)
			entry[i].name[j] ^= get_next_random(&next_random, NULL);
		if (fread(&entry[i].size, sizeof(uint64_t), 1, fp) < 1)
			break;
		if (fread(&entry[i].offset, sizeof(uint64_t), 1, fp) < 1)
			break;
#if !defined(HAL_TARGET_WASM)
		entry[i].size = hal_le_to_host_64(entry[i].size);
		entry[i].offset = hal_le_to_host_64(entry[i].offset);
#endif
	}
	if (i != entry_count) {
		hal_log_error("Package file corrupted.");
		fclose(fp);
		return false;
	}

	/*
	 * Close the package for now;
	 * we will reopen a FILE pointer per an input stream.
	 */
	fclose(fp);

	return true;
#endif
}

/*
 * Cleanup the stdfile module.
 */
void
cleanup_file(void)
{
	if (package_path != NULL) {
		free(package_path);
		package_path = NULL;
	}
}

/*
 * Check whether a file exists.
 */
bool
hal_check_file_exist(
	const char *file)
{
	FILE *fp;
	uint64_t i;
	char *real_path;
#if defined(HAL_TARGET_ZEDBSD)
	struct save_name parsed;
	int fd;

	/* Parse the path; paths under save/ are checked only inside the save directory. */
	if (!split_save_name(file, &parsed)) {
		log_split_error(file, &parsed);
		return false;
	}

	if (parsed.in_save) {
		if (parsed.has_dotdot || parsed.not_file) {
			hal_log_error("Invalid save file path: %s", file);
			return false;
		}
		fd = open_save_read_fd(parsed.parts, parsed.part_count);
		if (fd < 0)
			return false;
		close(fd);
		return true;
	}
#endif

	/* If we're using a package file. */
	if (package_path != NULL) {
		/* Check whether a file entry exists in the package. */
		for (i = 0; i < entry_count; i++) {
			if (strcasecmp(entry[i].name, file) == 0) {
				/* Entry exists. */
				return true;
			}
		}
	}

#if defined(HAL_TARGET_IOS) || defined(HAL_TARGET_WASM)
	if (strncmp(file, "save/", 5) != 0) {
		(void)fp;
		return false;
	}
#endif

	/* Make a real file path. */
	real_path = make_real_path(file);
	if (real_path == NULL)
		return false;

	/* Open a FILE pointer. */
#ifdef HAL_TARGET_WINDOWS
	_fmode = _O_BINARY;
#ifdef _UNICODE
	fp = _wfopen(win32_utf8_to_utf16(real_path), L"rb");
#else
	fp = fopen(real_path, "rb");
#endif
#else
	fp = fopen(real_path, "rb");
#endif

	/* Check if file exists. */
	free(real_path);
	if (fp == NULL) {
		/* Doesn't exist. */
		return false;
	}

	/* File exists. */
	fclose(fp);
	return true;
}

/*
 * Open a read file stream.
 */
bool
hal_open_rfile(
	const char *path,
	struct hal_rfile **f)
{
	struct hal_rfile *fs;
#if defined(HAL_TARGET_ZEDBSD)
	struct save_name parsed;
	int fd;
#endif

	/* Allocate a file struct. */
	fs = malloc(sizeof(struct hal_rfile));
	if (fs == NULL) {
		hal_log_out_of_memory();
		return false;
	}

#if defined(HAL_TARGET_ZEDBSD)
	/* Parse the path; paths under save/ are opened only from the save directory fd. */
	if (!split_save_name(path, &parsed)) {
		log_split_error(path, &parsed);
		free(fs);
		return false;
	}

	if (parsed.in_save) {
		if (parsed.has_dotdot || parsed.not_file) {
			hal_log_error("Invalid save file path: %s", path);
			free(fs);
			return false;
		}
		fd = open_save_read_fd(parsed.parts, parsed.part_count);
		if (fd < 0) {
			free(fs);
			return false;
		}
		fs->fp = fdopen(fd, "rb");
		if (fs->fp == NULL) {
			close(fd);
			free(fs);
			return false;
		}
		fs->is_packaged = false;
		fs->is_obfuscated = false;
		*f = fs;
		return true;
	}
#endif

	/* If we're using a package file. */
	if (package_path != NULL) {
		/* Open a package file. */
		if (open_package(fs, path)) {
			/* Succeeded. */
			*f = fs;
			return true;
		}
	}

#if defined(HAL_TARGET_IOS) || defined(HAL_TARGET_WASM)
	if (strncmp(path, "save/", 5) != 0)
		return false;
#endif

	/* Open a real file. */
	if (!open_real(fs, path)) {
		free(fs);
		return false;
	}

	/* Succeeded. */
	*f = fs;
	return true;
}

/* Open a file in the package. */
static bool
open_package(
	struct hal_rfile *f,
	const char *path)
{
	uint64_t i;
		
	/* Search a file entry on the package. */
	for (i = 0; i < entry_count; i++) {
		if (strcasecmp(entry[i].name, path) == 0)
			break;
	}
	if (i == entry_count) {
		/* Not found. */
		//hal_log_error("Cannot open file \"%s\".", path);
		return false;
	}

	/* Open a new FILE pointer to the package file. */
#ifdef HAL_TARGET_WINDOWS
	_fmode = _O_BINARY;
#ifdef _UNICODE
	f->fp = _wfopen(win32_utf8_to_utf16(package_path), L"rb");
#else
	f->fp = fopen(package_path, "rb");
#endif
#else
	f->fp = fopen(package_path, "rb");
#endif
	if (f->fp == NULL) {
		//hal_log_error("Cannot open file \"%s\".", package_path);
		return false;
	}

	/* Seek to the offset. */
	if (fseek(f->fp, (long)entry[i].offset, SEEK_SET) != 0) {
		//hal_log_error("Cannot read file \"%s\".", HAL_PACKAGE_FILE);
		fclose(f->fp);
		return false;
	}

	/* Setup the file struct. */
	f->is_packaged = true;
	f->is_obfuscated = true;
	f->index = i;
	f->size = entry[i].size;
	f->offset = entry[i].offset;
	f->pos = 0;
	set_random_seed(i, &f->next_random);
	f->prev_random = 0;

	return true;
}

/* Open a real file on a file system. */
static bool
open_real(
	struct hal_rfile *f,
	const char *path)
{
	char *real_path;

	/* Make a real path on the OS's file system. */
	real_path = make_real_path(path);
	if (real_path == NULL)
		return false;

	/* Open a real file. */
#ifdef HAL_TARGET_WINDOWS
	_fmode = _O_BINARY;
#ifdef _UNICODE
	f->fp = _wfopen(win32_utf8_to_utf16(real_path), L"rb");
#else
	f->fp = fopen(real_path, "rb");
#endif
#else
	f->fp = fopen(real_path, "rb");
#endif
	free(real_path);
	if (f->fp == NULL)
		return false;

	f->is_packaged = false;
	f->is_obfuscated = false;

	return true;
}

/*
 * Get a file size.
 */
bool
hal_get_rfile_size(
	struct hal_rfile *f,
	size_t *ret)
{
	long pos, len;

	/* If f points to a package entry. */
	if (f->is_packaged) {
		*ret = (size_t)f->size;
		return true;
	}

	/* Return a real file size. */
	pos = ftell(f->fp);
	fseek(f->fp, 0, SEEK_END);
	len = ftell(f->fp);
	fseek(f->fp, pos, SEEK_SET);
	*ret = (size_t)len;
	return true;
}

/*
 * Enable de-obfuscation on a read file stream.
 */
void
hal_decode_rfile(
	struct hal_rfile *f)
{
	/* Setup the file struct. */
	f->is_obfuscated = true;
	set_random_seed(0, &f->next_random);
}

/*
 * Read bytes from a read file stream.
 */
bool
hal_read_rfile(
	struct hal_rfile *f,
	void *buf,
	size_t size,
	size_t *ret)
{
	size_t len, obf;

	assert(f != NULL);
	assert(f->fp != NULL);

#if defined(HAL_TARGET_PC98)
	/* A large read can outlast the sound buffer. */
	if (pc98_long_job_hook != NULL)
		pc98_long_job_hook();
#endif

	if (f->is_packaged) {
		/*
		 * For the case f points to a package entry.
		 */

		/* Read. */
		if (f->pos + size > f->size)
			size = (size_t)(f->size - f->pos);
		if (size == 0)
			return false;
		len = fread(buf, 1, size, f->fp);
		f->pos += len;

		/* Do obfuscation decode. */
		for (obf = 0; obf < len; obf++)
			*(((char *)buf) + obf) ^= get_next_random(&f->next_random, &f->prev_random);
	} else {
		/*
		 * For the case f points to a real file.
		 */

		/* Read. */
		len = fread(buf, 1, size, f->fp);

		/* Do obfuscation decode. */
		if (f->is_obfuscated) {
			for (obf = 0; obf < len; obf++)
				*(((char *)buf) + obf) ^= get_next_random(&f->next_random, &f->prev_random);
		}

	}

	*ret = len;
	if (len == 0)
		return false;

	return true;
}

/*
 * Read a u64 from a file stream.
 */
bool
get_rfile_u64(
	struct hal_rfile *f,
	uint64_t *data)
{
	uint64_t val;
	size_t ret;

	if (!hal_read_rfile(f, &val, 8, &ret))
		return false;
	if (ret != 8)
		return false;

#if !defined(HAL_TARGET_WASM)
	*data = hal_le_to_host_64(val);
#else
	*data = val;
#endif

	return true;
}

/*
 * Read a u32 from a file stream.
 */
bool
hal_get_rfile_u32(
	struct hal_rfile *f,
	uint32_t *data)
{
	uint32_t val;
	size_t ret;

	if (!hal_read_rfile(f, &val, 4, &ret))
		return false;
	if (ret != 4)
		return false;

#if !defined(HAL_TARGET_WASM)
	*data = hal_le_to_host_32(val);
#else
	*data = val;
#endif

	return true;
}

/*
 * Read a u16 from a file stream.
 */
bool
hal_get_rfile_u16(
	struct hal_rfile *f,
	uint16_t *data)
{
	uint16_t val;
	size_t ret;

	if (!hal_read_rfile(f, &val, 2, &ret))
		return false;
	if (ret != 2)
		return false;

#if !defined(HAL_TARGET_WASM)
	*data = hal_le_to_host_16(val);
#else
	*data = val;
#endif

	return true;
}

/*
 * Read a u8 from a file stream.
 */
bool
hal_get_rfile_u8(
	struct hal_rfile *f,
	uint8_t *data)
{
	uint8_t val;
	size_t ret;

	if (!hal_read_rfile(f, &val, 1, &ret))
		return false;
	if (ret != 1)
		return false;

	*data = val;

	return true;
}

/*
 * Read a line from a read file stream.
 */
bool
hal_get_rfile_string(
	struct hal_rfile *f,
	char *buf,
	size_t size)
{
	char *ptr;
	size_t len, read_size;
	char c;

	assert(f != NULL);
	assert(f->fp != NULL);
	assert(buf != NULL);
	assert(size > 0);

	ptr = buf;
	for (len = 0; len < size - 1; len++) {
		if (!hal_read_rfile(f, &c, 1, &read_size)) {
			*ptr = '\0';
			if (len == 0)
				return false;
			return true;
		}
		if (c == '\n' || c == '\0') {
			*ptr = '\0';
			return true;
		}
		if (c == '\r') {
			if (!hal_read_rfile(f, &c, 1, &read_size)) {
				*ptr = '\0';
				return true;
			}
			if (c == '\n') {
				*ptr = '\0';
				return true;
			}
			ungetc_rfile(f, c);
			*ptr = '\0';
			return true;
		}
		*ptr++ = c;
	}
	*ptr = '\0';

	if (len == 0)
		return false;

	return true;
}

/* Push back a character to a read file stream. */
static void
ungetc_rfile(
	struct hal_rfile *f,
	char c)
{
	assert(f != NULL);
	assert(f->fp != NULL);

	if (f->is_packaged) {
		/* If f points to a package entry. */
		assert(f->pos != 0);
		ungetc(c, f->fp);
		f->pos--;
		rewind_random(&f->next_random, &f->prev_random);
	} else {
		/* If f points to a real file. */
		ungetc(c, f->fp);
	}
}

/*
 * Close a read file stream.
 */
void
hal_close_rfile(
	struct hal_rfile *f)
{
	assert(f != NULL);
	assert(f->fp != NULL);

	fclose(f->fp);
	free(f);
}

/*
 * Rewind a read file stream.
 */
void
hal_rewind_rfile(
	struct hal_rfile *f)
{
	assert(f != NULL);
	assert(f->fp != NULL);

	if (f->is_packaged) {
		/* If f points to a package entry. */
		fseek(f->fp, (long)f->offset, SEEK_SET);
		f->pos = 0;
		set_random_seed(f->index, &f->next_random);
		f->prev_random = 0;
	} else {
		/* If f points to a real file. */
		rewind(f->fp);
		f->pos = 0;
	}
}

/* Set a random seed. */
static void
set_random_seed(
	uint64_t index,
	uint64_t *next_random)
{
	uint64_t i, next, lsb;

	/* The key is shuffled so that decompilers cannot read it directly. */
	key_reversed = ((((key_obfuscated >> 56) & 0xff) << 0) |
			(((key_obfuscated >> 48) & 0xff) << 8) |
			(((key_obfuscated >> 40) & 0xff) << 16) |
			(((key_obfuscated >> 32) & 0xff) << 24) |
			(((key_obfuscated >> 24) & 0xff) << 32) |
			(((key_obfuscated >> 16) & 0xff) << 40) |
			(((key_obfuscated >> 8)  & 0xff) << 48) |
			(((key_obfuscated >> 0)  & 0xff) << 56));
	next = ~(*key_ref);
	for (i = 0; i < index; i++) {
		/* This XOR mask is not a secret. */
		next ^= NEXT_MASK1;
		lsb = next >> 63;
		next = (next << 1) | lsb;
	}

	*next_random = next;
}

/* Get a next random mask. */
static char
get_next_random(
	uint64_t *next_random,
	uint64_t *prev_random)
{
	uint64_t next;
	char ret;

	/* For ungetc(). */
	if (prev_random != NULL)
		*prev_random = *next_random;

	ret = (char)(*next_random);
	next = *next_random;
	next = (((~(*key_ref) & 0xff00) * next + (~(*key_ref) & 0xff)) %
		~(*key_ref)) ^ NEXT_MASK2;
	*next_random = next;

	return ret;
}

/* Go back to the previous random mask. */
static void
rewind_random(
	uint64_t *next_random,
	uint64_t *prev_random)
{
	*next_random = *prev_random;
	*prev_random = 0;
}

/*
 * Write
 */

/*
 * Open a write file stream.
 */
bool
hal_open_wfile(
	const char *file,
	struct hal_wfile **wf)
{
#if !defined(HAL_TARGET_ZEDBSD)
	char *path;
#endif

	/* Allocate wfile struct. */
	*wf = malloc(sizeof(struct hal_wfile));
	if (*wf == NULL) {
		hal_log_out_of_memory();
		return false;
	}

#if defined(HAL_TARGET_ZEDBSD)
	if (!open_wfile_zedbsd(file, *wf)) {
		free(*wf);
		*wf = NULL;
		return false;
	}
#else
	/* Make a real file path. */
	path = make_real_path(file);
	if (path == NULL) {
		hal_log_out_of_memory();
		free(*wf);
		*wf = NULL;
		return false;
	}

	/* Make a directory. */
	make_save_directory();

	/* Open a real file. */
#ifdef HAL_TARGET_WINDOWS
	_fmode = _O_BINARY;
#ifdef _UNICODE
	(*wf)->fp = _wfopen(win32_utf8_to_utf16(path), L"wb");
#else
	(*wf)->fp = fopen(path, "wb");
#endif
#elif defined(HAL_TARGET_PC98) || defined(HAL_TARGET_PCAT)
	(*wf)->fp = fopen(path, "wb");
#else
	(*wf)->fp = fopen(path, "w");
#endif
	if ((*wf)->fp == NULL) {
		/*hal_log_error("OOPS: Failed to open the file \"%s\".", path);*/
		free(path);
		free(*wf);
		*wf = NULL;
		return false;
	}
	free(path);
#endif

	/* Initialize the random seed. */
	set_random_seed(0, &(*wf)->next_random);

	return true;
}

/*
 * Write bytes to a write file stream.
 */
bool
hal_write_wfile(
	struct hal_wfile *wf,
	const void *buf,
	size_t size,
	size_t *ret)
{
	char obf[1024];
	const char *src;
	size_t block_size, out, total, i;

	assert(wf != NULL);
	assert(wf->fp != NULL);

	src = buf;
	total = 0;
	while (size > 0) {
		/* Get the block size. (Max. 1024 bytes) */
		if (size > sizeof(obf))
			block_size = sizeof(obf);
		else
			block_size = size;

		/* Obfuscate the block. */
		for (i = 0; i < block_size; i++)
			obf[i] = *src++ ^ get_next_random(&wf->next_random, NULL);

		/* Write the block to the stream. */
		out = fwrite(obf, 1, block_size, wf->fp);
		if (out != block_size) {
			*ret = total + out;
			return true;
		}
		total += out;
		size -= out;
	}

	*ret = total;
	return true;
}

/*
 * Write bytes to a write file stream.
 */
bool
hal_write_wfile_plain(
	struct hal_wfile *wf,
	const void *buf,
	size_t size,
	size_t *ret)
{
	size_t out;

	assert(wf != NULL);
	assert(wf->fp != NULL);

	/* Write the block to the stream. */
	out = fwrite(buf, 1, size, wf->fp);
	if (out != size) {
		*ret = out;
		return true;
	}

	*ret = out;
	return true;
}

/*
 * Close a write file stream.
 */
void
hal_close_wfile(
	struct hal_wfile *wf)
{
	assert(wf != NULL);
	assert(wf->fp != NULL);

	fflush(wf->fp);
	fclose(wf->fp);
	free(wf);
}

/*
 * Remove a real file.
 */
bool
hal_remove_file(
	const char *file)
{
#if defined(HAL_TARGET_ZEDBSD)
	bool removed;

	removed = remove_file_zedbsd(file);
	return removed;
#else
	char *path;

	/* Make a real path. */
	path = make_real_path(file);
	if (path == NULL) {
		hal_log_out_of_memory();
		return false;
	}

	/* Remove the file from the file system. */
	remove(path);

	/* Free the memory of the path. */
	free(path);

	return true;
#endif
}

#if defined(HAL_TARGET_ZEDBSD)
/*
 * Splits a save or asset path into normalized components and classification flags.
 *
 * Rejects NULL inputs, paths reaching PATH_MAX bytes, and paths with more than
 * SAVE_NAME_MAX_PARTS non-empty components.
 */
bool
split_save_name(
	const char *name,
	struct save_name *out)
{
	size_t len;
	size_t i;
	size_t start;
	size_t part_len;
	char *cursor;

	if (out == NULL)
		return false;

	memset(out, 0, sizeof(*out));
	if (name == NULL) {
		out->is_empty = true;
		out->not_file = true;
		return false;
	}

	/* Record empty and leading-slash names and enforce PATH_MAX. */
	len = strlen(name);
	if (len >= sizeof(out->storage)) {
		out->too_long = true;
		out->not_file = true;
		return false;
	}

	if (len == 0U)
		out->is_empty = true;
	if (name[0] == '/')
		out->is_absolute = true;

	memcpy(out->storage, name, len + 1U);

	/* Split on '/' and drop empty elements and '.'. */
	cursor = out->storage;
	i = 0U;
	while (i <= len) {
		start = i;
		while (i < len && cursor[i] != '/')
			i++;
		cursor[i] = '\0';
		part_len = i - start;
		if (part_len > 0U && !(part_len == 1U && cursor[start] == '.')) {
			if (out->part_count >= SAVE_NAME_MAX_PARTS) {
				out->too_many_parts = true;
				out->not_file = true;
				return false;
			}
			out->parts[out->part_count] = cursor + start;
			out->part_count++;
		}
		i++;
	}

	/* Record whether any component is '..'. */
	for (i = 0U; i < out->part_count; i++) {
		if (strcmp(out->parts[i], "..") == 0) {
			out->has_dotdot = true;
			break;
		}
	}

	/* Strip one leading 'save' component for relative names. */
	if (!out->is_absolute &&
	    out->part_count > 0U &&
	    strcmp(out->parts[0], "save") == 0) {
		out->in_save = true;
		for (i = 1U; i < out->part_count; i++)
			out->parts[i - 1U] = out->parts[i];
		out->part_count--;
	}

	/* Mark empty results or trailing '/' / '/.' as not designating a file. */
	if (out->part_count == 0U)
		out->not_file = true;
	else if (name[len - 1U] == '/')
		out->not_file = true;
	else if (len >= 2U && name[len - 2U] == '/' && name[len - 1U] == '.')
		out->not_file = true;

	/* Succeeded: caller inspects the classification flags. */
	return true;
}

/* Logs why split_save_name() rejected a path. */
static void
log_split_error(
	const char *file,
	const struct save_name *parsed)
{
	if (file == NULL) {
		hal_log_error("Save file path is NULL.");
		return;
	}

	if (parsed->too_long)
		hal_log_error("Save file path exceeds PATH_MAX.");
	else if (parsed->too_many_parts)
		hal_log_error("Save file path exceeds 64 components: %s", file);
	else
		hal_log_error("Invalid save file path: %s", file);
}

/* Opens a write stream confined to the save directory. */
static bool
open_wfile_zedbsd(
	const char *file,
	struct hal_wfile *wf)
{
	struct save_name parsed;
	int fd;

	if (!split_save_name(file, &parsed)) {
		log_split_error(file, &parsed);
		return false;
	}

	if (parsed.is_empty || parsed.is_absolute || parsed.has_dotdot || parsed.not_file) {
		hal_log_error("Refusing save write outside save directory: %s", file);
		return false;
	}

	fd = open_save_write_fd(parsed.parts, parsed.part_count);
	if (fd < 0) {
		hal_log_error("Failed to open save file \"%s\": %s", file, strerror(errno));
		return false;
	}

	wf->fp = fdopen(fd, "w");
	if (wf->fp == NULL) {
		hal_log_error("Failed to wrap save file \"%s\": %s", file, strerror(errno));
		close(fd);
		return false;
	}

	/* Succeeded: wf->fp is ready for encrypted or plain writes. */
	return true;
}

/* Removes a file confined to the save directory. */
static bool
remove_file_zedbsd(
	const char *file)
{
	struct save_name parsed;
	bool removed;

	if (!split_save_name(file, &parsed)) {
		log_split_error(file, &parsed);
		return false;
	}

	if (parsed.is_empty || parsed.is_absolute || parsed.has_dotdot || parsed.not_file) {
		hal_log_error("Refusing save remove outside save directory: %s", file);
		return false;
	}

	removed = remove_save_at(parsed.parts, parsed.part_count);
	if (!removed) {
		hal_log_error("Failed to remove save file \"%s\": %s", file, strerror(errno));
		return false;
	}

	/* Succeeded: the save file was unlinked. */
	return true;
}
#endif
