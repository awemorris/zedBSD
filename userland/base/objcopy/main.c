/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD objcopy userland command.
 *
 * The command copies an ELF file, changing it on the way: it can write the
 * flat image of what a loader would map, remove sections, rename symbols and
 * strip.  The conversion itself is in binary.c and rewrite.c; this file reads
 * the command line, reads the input and writes the output.
 */

#include "userland/base/objcopy/objcopy.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "include/kern/os-name.h"

#define ARCHIVE_MAGIC "!<arch>\n"
#define ELF_MAGIC "\177ELF"

/* The long option that has no short spelling: --redefine-sym. */
#define OPTION_REDEFINE_SYM 256

/* The long option that has no short spelling: --redefine-syms. */
#define OPTION_REDEFINE_SYMS 257

/* The long option that has no short spelling: --no-base-relocations. */
#define OPTION_NO_BASE_RELOCATIONS 258

/* The long option that has no short spelling: --version. */
#define OPTION_VERSION 259

/*
 * The name that diagnostics start with.
 *
 * It is fixed for the life of the process; the command has no way to be
 * invoked under another name.
 */
static const char *program = "objcopy";

/*
 * The long options.  The table is read by getopt_long and never changes.
 */
static const struct option long_options[] = {
	{ "output-target", required_argument, NULL, 'O' },
	{ "only-section", required_argument, NULL, 'j' },
	{ "remove-section", required_argument, NULL, 'R' },
	{ "redefine-sym", required_argument, NULL, OPTION_REDEFINE_SYM },
	{ "redefine-syms", required_argument, NULL, OPTION_REDEFINE_SYMS },
	{ "strip-all", no_argument, NULL, 'S' },
	{ "strip-debug", no_argument, NULL, 'g' },
	{ "no-base-relocations", no_argument, NULL, OPTION_NO_BASE_RELOCATIONS },
	{ "version", no_argument, NULL, OPTION_VERSION },
	{ NULL, 0, NULL, 0 }
};

/*
 * The text of every redefine-syms file, kept alive for the run because the
 * rename lists point into it.
 */
static char **redefine_texts;

/* How many entries of redefine_texts are in use. */
static size_t redefine_text_count;

static int run(int argc, char **argv, struct objcopy_options *options);
static int is_efi_format(const char *format);
static void usage(void);
static void report(const char *path, const char *message);
static int add_name(struct objcopy_names *list, const char *name);
static int add_rename(struct objcopy_renames *renames, const char *old_name, char *new_name);
static int parse_redefine_sym(struct objcopy_renames *renames, char *argument);
static int parse_redefine_syms(struct objcopy_renames *renames, const char *path);
static int parse_redefine_text(struct objcopy_renames *renames, char *text, const char *path);
static int read_whole_file(int fd, const struct stat *status, unsigned char **data, size_t *size);
static int convert(const char *path, const unsigned char *data, size_t size, struct objcopy_options *options, unsigned char **out, size_t *out_size);
static int write_output(const char *input_path, const char *output_path, mode_t mode, int replace, const unsigned char *data, size_t size);
static int replace_file(const char *path, mode_t mode, const unsigned char *data, size_t size);
static int write_all(int fd, const unsigned char *data, size_t size);

/*
 * Runs the objcopy command.
 */
int
main(
	int argc,
	char **argv)
{
	struct objcopy_options options;
	char message[512];
	size_t index;
	int status;

	/* Starts with no work asked for. */
	memset(&options, 0, sizeof(options));
	options.message = message;
	options.message_size = sizeof(message);
	message[0] = '\0';

	/* Does the work. */
	status = run(argc, argv, &options);

	/* Gives back what the options own. */
	free(options.only.names);
	free(options.remove.names);
	free(options.renames.old_names);
	free(options.renames.new_names);
	for (index = 0;
	     index < redefine_text_count;
	     index++)
		free(redefine_texts[index]);
	free(redefine_texts);

	/* Reports whether the work succeeded. */
	return status;
}

/*
 * Reads the command line and does what it asks.
 *
 * Returns the exit status of the command.
 */
static int
run(
	int argc,
	char **argv,
	struct objcopy_options *options)
{
	struct stat file_status;
	unsigned char *data;
	unsigned char *out;
	size_t size;
	size_t out_size;
	const char *input_path;
	const char *output_path;
	int option;
	int efi;
	int fd;
	int status;

