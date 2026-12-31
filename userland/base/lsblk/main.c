/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsblk command: lists the block devices as a tree of whole disks and
 * their partitions, with their sizes, identities and mount points.
 *
 * lsblk [-b] [-d] [-f] [-i] [-J | -P | -r | -l] [-n] [-o LIST] [-O] [-p] [-h] [DEVICE...]
 */

#include <sys/ioctl.h>

#include "userland/base/common/command.h"
#include "userland/base/common/lstable.h"
#include "userland/base/lsblk/collect.h"

#include <errno.h>
#include <getopt.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/* The columns -f chooses. */
#define LSBLK_FS_COLUMNS	"NAME,FSTYPE,LABEL,UUID,FSAVAIL,FSUSE%,MOUNTPOINTS"

/* The prefix of a device's path, which a name may also be given with. */
#define LSBLK_PATH_PREFIX	"/dev/"

/* What the scan of the options reports besides success. */
#define LSBLK_OPTIONS_OK	0
#define LSBLK_OPTIONS_HELP	1
#define LSBLK_OPTIONS_ERROR	2

/*
 * The columns of the table, in the order they are shown; the first seven
 * are the ones shown without -o.
 */
enum lsblk_column {
	LSBLK_COLUMN_NAME = 0,
	LSBLK_COLUMN_MAJMIN,
	LSBLK_COLUMN_RM,
	LSBLK_COLUMN_SIZE,
	LSBLK_COLUMN_RO,
	LSBLK_COLUMN_TYPE,
	LSBLK_COLUMN_MOUNTPOINTS,
	LSBLK_COLUMN_KNAME,
	LSBLK_COLUMN_PATH,
	LSBLK_COLUMN_MOUNTPOINT,
	LSBLK_COLUMN_FSTYPE,
	LSBLK_COLUMN_LABEL,
	LSBLK_COLUMN_UUID,
	LSBLK_COLUMN_PARTUUID,
	LSBLK_COLUMN_PARTLABEL,
	LSBLK_COLUMN_FSSIZE,
	LSBLK_COLUMN_FSAVAIL,
	LSBLK_COLUMN_FSUSED,
	LSBLK_COLUMN_FSUSEP,
	LSBLK_COLUMN_PKNAME,
	LSBLK_COLUMN_TRAN,
	LSBLK_COLUMN_LOGSEC,
	LSBLK_COLUMN_START,
	LSBLK_COLUMN_VENDOR,
	LSBLK_COLUMN_MODEL,
	LSBLK_COLUMN_SERIAL,
	LSBLK_COLUMN_PTTYPE,
	LSBLK_COLUMN_COUNT
};

/*
 * What the options asked for.
 *
 * Filled by the scan of the command line; read when the rows are made.
 */
struct lsblk_options {
	unsigned int format;
	unsigned int flags;
	int format_chosen;
	int list_only;
	int nodeps;
	int paths;
};

/*
 * The columns lstable shows, held for the life of the process.
 *
 * Their names are the ones -o accepts; the descriptions are shown by -h.
 */
