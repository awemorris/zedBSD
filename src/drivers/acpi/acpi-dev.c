/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * /dev/acpi: the ACPI namespace and evaluations as text for user programs
 * (the diagnostic interface proposed in the WS049 design, section 7).
 *
 * Reading an open file gives the namespace, one line per node.  Writing a
 * path (such as "\\_SB.PCI0._CRS") evaluates it, and the reads that follow
 * give "PATH = VALUE".  The lines are the ones the host tests print, so a
 * namespace read in a guest compares with the host's line for line.
 * Writing "table NAME" instead, with the four characters of a table's
 * signature, makes the reads give the bytes of that firmware table, and
 * "table NAME N" those of the Nth table of the signature.
 */

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

#include <drivers/acpi/acpi.h>

#include "drivers/kapi/cdev.h"
#include "drivers/kapi/file.h"
#include "drivers/kapi/kmem.h"
#include "drivers/kapi/lock.h"

#include "acpi-tables.h"
#include "acpi-text.h"
#include "aml-internal.h"

/*
 * The device number of /dev/acpi.
 */
#define ACPI_DEVICE_NUMBER	0x000b0000U

/*
 * The longest path a write may name.
 */
#define PATH_LENGTH_MAX		512U

/*
 * What a write that asks for a firmware table starts with, and the length
 * of that start and of a table's signature.  A path never starts so.
 */
#define TABLE_COMMAND		"table "
#define TABLE_COMMAND_LENGTH	6U
#define SIGNATURE_LENGTH	4U

/*
 * The largest number of a table, past the most tables a root table lists.
 */
#define TABLE_NUMBER_MAX	999U

/*
 * What one open of /dev/acpi reads: the text, how far it has been read,
 * and whether it was made yet.  The lock keeps two reads of the same file
 * from making it twice.
 */
struct acpi_open {
	struct mutex lock;
	struct drv_acpi_text text;
	size_t position;
	bool made;
};

static int acpi_open(struct file *file);
static int acpi_close(struct file *file);
static ssize_t acpi_read(struct file *file, void *buffer, size_t size);
static ssize_t acpi_write(struct file *file, const void *buffer, size_t size);
static int write_table(struct acpi_open *state, const char *name);
static bool signature_valid(const char *name);
static unsigned table_number(const char *text);

/*
 * The operations of /dev/acpi.
 */
static const struct cdev_ops acpi_ops = {
	.open = acpi_open,
	.close = acpi_close,
	.read = acpi_read,
	.write = acpi_write,
};

/*
 * Publishes /dev/acpi.
 */
int
drv_acpi_device_register(void)
{
	int error;

	/* Registers the character device. */
	error = cdev_register("acpi", (dev_t)ACPI_DEVICE_NUMBER, &acpi_ops, NULL);
	if (error != 0)
		return error;

	/* Succeeded: user programs can open /dev/acpi. */
	return 0;
}

/* Starts an open with no text made yet. */
static int
acpi_open(
	struct file *file)
{
	struct acpi_open *state;
	int error;

	/* Allocates the open's state. */
	state = kern_malloc(sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Starts the state with nothing read and no text made. */
	kern_memset(state, 0, sizeof(*state));

	/* Prepares the lock that keeps two reads from making the text twice. */
	error = mutex_init(&state->lock, LOCK_RANK_DEVICE, "acpi device");
	if (error != 0) {
		kern_free(state);
		return error;
	}

	/* Starts with no text. */
	drv_acpi_text_init(&state->text);

	/* Succeeded: the file holds the state until it closes. */
	cdev_file_set_private(file, state);
	return 0;
}

/* Frees an open's text and state. */
static int
acpi_close(
	struct file *file)
{
	struct acpi_open *state;

	/* Frees the text and the state. */
	state = cdev_file_private(file);
	if (state != NULL) {
		drv_acpi_text_release(&state->text);
		kern_free(state);
	}