	/* Reads the options. */
	option = getopt_long(argc, argv, "O:j:R:Sg", long_options, NULL);
	while (option != -1) {
		switch (option) {
		case 'O':
			/* The output format. */
			options->output_format = optarg;
			break;

		case 'j':
			/* A section to keep. */
			status = add_name(&options->only, optarg);
			if (status != 0)
				return 1;
			break;

		case 'R':
			/* A section to remove. */
			status = add_name(&options->remove, optarg);
			if (status != 0)
				return 1;
			break;

		case OPTION_REDEFINE_SYM:
			/* One rename, OLD=NEW. */
			status = parse_redefine_sym(&options->renames, optarg);
			if (status != 0)
				return 1;
			break;

		case OPTION_REDEFINE_SYMS:
			/* A file of renames. */
			status = parse_redefine_syms(&options->renames, optarg);
			if (status != 0)
				return 1;
			break;

		case 'S':
			/* Strip everything a link does not need. */
			options->strip_all = 1;
			break;

		case 'g':
			/* Strip the debugging sections. */
			options->strip_debug = 1;
			break;

		case OPTION_NO_BASE_RELOCATIONS:
			/* A UEFI application that relocates itself has no base relocation table. */
			options->no_base_relocations = 1;
			break;

		case OPTION_VERSION:
			/* Writes the version line and stops without reading a file. */
			printf("objcopy (" ZEDBSD_OS_NAME ") 1.0\n");
			if (fflush(stdout) != 0 || ferror(stdout) != 0)
				return 1;

			/* Succeeded: wrote the version line. */
			return 0;

		default:
			/* An option the command does not know. */
			usage();
			return 2;
		}

		/* Reads the next option. */
		option = getopt_long(argc, argv, "O:j:R:Sg", long_options, NULL);
	}

	/* Requires an input file and allows an output file. */
	if (argc - optind < 1 || argc - optind > 2) {
		usage();
		return 2;
	}
	input_path = argv[optind];
	output_path = NULL;
	if (argc - optind == 2)
		output_path = argv[optind + 1];

	/* Only the formats of the command are known. */
	efi = 0;
	if (options->output_format != NULL) {
		efi = is_efi_format(options->output_format);
		status = strcmp(options->output_format, "binary");
		if (status != 0 && !efi && strcmp(options->output_format, "elf32-powerpc") != 0) {
			fprintf(stderr, "%s: unsupported output format '%s'\n", program, options->output_format);
			return 1;
		}
	}

	/* A UEFI application is made whole from the segments; sections cannot be picked or renamed. */
	if (efi) {
		if (options->only.count != 0 || options->remove.count != 0 || options->renames.count != 0) {
			fprintf(stderr, "%s: -O efi-app-* cannot be used with -j, -R or --redefine-sym\n", program);
			usage();
			return 2;
		}

		/* An output that is left out would replace the ELF file with a PE file. */
		if (output_path == NULL) {
			fprintf(stderr, "%s: -O efi-app-* needs an output file\n", program);
			usage();
			return 2;
		}
	}

	/* The option of a UEFI application needs the format of one. */
	if (options->no_base_relocations && !efi) {
		fprintf(stderr, "%s: --no-base-relocations needs -O efi-app-*\n", program);
		usage();
		return 2;
	}

	/* Opens the input. */
	fd = open(input_path, O_RDONLY);
	if (fd < 0) {
		report(input_path, strerror(errno));
		return 1;
	}

	/* Looks at what kind of file it is. */
	status = fstat(fd, &file_status);
	if (status != 0) {
		report(input_path, strerror(errno));
		close(fd);
		return 1;
	}

	/* Refuses anything but a regular file. */
	if (!S_ISREG(file_status.st_mode)) {
		report(input_path, "not a regular file");
		close(fd);
		return 1;
	}

	/* Reads the whole file, since it is converted as a whole. */
	status = read_whole_file(fd, &file_status, &data, &size);
	close(fd);
	if (status != 0) {
		report(input_path, strerror(errno));
		return 1;
	}

	/* Converts it. */
	status = convert(input_path, data, size, options, &out, &out_size);
	if (status != 0) {
		free(data);
		return 1;
	}

	/* Writes the result, in place of the input when no output was named. */
	status = write_output(input_path, output_path, file_status.st_mode & 0777, output_path == NULL, out, out_size);
	free(out);
	free(data);
	if (status != 0) {
		if (output_path != NULL)
			report(output_path, strerror(errno));
		else
			report(input_path, strerror(errno));
		return 1;
	}

	/* Succeeded: the file is written. */
	return 0;
}