static const struct lstable_column lsblk_columns[LSBLK_COLUMN_COUNT] = {
	{ "NAME", "device name", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_TREE },
	{ "MAJ:MIN", "major:minor device number", LSTABLE_COLUMN_DEFAULT },
	{ "RM", "removable device", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "SIZE", "size of the device", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "RO", "read-only device", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "TYPE", "device type (disk, part, loop)", LSTABLE_COLUMN_DEFAULT },
	{ "MOUNTPOINTS", "all mount points, separated by commas", LSTABLE_COLUMN_DEFAULT },
	{ "KNAME", "internal kernel device name", 0 },
	{ "PATH", "path to the device node", 0 },
	{ "MOUNTPOINT", "the first mount point", 0 },
	{ "FSTYPE", "file system type", 0 },
	{ "LABEL", "file system label", 0 },
	{ "UUID", "file system UUID", 0 },
	{ "PARTUUID", "partition UUID", 0 },
	{ "PARTLABEL", "partition label", 0 },
	{ "FSSIZE", "size of the mounted file system", LSTABLE_COLUMN_RIGHT },
	{ "FSAVAIL", "available space of the mounted file system", LSTABLE_COLUMN_RIGHT },
	{ "FSUSED", "used space of the mounted file system", LSTABLE_COLUMN_RIGHT },
	{ "FSUSE%", "percentage of the mounted file system in use", LSTABLE_COLUMN_RIGHT },
	{ "PKNAME", "name of the whole disk of a partition", 0 },
	{ "TRAN", "transport type (nvme, usb, ata, mmc, scsi)", 0 },
	{ "LOG-SEC", "logical sector size in bytes", LSTABLE_COLUMN_RIGHT },
	{ "START", "first sector of a partition on its disk", LSTABLE_COLUMN_RIGHT },
	{ "VENDOR", "vendor of the disk", 0 },
	{ "MODEL", "model of the disk", 0 },
	{ "SERIAL", "serial number of the disk", 0 },
	{ "PTTYPE", "partition table type (gpt, dos, mac, sun)", 0 }
};

/*
 * The options written in full, in the form getopt_long reads them.
 */