	/* Succeeded: the file holds nothing any more. */
	cdev_file_set_private(file, NULL);
	return 0;
}

/* Reads the open's text, making the namespace's first when nothing was written. */
static ssize_t
acpi_read(
	struct file *file,
	void *buffer,
	size_t size)
{
	struct acpi_open *state;
	size_t count;
	int error;

	/* Makes the namespace's text on the first read, and copies what is left of the text. */
	state = cdev_file_private(file);
	mutex_lock(&state->lock);

	if (!state->made) {
		error = drv_acpi_text_namespace(&state->text);
		if (error != 0) {
			/* Drops the part made, so that the next read starts the text afresh. */
			drv_acpi_text_release(&state->text);
			drv_acpi_text_init(&state->text);
			mutex_unlock(&state->lock);
			return -error;
		}

		/*
		 * made tells later reads that the text is there; they go on
		 * from position, which starts at the text's start.
		 */
		state->made = true;
		state->position = 0;
	}

	/* Takes what is left of the text, up to the caller's buffer. */
	count = state->text.length - state->position;
	if (count > size)
		count = size;

	/* Copies it and moves past it. */
	if (count != 0)
		kern_memcpy(buffer, state->text.data + state->position, count);
	state->position += count;

	mutex_unlock(&state->lock);

	/* Succeeded: zero bytes at the end of the text. */
	return (ssize_t)count;
}

/* Evaluates the path written, or takes the table it names; the reads that follow give the result. */
static ssize_t
acpi_write(
	struct file *file,
	const void *buffer,
	size_t size)
{
	struct acpi_open *state;
	char path[PATH_LENGTH_MAX];
	size_t length;
	int compared;
	int error;

	/* Refuses a path too long to be one. */
	if (size == 0 || size >= sizeof(path))
		return -EINVAL;

	/* Copies the path. */
	kern_memcpy(path, buffer, size);

	/* Drops the line end and trailing blanks, and terminates the path. */
	length = size;
	while (length != 0 &&
	       (path[length - 1U] == '\n' ||
		path[length - 1U] == ' '))
		length--;
	path[length] = '\0';

	/* A write that starts with the table command asks for a table, not an evaluation. */
	state = cdev_file_private(file);
	compared = 1;
	if (size >= TABLE_COMMAND_LENGTH)
		compared = kern_memcmp(buffer, TABLE_COMMAND, TABLE_COMMAND_LENGTH);
	if (compared == 0) {
		/* The name and the number are what follows the command, without the line end and with no terminator among them. */
		if (length < TABLE_COMMAND_LENGTH + SIGNATURE_LENGTH || kern_strlen(path) != length)
			return -EINVAL;

		error = write_table(state, path + TABLE_COMMAND_LENGTH);
		if (error != 0)
			return -error;

		/* Succeeded: the whole write was taken. */
		return (ssize_t)size;
	}

	/*
	 * Replaces the open's text with the evaluation; made tells later reads
	 * that the text is there, and they start at its start.  A failed
	 * evaluation is itself the text the reads give.
	 */
	mutex_lock(&state->lock);

	drv_acpi_text_release(&state->text);
	drv_acpi_text_init(&state->text);
	(void)drv_acpi_text_evaluate(&state->text, NULL, path, path);
	state->made = true;
	state->position = 0;

	mutex_unlock(&state->lock);

	/* Succeeded: the whole write was taken. */
	return (ssize_t)size;
}

/*
 * Replaces the open's text with the bytes of the table a name asks for: a
 * signature, and after a blank the number of the table among those of the
 * signature.
 *
 * A table that cannot be had is the text "table NAME = error N", as a
 * failed evaluation is.  A text that cannot hold the whole table is left
 * empty, and the error is returned for the write to report.
 */
static int
write_table(
	struct acpi_open *state,
	const char *name)
{
	const uint8_t *data;
	size_t length;
	unsigned number;
	bool valid;
	int lookup;
	int error;

	/* Refuses a name that cannot be a signature, keeping the text there was. */
	valid = signature_valid(name);
	if (!valid)
		return EINVAL;

	/* Refuses what follows the signature unless it is a table's number. */
	number = table_number(name + SIGNATURE_LENGTH);
	if (number == 0)
		return EINVAL;

	/* Borrows the kernel's copy of the table, which stays for the life of the system. */
	data = NULL;
	length = 0;
	lookup = drv_acpi_table_numbered(name, number, &data, &length);

	/* Replaces the text; made tells later reads that it is there, and they start at its start. */
	mutex_lock(&state->lock);

	drv_acpi_text_release(&state->text);
	drv_acpi_text_init(&state->text);

	error = 0;
	if (lookup != 0) {
		drv_acpi_text_printf(&state->text, "table %s = error %d\n", name, lookup);
	} else {
		error = drv_acpi_text_bytes(&state->text, data, length);
	}

	/* Forgets the failure with the empty text, so that the open reads as ended. */
	if (error != 0) {
		drv_acpi_text_release(&state->text);
		drv_acpi_text_init(&state->text);
	}

	state->made = true;
	state->position = 0;

	mutex_unlock(&state->lock);

	/* Reports a text that could not hold the table. */
	if (error != 0)
		return error;

	/* Succeeded: the text holds the table or the lookup's error. */
	return 0;
}

/* Tells whether a name is four letters or digits, as a table's signature is. */
static bool
signature_valid(
	const char *name)
{
	unsigned index;
	char character;

	/* Checks each of the four characters; a terminator among them is neither. */
	for (index = 0; index < SIGNATURE_LENGTH; index++) {
		/* A capital letter, a small letter or a digit goes on. */
		character = name[index];
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= '0' && character <= '9')
			continue;

		return false;
	}

	/* The signature ends here, with all four characters checked. */
	return true;
}

/* Reads what follows a signature: nothing is 1, a blank and a decimal number is that number, and anything else is 0. */
static unsigned
table_number(
	const char *text)
{
	unsigned number;
	unsigned index;

	/* The first table when no number is given. */
	if (text[0] == '\0')
		return 1;

	/* One blank separates the number. */
	if (text[0] != ' ')
		return 0;

	/* Reads the digits up to the end of the name. */
	number = 0;
	for (index = 1; text[index] != '\0'; index++) {
		/* Refuses anything but a digit. */
		if (text[index] < '0' || text[index] > '9')
			return 0;

		/* Adds the digit; a number no table can have is refused before it could wrap. */
		number = number * 10U + (unsigned)(text[index] - '0');
		if (number > TABLE_NUMBER_MAX)
			return 0;
	}

	/* The number; zero names no table. */
	return number;
}