/* Tells whether a format name is one of the UEFI application formats. */
static int
is_efi_format(
	const char *format)
{
	int different;

	/* The three machines of the command. */
	different = strcmp(format, "efi-app-x86_64");
	if (different == 0)
		return 1;
	different = strcmp(format, "efi-app-aarch64");
	if (different == 0)
		return 1;
	different = strcmp(format, "efi-app-riscv64");
	if (different == 0)
		return 1;

	/* The name is not a UEFI application format. */
	return 0;
}

/* Writes the usage lines. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: %s [-O binary] [-j section] [-R section] [-S] [-g]\n", program);
	fprintf(stderr, "       %*s [--redefine-sym old=new] [--redefine-syms file] input [output]\n", (int)strlen(program), "");
	fprintf(stderr, "       %s -O efi-app-x86_64|efi-app-aarch64|efi-app-riscv64 [--no-base-relocations] input output\n", program);
	fprintf(stderr, "       %s -O elf32-powerpc input [output]\n", program);
}

/* Writes one diagnostic about a file. */
static void
report(
	const char *path,
	const char *message)
{
	/* The file and what went wrong. */
	fprintf(stderr, "%s: %s: %s\n", program, path, message);
}

/* Adds a name to a list of names. */
static int
add_name(
	struct objcopy_names *list,
	const char *name)
{
	const char **grown;

	/* Makes room for one more name. */
	grown = realloc(list->names, (list->count + 1U) * sizeof(*list->names));
	if (grown == NULL) {
		fprintf(stderr, "%s: %s\n", program, strerror(ENOMEM));
		return -1;
	}

	/* Stores the name. */
	list->names = grown;
	list->names[list->count] = name;
	list->count++;

	/* Succeeded: the name is in the list. */
	return 0;
}

/* Adds one rename, refusing an old name that is already renamed. */
static int
add_rename(
	struct objcopy_renames *renames,
	const char *old_name,
	char *new_name)
{
	const char **old_grown;
	const char **new_grown;
	size_t index;
	int different;

	/* A symbol cannot be renamed twice. */
	for (index = 0;
	     index < renames->count;
	     index++) {
		different = strcmp(renames->old_names[index], old_name);
		if (different == 0) {
			fprintf(stderr, "%s: symbol '%s' is redefined twice\n", program, old_name);
			return -1;
		}
	}

	/* Makes room for one more rename in both lists. */
	old_grown = realloc(renames->old_names, (renames->count + 1U) * sizeof(*renames->old_names));
	if (old_grown == NULL) {
		fprintf(stderr, "%s: %s\n", program, strerror(ENOMEM));
		return -1;
	}
	renames->old_names = old_grown;

	new_grown = realloc(renames->new_names, (renames->count + 1U) * sizeof(*renames->new_names));
	if (new_grown == NULL) {
		fprintf(stderr, "%s: %s\n", program, strerror(ENOMEM));
		return -1;
	}
	renames->new_names = new_grown;

	/* Stores the rename. */
	renames->old_names[renames->count] = old_name;
	renames->new_names[renames->count] = new_name;
	renames->count++;

	/* Succeeded: the rename is in the lists. */
	return 0;
}

/* Reads the argument of --redefine-sym, OLD=NEW. */
static int
parse_redefine_sym(
	struct objcopy_renames *renames,
	char *argument)
{
	char *equals;
	int status;

	/* The old and the new name are separated by the first '='. */
	equals = strchr(argument, '=');
	if (equals == NULL || equals == argument || equals[1] == '\0') {
		fprintf(stderr, "%s: bad --redefine-sym argument '%s', expected old=new\n", program, argument);
		return -1;
	}
	*equals = '\0';

	/* Adds the rename. */
	status = add_rename(renames, argument, equals + 1);
	if (status != 0)
		return -1;

	/* Succeeded: the rename is added. */
	return 0;
}