static const struct option lsblk_long_options[] = {
	{ "bytes", no_argument, NULL, 'b' },
	{ "nodeps", no_argument, NULL, 'd' },
	{ "fs", no_argument, NULL, 'f' },
	{ "ascii", no_argument, NULL, 'i' },
	{ "json", no_argument, NULL, 'J' },
	{ "pairs", no_argument, NULL, 'P' },
	{ "raw", no_argument, NULL, 'r' },
	{ "list", no_argument, NULL, 'l' },
	{ "noheadings", no_argument, NULL, 'n' },
	{ "output", required_argument, NULL, 'o' },
	{ "output-all", no_argument, NULL, 'O' },
	{ "paths", no_argument, NULL, 'p' },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

static void lsblk_usage(FILE *out);
static int lsblk_scan_options(int argc, char **argv, struct lstable *table, struct lsblk_options *options);
static int lsblk_choose_format(struct lsblk_options *options, unsigned int format, int list_only);
static unsigned int lsblk_wanted_steps(const struct lstable *table);
static const char *lsblk_type_name(unsigned int type);
static uint64_t lsblk_device_size(const struct lsblk_device *device);
static void lsblk_set_path(char *buffer, size_t size, const char *name, int paths);
static int lsblk_identity_text(const struct lsblk_device *device, unsigned int bit, const char *text, struct lstable_row *row, size_t column);
static int lsblk_hardware_text(const struct lsblk_device *device, const char *text, struct lstable_row *row, size_t column);
static int lsblk_percent(const struct lsblk_device *device, char *buffer, size_t size);
static int lsblk_fill_row(struct lstable_row *row, const struct lsblk_device *device, const struct lsblk_options *options);
static int lsblk_needs_root(const struct lstable *table, const struct lsblk_list *list);
static int lsblk_select_devices(const struct lsblk_list *list, char **operands, int operand_count, int nodeps, unsigned char *shown);
static int lsblk_add_rows(struct lstable *table, const struct lsblk_list *list, const size_t *order, const unsigned int *depth, const unsigned char *shown, const struct lsblk_options *options);

/*
 * Lists the block devices as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	struct lstable *table;
	struct lsblk_list list;
	struct lsblk_options options;
	unsigned char *shown;
	size_t *order;
	unsigned int *depth;
	int scan;
	int status;
	int error;

	/* Takes the locale from the environment, for the codeset of the tree. */
	setlocale(LC_ALL, "");

	/* Creates the table of columns. */
	table = lstable_create(lsblk_columns, LSBLK_COLUMN_COUNT, "blockdevices");
	if (table == NULL) {
		fprintf(stderr, "lsblk: out of memory\n");
		return EXIT_FAILURE;
	}

	/* Reads the options, which choose columns as they come. */
	scan = lsblk_scan_options(argc, argv, table, &options);
	if (scan == LSBLK_OPTIONS_HELP) {
		lsblk_usage(stdout);
		fprintf(stdout, "\nColumns:\n");
		lstable_list_columns(table, stdout);
		lstable_destroy(table);

		/* Writes out standard output, reporting a write failure. */
		status = command_finish_output(EXIT_SUCCESS);
		if (status != EXIT_SUCCESS)
			return EXIT_FAILURE;

		/* Succeeded: the help text was written. */
		return EXIT_SUCCESS;
	}
	if (scan != LSBLK_OPTIONS_OK) {
		lsblk_usage(stderr);
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Draws the tree in ASCII when -i asked or the locale cannot show boxes. */
	if (lstable_utf8_locale() == 0)
		options.flags |= LSTABLE_ASCII;

	/* Sets the form of the output. */
	error = lstable_set_format(table, options.format, options.flags);
	if (error != 0) {
		fprintf(stderr, "lsblk: cannot set the output form\n");
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Collects what the system tells, asking only for what a column shows. */
	memset(&list, 0, sizeof(list));
	error = lsblk_collect(&list, lsblk_wanted_steps(table));
	if (error != 0) {
		fprintf(stderr, "lsblk: %s: %s\n", LSBLK_PATH_PREFIX, strerror(error));
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Allocates the order, the depths and the choice of devices. */
	order = NULL;
	depth = NULL;
	shown = NULL;
	if (list.count != 0) {
		order = malloc(list.count * sizeof(*order));
		depth = malloc(list.count * sizeof(*depth));
		shown = calloc(list.count, 1);
		if (order == NULL || depth == NULL || shown == NULL) {
			fprintf(stderr, "lsblk: out of memory\n");
			free(order);
			free(depth);
			free(shown);
			lsblk_list_free(&list);
			lstable_destroy(table);
			return EXIT_FAILURE;
		}
	}

	/* Puts the records in the order they are shown. */
	error = lsblk_order(&list, order, depth);
	if (error != 0) {
		fprintf(stderr, "lsblk: %s\n", strerror(error));
		free(order);
		free(depth);
		free(shown);
		lsblk_list_free(&list);
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Chooses the devices the operands name, or all of them; a missing one fails the command. */
	status = EXIT_SUCCESS;
	error = lsblk_select_devices(&list, argv + optind, argc - optind, options.nodeps, shown);
	if (error != 0)
		status = EXIT_FAILURE;

	/* Adds a row for each chosen device. */
	error = lsblk_add_rows(table, &list, order, depth, shown, &options);
	if (error != 0) {
		fprintf(stderr, "lsblk: %s\n", strerror(error));
		free(order);
		free(depth);
		free(shown);
		lsblk_list_free(&list);
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Prints the table. */
	error = lstable_print(table, stdout);
	if (error != 0) {
		fprintf(stderr, "lsblk: write error\n");
		status = EXIT_FAILURE;
	}

	/* Says which columns an ordinary user's table lacks. */
	if (lsblk_needs_root(table, &list) != 0)
		fprintf(stderr, "lsblk: some columns need root; they are left empty\n");

	/* Frees everything. */
	free(order);
	free(depth);
	free(shown);
	lsblk_list_free(&list);
	lstable_destroy(table);

	/* Writes out standard output, reporting a write failure. */
	status = command_finish_output(status);
	if (status != EXIT_SUCCESS)
		return EXIT_FAILURE;

	/* Succeeded: every chosen device was found and written. */
	return EXIT_SUCCESS;
}

/*
 * Writes the usage of the command.
 */
static void
lsblk_usage(
	FILE *out)
{
	/* The form of the command and what each option does. */
	fprintf(out, "usage: lsblk [-b] [-d] [-f] [-i] [-J | -P | -r | -l] [-n] [-o LIST] [-O] [-p] [-h] [DEVICE...]\n");
	fprintf(out, "  -b, --bytes        sizes in bytes\n");
	fprintf(out, "  -d, --nodeps       do not list partitions\n");
	fprintf(out, "  -f, --fs           file system columns\n");
	fprintf(out, "  -i, --ascii        draw the tree in ASCII\n");
	fprintf(out, "  -J, --json         JSON output\n");
	fprintf(out, "  -P, --pairs        KEY=\"value\" output\n");
	fprintf(out, "  -r, --raw          raw output\n");
	fprintf(out, "  -l, --list         list without a tree\n");
	fprintf(out, "  -n, --noheadings   no headings\n");
	fprintf(out, "  -o, --output LIST  columns to show (+LIST adds to the default)\n");
	fprintf(out, "  -O, --output-all   all columns\n");
	fprintf(out, "  -p, --paths        show /dev/ in NAME and PKNAME\n");
	fprintf(out, "  -h, --help         this help\n");
}

/*
 * Reads the options of the command line and chooses the columns they name.
 */
static int
lsblk_scan_options(
	int argc,
	char **argv,
	struct lstable *table,
	struct lsblk_options *options)
{
	char unknown[LSTABLE_NAME_MAX];
	int choice;
	int error;
	int result;

	/* Starts with the aligned form and no flag. */
	memset(options, 0, sizeof(*options));
	options->format = LSTABLE_FORMAT_ALIGNED;

	/* Reads each option. */
	result = LSBLK_OPTIONS_OK;
	for (;;) {
		choice = getopt_long(argc, argv, "bdfiJPrlno:Oph", lsblk_long_options, NULL);
		if (choice == -1)
			break;

		/* Sets what each option asks. */
		switch (choice) {
		case 'b':
			options->flags |= LSTABLE_BYTES;
			break;
		case 'd':
			options->nodeps = 1;
			break;
		case 'f':
			error = lstable_select(table, LSBLK_FS_COLUMNS, NULL, 0);
			if (error != 0)
				result = LSBLK_OPTIONS_ERROR;
			break;
		case 'i':
			options->flags |= LSTABLE_ASCII;
			break;
		case 'J':
			error = lsblk_choose_format(options, LSTABLE_FORMAT_JSON, 0);
			if (error != 0)
				result = LSBLK_OPTIONS_ERROR;
			break;
		case 'P':
			error = lsblk_choose_format(options, LSTABLE_FORMAT_PAIRS, 0);
			if (error != 0)
				result = LSBLK_OPTIONS_ERROR;
			break;
		case 'r':
			error = lsblk_choose_format(options, LSTABLE_FORMAT_RAW, 0);
			if (error != 0)
				result = LSBLK_OPTIONS_ERROR;
			break;
		case 'l':
			error = lsblk_choose_format(options, LSTABLE_FORMAT_ALIGNED, 1);
			if (error != 0)
				result = LSBLK_OPTIONS_ERROR;
			break;
		case 'n':
			options->flags |= LSTABLE_NO_HEADINGS;
			break;
		case 'o':
			error = lstable_select(table, optarg, unknown, sizeof(unknown));
			if (error != 0) {
				if (unknown[0] != '\0')
					fprintf(stderr, "lsblk: unknown column: %s\n", unknown);
				else
					fprintf(stderr, "lsblk: invalid column list: %s\n", optarg);
				result = LSBLK_OPTIONS_ERROR;
			}
			break;
		case 'O':
			error = lstable_select_all(table);
			if (error != 0)
				result = LSBLK_OPTIONS_ERROR;
			break;
		case 'p':
			options->paths = 1;
			break;
		case 'h':
			return LSBLK_OPTIONS_HELP;
		default:
			result = LSBLK_OPTIONS_ERROR;
			break;
		}
	}

	/* Reports whether the options were all accepted. */
	return result;
}

/*
 * Records the form of output an option asks, refusing a second one.
 */
static int
lsblk_choose_format(
	struct lsblk_options *options,
	unsigned int format,
	int list_only)
{
	/* Only one of -J, -P, -r and -l may be given. */
	if (options->format_chosen != 0) {
		fprintf(stderr, "lsblk: options -J, -P, -r and -l exclude each other\n");
		return EINVAL;
	}

	/* Takes the form. */
	options->format_chosen = 1;
	options->format = format;
	options->list_only = list_only;

	/* Succeeded: the form is chosen. */
	return 0;
}

/*
 * Tells which steps of the collection the chosen columns need.
 */
static unsigned int
lsblk_wanted_steps(
	const struct lstable *table)
{
	unsigned int wanted;

	/* The identity is asked of the node only when a column shows it. */
	wanted = 0;
	if (lstable_column_shown(table, LSBLK_COLUMN_FSTYPE) != 0)
		wanted |= LSBLK_WANT_IDENTITY;
	if (lstable_column_shown(table, LSBLK_COLUMN_LABEL) != 0)
		wanted |= LSBLK_WANT_IDENTITY;
	if (lstable_column_shown(table, LSBLK_COLUMN_UUID) != 0)
		wanted |= LSBLK_WANT_IDENTITY;
	if (lstable_column_shown(table, LSBLK_COLUMN_PARTUUID) != 0)
		wanted |= LSBLK_WANT_IDENTITY;
	if (lstable_column_shown(table, LSBLK_COLUMN_PARTLABEL) != 0)
		wanted |= LSBLK_WANT_IDENTITY;

	/* The names of the hardware need the block table even when every node answered. */
	if (lstable_column_shown(table, LSBLK_COLUMN_VENDOR) != 0)
		wanted |= LSBLK_WANT_HARDWARE;
	if (lstable_column_shown(table, LSBLK_COLUMN_MODEL) != 0)
		wanted |= LSBLK_WANT_HARDWARE;
	if (lstable_column_shown(table, LSBLK_COLUMN_SERIAL) != 0)
		wanted |= LSBLK_WANT_HARDWARE;
	if (lstable_column_shown(table, LSBLK_COLUMN_PTTYPE) != 0)
		wanted |= LSBLK_WANT_HARDWARE;

	/* The usage of the file systems is read only when a column shows it. */
	if (lstable_column_shown(table, LSBLK_COLUMN_FSSIZE) != 0)
		wanted |= LSBLK_WANT_FS_USAGE;
	if (lstable_column_shown(table, LSBLK_COLUMN_FSAVAIL) != 0)
		wanted |= LSBLK_WANT_FS_USAGE;
	if (lstable_column_shown(table, LSBLK_COLUMN_FSUSED) != 0)
		wanted |= LSBLK_WANT_FS_USAGE;
	if (lstable_column_shown(table, LSBLK_COLUMN_FSUSEP) != 0)
		wanted |= LSBLK_WANT_FS_USAGE;

	/* Succeeded: the steps wanted. */
	return wanted;
}

/*
 * Gives the name TYPE shows, or NULL for a type that is not known.
 */
static const char *
lsblk_type_name(
	unsigned int type)
{
	/* Names the types the kernel tells. */
	switch (type) {
	case LSBLK_TYPE_DISK:
		return "disk";
	case LSBLK_TYPE_PART:
		return "part";
	case LSBLK_TYPE_LOOP:
		return "loop";
	default:
		break;
	}

	/* A type not known is not shown. */
	return NULL;
}

/*
 * Gives the size of a device in bytes; a product past 64 bits is the largest 64-bit number.
 */
static uint64_t
lsblk_device_size(
	const struct lsblk_device *device)
{
	/* Compares against the quotient so that no overflow happens. */
	if (device->sector_size != 0 && device->sector_count > UINT64_MAX / device->sector_size)
		return UINT64_MAX;

	/* Succeeded: the size. */
	return device->sector_count * device->sector_size;
}

/*
 * Writes a name, or its path when asked, into a buffer.
 */
static void
lsblk_set_path(
	char *buffer,
	size_t size,
	const char *name,
	int paths)
{
	/* Prefixes the name with /dev/ for a path. */
	if (paths != 0)
		snprintf(buffer, size, "%s%s", LSBLK_PATH_PREFIX, name);
	else
		snprintf(buffer, size, "%s", name);
}

/*
 * Sets a text cell to a part of the identity, when the kernel gave that part.
 */
static int
lsblk_identity_text(
	const struct lsblk_device *device,
	unsigned int bit,
	const char *text,
	struct lstable_row *row,
	size_t column)
{
	int error;

	/* Leaves the cell unset without an identity, or without that part. */
	if ((device->known & LSBLK_KNOWN_IDENTITY) == 0)
		return 0;
	if ((device->identity.flags & bit) == 0)
		return 0;

	/* Sets the text. */
	error = lstable_set_text(row, column, text);
	if (error != 0)
		return error;

	/* Succeeded: the cell is set. */
	return 0;
}

/*
 * Sets a text cell to a name of the hardware, when the kernel gave one.
 */
static int
lsblk_hardware_text(
	const struct lsblk_device *device,
	const char *text,
	struct lstable_row *row,
	size_t column)
{
	int error;

	/* Leaves the cell unset without a name. */
	if ((device->known & LSBLK_KNOWN_HARDWARE) == 0 || text[0] == '\0')
		return 0;

	/* Sets the text. */
	error = lstable_set_text(row, column, text);
	if (error != 0)
		return error;

	/* Succeeded: the cell is set. */
	return 0;
}

/*
 * Writes the percentage of the file system in use; gives 0 when it cannot be told.
 */
static int
lsblk_percent(
	const struct lsblk_device *device,
	char *buffer,
	size_t size)
{
	uint64_t used;
	uint64_t total;
	uint64_t percent;

	/* The size of a file system must be known and not empty. */
	if ((device->known & LSBLK_KNOWN_FS_USAGE) == 0)
		return 0;
	if (device->fs_size == 0)
		return 0;

	/* Shifts both numbers down so that the product with 100 fits. */
	used = device->fs_used;
	total = device->fs_size;
	while (used >= ((uint64_t)1 << 56) || total >= ((uint64_t)1 << 56)) {
		used >>= 8;
		total >>= 8;
	}

	/* The percentage, rounded to the nearest. */
	percent = (used * 100U + total / 2U) / total;
	snprintf(buffer, size, "%llu%%", (unsigned long long)percent);

	/* Succeeded: the text is written. */
	return 1;
}

/*
 * Sets every cell of a row from a record.
 */
static int
lsblk_fill_row(
	struct lstable_row *row,
	const struct lsblk_device *device,
	const struct lsblk_options *options)
{
	char text[LSBLK_PATH_MAX * LSBLK_MOUNTPOINT_MAX + 16U];
	const char *type;
	size_t length;
	unsigned int i;
	int percent;
	int error;

	/* The names and the path. */
	lsblk_set_path(text, sizeof(text), device->name, options->paths);
	error = lstable_set_text(row, LSBLK_COLUMN_NAME, text);
	if (error != 0)
		return error;

	error = lstable_set_text(row, LSBLK_COLUMN_KNAME, device->name);
	if (error != 0)
		return error;

	lsblk_set_path(text, sizeof(text), device->name, 1);
	error = lstable_set_text(row, LSBLK_COLUMN_PATH, text);
	if (error != 0)
		return error;

	/* The device number, always known from the node. */
	snprintf(text, sizeof(text), "%u:%u", (unsigned int)major(device->rdev), (unsigned int)minor(device->rdev));
	error = lstable_set_text(row, LSBLK_COLUMN_MAJMIN, text);
	if (error != 0)
		return error;

	/* RM and RO, known from the kernel's answer or from hw.diskstats. */
	if ((device->known & (LSBLK_KNOWN_GEOMETRY | LSBLK_KNOWN_FLAGS)) != 0) {
		error = lstable_set_bool(row, LSBLK_COLUMN_RM, device->removable);
		if (error != 0)
			return error;

		error = lstable_set_bool(row, LSBLK_COLUMN_RO, device->read_only);
		if (error != 0)
			return error;
	}

	/* What only the kernel's answer tells: size, sector size, start. */
	if ((device->known & LSBLK_KNOWN_GEOMETRY) != 0) {
		error = lstable_set_size(row, LSBLK_COLUMN_SIZE, lsblk_device_size(device));
		if (error != 0)
			return error;

		error = lstable_set_number(row, LSBLK_COLUMN_LOGSEC, device->sector_size);
		if (error != 0)
			return error;

		if (device->type == LSBLK_TYPE_PART) {
			error = lstable_set_number(row, LSBLK_COLUMN_START, device->start);
			if (error != 0)
				return error;
		}
	}

	/* The type, when known. */
	type = lsblk_type_name(device->type);
	if (type != NULL) {
		error = lstable_set_text(row, LSBLK_COLUMN_TYPE, type);
		if (error != 0)
			return error;
	}

	/* The mount points: the first, and all of them separated by commas. */
	if ((device->known & LSBLK_KNOWN_MOUNTS) != 0 && device->mountpoint_count != 0) {
		error = lstable_set_text(row, LSBLK_COLUMN_MOUNTPOINT, device->mountpoints[0]);
		if (error != 0)
			return error;

		text[0] = '\0';
		length = 0;
		for (i = 0; i < device->mountpoint_count; i++) {
			if (i != 0) {
				text[length] = ',';
				length++;
			}
			length += (size_t)snprintf(text + length, sizeof(text) - length, "%s", device->mountpoints[i]);
		}

		error = lstable_set_text(row, LSBLK_COLUMN_MOUNTPOINTS, text);
		if (error != 0)
			return error;
	}

	/* The identity of the contents and of the partition. */
	error = lsblk_identity_text(device, KERN_BLKID_TYPE, device->identity.type, row, LSBLK_COLUMN_FSTYPE);
	if (error != 0)
		return error;

	error = lsblk_identity_text(device, KERN_BLKID_LABEL, device->identity.label, row, LSBLK_COLUMN_LABEL);
	if (error != 0)
		return error;

	error = lsblk_identity_text(device, KERN_BLKID_UUID, device->identity.uuid, row, LSBLK_COLUMN_UUID);
	if (error != 0)
		return error;

	error = lsblk_identity_text(device, KERN_BLKID_PARTUUID, device->identity.partuuid, row, LSBLK_COLUMN_PARTUUID);
	if (error != 0)
		return error;

	error = lsblk_identity_text(device, KERN_BLKID_PARTLABEL, device->identity.partlabel, row, LSBLK_COLUMN_PARTLABEL);
	if (error != 0)
		return error;

	/* The usage of the file system. */
	if ((device->known & LSBLK_KNOWN_FS_USAGE) != 0) {
		error = lstable_set_size(row, LSBLK_COLUMN_FSSIZE, device->fs_size);
		if (error != 0)
			return error;

		error = lstable_set_size(row, LSBLK_COLUMN_FSAVAIL, device->fs_avail);
		if (error != 0)
			return error;

		error = lstable_set_size(row, LSBLK_COLUMN_FSUSED, device->fs_used);
		if (error != 0)
			return error;

		percent = lsblk_percent(device, text, sizeof(text));
		if (percent != 0) {
			error = lstable_set_text(row, LSBLK_COLUMN_FSUSEP, text);
			if (error != 0)
				return error;
		}
	}

	/* The whole disk of a partition. */
	if (device->parent != LSBLK_NO_PARENT) {
		lsblk_set_path(text, sizeof(text), device->parent_name, options->paths);
		error = lstable_set_text(row, LSBLK_COLUMN_PKNAME, text);
		if (error != 0)
			return error;
	}

	/* The transport, when hw.diskstats named one. */
	if ((device->known & LSBLK_KNOWN_TRANSPORT) != 0 && device->transport[0] != '\0') {
		error = lstable_set_text(row, LSBLK_COLUMN_TRAN, device->transport);
		if (error != 0)
			return error;
	}

	/* The names of the hardware and the kind of partition table. */
	error = lsblk_hardware_text(device, device->vendor, row, LSBLK_COLUMN_VENDOR);
	if (error != 0)
		return error;

	error = lsblk_hardware_text(device, device->model, row, LSBLK_COLUMN_MODEL);
	if (error != 0)
		return error;

	error = lsblk_hardware_text(device, device->serial, row, LSBLK_COLUMN_SERIAL);
	if (error != 0)
		return error;

	error = lsblk_hardware_text(device, device->table, row, LSBLK_COLUMN_PTTYPE);
	if (error != 0)
		return error;

	/* Succeeded: the row holds what is known. */
	return 0;
}

/*
 * Tells whether an ordinary user's table lacks a column that root would see filled.
 */
static int
lsblk_needs_root(
	const struct lstable *table,
	const struct lsblk_list *list)
{
	size_t i;
	int refused;
	int lacking;

	/* Root is never refused. */
	if (geteuid() == 0)
		return 0;

	/* Looks for a node the kernel would not answer. */
	refused = 0;
	for (i = 0; i < list->count; i++) {
		if (list->devices[i].refused != 0)
			refused = 1;
	}
	if (refused == 0)
		return 0;

	/* Looks for a chosen column that the answer would fill. */
	lacking = 0;
	if (lstable_column_shown(table, LSBLK_COLUMN_SIZE) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_TYPE) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_FSTYPE) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_LABEL) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_UUID) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_PARTUUID) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_PARTLABEL) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_LOGSEC) != 0)
		lacking = 1;
	if (lstable_column_shown(table, LSBLK_COLUMN_START) != 0)
		lacking = 1;

	/* Reports whether the notice is due. */
	return lacking;
}