/* Reads a file of renames. */
static int
parse_redefine_syms(
	struct objcopy_renames *renames,
	const char *path)
{
	struct stat file_status;
	unsigned char *data;
	char *text;
	char **grown;
	size_t size;
	int fd;
	int status;

	/* Opens the file. */
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		report(path, strerror(errno));
		return -1;
	}

	/* Looks at what kind of file it is. */
	status = fstat(fd, &file_status);
	if (status != 0 || !S_ISREG(file_status.st_mode)) {
		report(path, "not a regular file");
		close(fd);
		return -1;
	}

	/* Reads it. */
	status = read_whole_file(fd, &file_status, &data, &size);
	close(fd);
	if (status != 0) {
		report(path, strerror(errno));
		return -1;
	}

	/* Makes a text with a terminator, kept for the life of the run. */
	text = malloc(size + 1U);
	if (text == NULL) {
		free(data);
		fprintf(stderr, "%s: %s\n", program, strerror(ENOMEM));
		return -1;
	}
	memcpy(text, data, size);
	text[size] = '\0';
	free(data);

	grown = realloc(redefine_texts, (redefine_text_count + 1U) * sizeof(*redefine_texts));
	if (grown == NULL) {
		free(text);
		fprintf(stderr, "%s: %s\n", program, strerror(ENOMEM));
		return -1;
	}
	redefine_texts = grown;
	redefine_texts[redefine_text_count] = text;
	redefine_text_count++;

	/* Reads the renames from the text. */
	status = parse_redefine_text(renames, text, path);
	if (status != 0)
		return -1;

	/* Succeeded: the renames of the file are added. */
	return 0;
}

/* Reads the lines of a redefine-syms file: OLD NEW, with blank lines and comments skipped. */
static int
parse_redefine_text(
	struct objcopy_renames *renames,
	char *text,
	const char *path)
{
	char *line;
	char *next;
	char *old_name;
	char *new_name;
	char *comment;
	char *end;
	int status;

	/* Takes the lines one at a time. */
	line = text;
	while (*line != '\0') {
		/* Cuts the line off at its newline. */
		next = strchr(line, '\n');
		if (next != NULL) {
			*next = '\0';
			next++;
		} else {
			next = line + strlen(line);
		}

		/* A '#' starts a comment that runs to the end of the line. */
		comment = strchr(line, '#');
		if (comment != NULL)
			*comment = '\0';

		/* The old name is the first word; a blank line has none. */
		old_name = line + strspn(line, " \t\r");
		if (*old_name == '\0') {
			line = next;
			continue;
		}
		end = old_name + strcspn(old_name, " \t\r");
		if (*end == '\0') {
			fprintf(stderr, "%s: %s: line needs an old and a new name\n", program, path);
			return -1;
		}
		*end = '\0';

		/* The new name is the second word. */
		new_name = end + 1 + strspn(end + 1, " \t\r");
		if (*new_name == '\0') {
			fprintf(stderr, "%s: %s: line needs an old and a new name\n", program, path);
			return -1;
		}
		end = new_name + strcspn(new_name, " \t\r");
		*end = '\0';

		/* Adds the rename. */
		status = add_rename(renames, old_name, new_name);
		if (status != 0)
			return -1;

		/* Goes on to the next line. */
		line = next;
	}

	/* Succeeded: every line is read. */
	return 0;
}

/* Reads a regular file into a new buffer. */
static int
read_whole_file(
	int fd,
	const struct stat *status,
	unsigned char **data,
	size_t *size)
{
	unsigned char *buffer;
	size_t length;
	size_t allocation;
	size_t done;
	ssize_t count;

	/* Refuses a file larger than memory can hold. */
	if (status->st_size < 0 || (uintmax_t)status->st_size > SIZE_MAX) {
		errno = EFBIG;
		return -1;
	}

	/* An empty file still gets a one-byte buffer, so the allocation is never empty. */
	length = (size_t)status->st_size;
	allocation = length;
	if (allocation == 0U)
		allocation = 1U;

	/* Allocates a buffer for the contents. */
	buffer = malloc(allocation);
	if (buffer == NULL)
		return -1;

	/* Reads until the whole file is in. */
	done = 0;
	while (done < length) {
		count = read(fd, buffer + done, length - done);

		/* Starts over when a signal interrupted the read. */
		if (count < 0 && errno == EINTR)
			continue;

		/* A failure, or a file that is shorter than it was a moment ago. */
		if (count <= 0) {
			/* End of file before the expected length is an I/O error. */
			if (count == 0)
				errno = EIO;

			/* The partial contents are useless. */
			free(buffer);
			return -1;
		}

		/* Counts the bytes that arrived. */
		done += (size_t)count;
	}

	/* Hands the contents to the caller. */
	*data = buffer;
	*size = done;

	/* Succeeded: the file's bytes are in the buffer. */
	return 0;
}