/*
 * Marks the devices to show; gives 1 when an operand names no device.
 */
static int
lsblk_select_devices(
	const struct lsblk_list *list,
	char **operands,
	int operand_count,
	int nodeps,
	unsigned char *shown)
{
	const char *name;
	size_t prefix_length;
	size_t i;
	size_t j;
	int k;
	int missing;
	int found;

	/* Without operands every device is shown, or the whole disks with -d. */
	if (operand_count <= 0) {
		for (i = 0; i < list->count; i++) {
			if (nodeps != 0 && list->devices[i].parent < list->count)
				continue;
			shown[i] = 1;
		}
		return 0;
	}

	/* With operands, each named device and, unless -d, its children. */
	missing = 0;
	prefix_length = strlen(LSBLK_PATH_PREFIX);
	for (k = 0; k < operand_count; k++) {
		name = operands[k];
		if (strncmp(name, LSBLK_PATH_PREFIX, prefix_length) == 0)
			name += prefix_length;

		/* Marks the device and its children. */
		found = 0;
		for (i = 0; i < list->count; i++) {
			if (strcmp(list->devices[i].name, name) != 0)
				continue;

			found = 1;
			shown[i] = 1;
			if (nodeps != 0)
				continue;
			for (j = 0; j < list->count; j++) {
				if (list->devices[j].parent == i)
					shown[j] = 1;
			}
		}

		/* Names an operand that is no device. */
		if (found == 0) {
			fprintf(stderr, "lsblk: %s: not a block device\n", operands[k]);
			missing = 1;
		}
	}

	/* Reports whether an operand was not found. */
	return missing;
}

/*
 * Adds the rows of the chosen devices in the order they are shown.
 */
static int
lsblk_add_rows(
	struct lstable *table,
	const struct lsblk_list *list,
	const size_t *order,
	const unsigned int *depth,
	const unsigned char *shown,
	const struct lsblk_options *options)
{
	struct lstable_row *row;
	struct lstable_row *top;
	size_t top_index;
	size_t i;
	size_t index;
	int error;
	int under_top;

	/* Adds a row for each chosen record, a child under the top row before it. */
	top = NULL;
	top_index = LSBLK_NO_PARENT;
	for (i = 0; i < list->count; i++) {
		index = order[i];
		if (shown[index] == 0)
			continue;

		/* A child goes under its parent when the parent was the last top row. */
		under_top = 0;
		if (options->list_only == 0 && depth[i] == 1 && top != NULL && list->devices[index].parent == top_index)
			under_top = 1;

		if (under_top != 0) {
			row = lstable_add_row(table, top);
		} else {
			row = lstable_add_row(table, NULL);
			top = row;
			top_index = index;
		}
		if (row == NULL)
			return ENOMEM;

		/* Sets the cells of the row. */
		error = lsblk_fill_row(row, &list->devices[index], options);
		if (error != 0)
			return error;
	}

	/* Succeeded: every chosen record has a row. */
	return 0;
}