/* Converts the input: the flat image, or a rewritten ELF file. */
static int
convert(
	const char *path,
	const unsigned char *data,
	size_t size,
	struct objcopy_options *options,
	unsigned char **out,
	size_t *out_size)
{
	struct elf_file file;
	int error;
	int different;

	/* An archive is not converted. */
	if (size >= 8U) {
		different = memcmp(data, ARCHIVE_MAGIC, 8);
		if (different == 0) {
			report(path, "archives are not supported");
			return -1;
		}
	}

	/* Anything else must be an ELF file. */
	different = 1;
	if (size >= 4U)
		different = memcmp(data, ELF_MAGIC, 4);
	if (different != 0) {
		report(path, "file format not recognized");
		return -1;
	}

	/* Reads the headers of the file. */
	error = elf_file_open(data, size, &file);
	if (error != 0) {
		report(path, "not a valid ELF file");
		return -1;
	}

	/* Makes the output. */
	if (options->output_format == NULL)
		error = objcopy_rewrite_elf(&file, options, out, out_size);
	else if (is_efi_format(options->output_format))
		error = objcopy_write_efi(&file, options, out, out_size);
	else if (strcmp(options->output_format, "elf32-powerpc") == 0)
		error = objcopy_write_elf32(&file, options, out, out_size);
	else
		error = objcopy_write_binary(&file, options, out, out_size);
	elf_file_close(&file);
	if (error != 0) {
		/* The reason the conversion gave, or the error number's text. */
		if (options->message[0] != '\0')
			report(path, options->message);
		else
			report(path, strerror(error));
		return -1;
	}

	/* Succeeded: the output is made. */
	return 0;
}

/* Writes the output file, replacing the input through a temporary file when asked. */
static int
write_output(
	const char *input_path,
	const char *output_path,
	mode_t mode,
	int replace,
	const unsigned char *data,
	size_t size)
{
	int fd;
	int result;
	int close_result;

	/* The input is replaced through a temporary file renamed over it. */
	if (replace) {
		result = replace_file(input_path, mode, data, size);
		if (result != 0)
			return -1;

		/* Succeeded: the input has its new contents. */
		return 0;
	}

	/* A named output is written directly. */
	fd = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (fd < 0)
		return -1;

	result = write_all(fd, data, size);
	close_result = close(fd);
	if (result == 0)
		result = close_result;
	if (result != 0)
		return -1;

	/* Succeeded: the output is written. */
	return 0;
}

/* Writes new contents for a file through a temporary file and renames it over. */
static int
replace_file(
	const char *path,
	mode_t mode,
	const unsigned char *data,
	size_t size)
{
	char *temporary;
	size_t length;
	int fd;
	int result;
	int close_result;
	int saved_errno;

	/* Allocates the name of a temporary file beside the original. */
	length = strlen(path);
	if (length > SIZE_MAX - 20U) {
		errno = ENAMETOOLONG;
		return -1;
	}
	temporary = malloc(length + 20U);
	if (temporary == NULL)
		return -1;

	/* Fills in the name, with the placeholder that mkstemp replaces. */
	snprintf(temporary, length + 20U, "%s.objcopy.XXXXXX", path);

	/* Creates the temporary file, which only its owner can open. */
	fd = mkstemp(temporary);
	if (fd < 0) {
		saved_errno = errno;
		free(temporary);
		errno = saved_errno;
		return -1;
	}

	/* Writes the contents. */
	result = write_all(fd, data, size);

	/* Gives the file the permissions of the original. */
	if (result == 0)
		result = fchmod(fd, mode);

	/* Makes sure the contents are on disk before the original is replaced. */
	if (result == 0)
		result = fsync(fd);

	/* Closes the file; a failure here can mean the contents were lost. */
	close_result = close(fd);
	if (result == 0)
		result = close_result;

	/* Replaces the original in one step. */
	if (result == 0)
		result = rename(temporary, path);

	/* Removes the temporary file when it did not take the original's place. */
	saved_errno = errno;
	if (result != 0)
		unlink(temporary);
	free(temporary);
	errno = saved_errno;

	/* Reports whether the file was replaced. */
	if (result != 0)
		return -1;

	/* Succeeded: the file has its new contents. */
	return 0;
}

/* Writes every byte, continuing after a short write. */
static int
write_all(
	int fd,
	const unsigned char *data,
	size_t size)
{
	size_t done;
	ssize_t count;

	/* Writes until everything is out. */
	done = 0;
	while (done < size) {
		count = write(fd, data + done, size - done);

		/* Starts over when a signal interrupted the write. */
		if (count < 0 && errno == EINTR)
			continue;

		/* A failure ends the write. */
		if (count <= 0) {
			/* A write that stores nothing is an I/O error. */
			if (count == 0)
				errno = EIO;
			return -1;
		}

		/* Counts the bytes that were written. */
		done += (size_t)count;
	}

	/* Succeeded: all bytes are written. */
	return 0;
}
