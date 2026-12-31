/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the "table NAME" write of /dev/acpi
 * (src/drivers/acpi/acpi-dev.c with acpi-text.c): the reads that follow
 * give the bytes of the firmware table of that signature, sixteen to a
 * line in hexadecimal.  "table NAME N" asks for the Nth table of the
 * signature.  A signature the firmware does not list gives an
 * error line, a name that is not four letters or digits is refused, a
 * large table needs no large block of memory, and a path written is still
 * evaluated.
 *
 * The device is opened, written and read through the operations it
 * registers.  The lock, the heap, the firmware tables and the interpreter
 * are fakes.
 *
 * Build and run:
 *   sh tests/acpi-table-host-test.sh OUTDIR
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* Suppress kernel-only headers so acpi-dev.c builds on the host. */
#define KERN_KERN_CDEV_H
#define KERN_KERN_FILE_H
#define KERN_KERN_KMEM_H
#define KERN_KERN_LOCK_H
#define KERN_UAPI_ERRNO_H

#define LOCK_RANK_DEVICE	1U

/* An open file, which holds only what the driver stores in it. */
struct file {
	void *private_data;
};

/* A lock, which counts how deep it is held so that the tests see it released. */
struct mutex {
	int held;
};

/* The operations a character device registers. */
struct cdev_ops {
	int (*open)(struct file *file);
	int (*close)(struct file *file);
	ssize_t (*read)(struct file *file, void *buffer, size_t size);
	ssize_t (*write)(struct file *file, const void *buffer, size_t size);
};

static int cdev_register(const char *name, dev_t device, const struct cdev_ops *ops, void *data);
static void *cdev_file_private(struct file *file);
static void cdev_file_set_private(struct file *file, void *data);
static void *kern_malloc(size_t size);
static void kern_free(void *pointer);
static int mutex_init(struct mutex *mutex, unsigned rank, const char *name);
static void mutex_lock(struct mutex *mutex);
static void mutex_unlock(struct mutex *mutex);

#include "../src/drivers/acpi/acpi-text.c"
#include "../src/drivers/acpi/acpi-dev.c"

/* The bytes of the large table, more than one growth of the text's storage. */
#define LARGE_TABLE_BYTES	100000U

/* The most characters a test reads back. */
#define OUTPUT_MAX		(4U * LARGE_TABLE_BYTES)

/* The operations /dev/acpi registered. */
static const struct cdev_ops *registered;

/*
 * The one firmware table the fake lists: its signature and its bytes, a
 * heap block of exactly its length so that a read past it is caught.
 */
static const char *fake_signature;
static uint8_t *fake_bytes;
static size_t fake_length;

/* What the fake lookup answers when it is not zero, whatever is asked. */
static int fake_lookup_error;

/* How many times a table was looked up, and the signature and the number asked last. */
static unsigned fake_lookups;
static char fake_asked[16];
static unsigned fake_number;

/* How many tables of the signature the fake firmware has, all of the same bytes. */
static unsigned fake_count = 1;

/* The largest block the interpreter's allocator gives; zero is no limit. */
static size_t fake_alloc_limit;

/* How many locks are held, zero between operations. */
static int fake_locks_held;

/* Registers the device by keeping its operations. */
static int
cdev_register(
	const char *name,
	dev_t device,
	const struct cdev_ops *ops,
	void *data)
{
	(void)device;
	(void)data;

	assert(strcmp(name, "acpi") == 0);
	registered = ops;
	return 0;
}

/* Gives what the driver stored in an open file. */
static void *
cdev_file_private(
	struct file *file)
{
	return file->private_data;
}

/* Stores the driver's data in an open file. */
static void
cdev_file_set_private(
	struct file *file,
	void *data)
{
	file->private_data = data;
}

/* Allocates from the host heap. */
static void *
kern_malloc(
	size_t size)
{
	return malloc(size);
}

/* Frees to the host heap. */
static void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* Starts a lock not held. */
static int
mutex_init(
	struct mutex *mutex,
	unsigned rank,
	const char *name)
{
	(void)rank;
	(void)name;

	mutex->held = 0;
	return 0;
}

/* Takes a lock, which must not be held. */
static void
mutex_lock(
	struct mutex *mutex)
{
	assert(mutex->held == 0);
	mutex->held = 1;
	fake_locks_held++;
}

/* Releases a lock, which must be held. */
static void
mutex_unlock(
	struct mutex *mutex)
{
	assert(mutex->held == 1);
	mutex->held = 0;
	fake_locks_held--;
}

/* Allocates for the text, up to the limit a test sets. */
void *
drv_acpi_os_alloc(
	size_t size)
{
	if (fake_alloc_limit != 0 && size > fake_alloc_limit)
		return NULL;
	return malloc(size);
}

/* Frees what drv_acpi_os_alloc() gave. */
void
drv_acpi_os_free(
	void *pointer)
{
	free(pointer);
}

/* Lends the fake table when its signature and a number it has are asked. */
int
drv_acpi_table_numbered(
	const char *name,
	unsigned number,
	const uint8_t **data,
	size_t *length)
{
	fake_lookups++;
	snprintf(fake_asked, sizeof(fake_asked), "%.4s", name);
	fake_number = number;

	if (fake_lookup_error != 0)
		return fake_lookup_error;
	if (strncmp(name, fake_signature, 4) != 0 || number > fake_count)
		return ENOENT;

	*data = fake_bytes;
	*length = fake_length;
	return 0;
}

/* Evaluates one path of the fake namespace, an integer. */
int
drv_acpi_evaluate(
	struct drv_acpi_node *scope,
	const char *path,
	struct drv_acpi_object **arguments,
	unsigned count,
	struct drv_acpi_object **result)
{
	static struct drv_acpi_object object;

	(void)scope;
	(void)arguments;
	(void)count;

	if (strcmp(path, "\\_SB.X") != 0)
		return ENOENT;

	*result = &object;
	return 0;
}

/* Releases nothing: the fake object is static. */
void
drv_acpi_object_release(
	struct drv_acpi_object *object)
{
	(void)object;
}

/* The fake object is an integer. */
enum drv_acpi_type
drv_acpi_object_type(
	const struct drv_acpi_object *object)
{
	(void)object;
	return DRV_ACPI_TYPE_INTEGER;
}

/* The fake integer's value. */
uint64_t
drv_acpi_object_integer(
	const struct drv_acpi_object *object)
{
	(void)object;
	return 0x2aU;
}

/* No fake object is a string. */
const char *
drv_acpi_object_string(
	const struct drv_acpi_object *object,
	size_t *length)
{
	(void)object;
	(void)length;
	abort();
}

/* No fake object is a buffer. */
const uint8_t *
drv_acpi_object_buffer(
	const struct drv_acpi_object *object,
	size_t *length)
{
	(void)object;
	(void)length;
	abort();
}

/* No fake object is a package. */
unsigned
drv_acpi_object_package_count(
	const struct drv_acpi_object *object)
{
	(void)object;
	abort();
}

/* No fake object is a package. */
struct drv_acpi_object *
drv_acpi_object_package_element(
	const struct drv_acpi_object *object,
	unsigned index)
{
	(void)object;
	(void)index;
	abort();
}

/* No fake object is a reference. */
struct drv_acpi_node *
drv_acpi_object_reference_node(
	const struct drv_acpi_object *object)
{
	(void)object;
	abort();
}

/* The fake namespace has no nodes to walk. */
int
drv_acpi_walk(
	struct drv_acpi_node *scope,
	drv_acpi_walk_visitor_t visitor,
	void *argument)
{
	(void)scope;
	(void)visitor;
	(void)argument;
	return 0;
}

/* The fake namespace has no node paths. */
int
drv_acpi_node_path(
	const struct drv_acpi_node *node,
	char *buffer,
	size_t size)
{
	(void)node;
	(void)buffer;
	(void)size;
	abort();
}

/* Lists one table of the given signature, its bytes copied to the heap. */
static void
set_table(
	const char *signature,
	const uint8_t *bytes,
	size_t length)
{
	free(fake_bytes);
	fake_bytes = malloc(length);
	assert(fake_bytes != NULL);
	memcpy(fake_bytes, bytes, length);
	fake_length = length;
	fake_signature = signature;
}

/* Writes a command to the open device. */
static ssize_t
write_text(
	struct file *file,
	const char *command)
{
	ssize_t written;

	written = registered->write(file, command, strlen(command));
	assert(fake_locks_held == 0);
	return written;
}

/* Reads to the end in pieces of the given size, and terminates what was read. */
static size_t
read_all(
	struct file *file,
	char *output,
	size_t piece)
{
	ssize_t count;
	size_t length;

	length = 0;
	for (;;) {
		assert(length + piece < OUTPUT_MAX);
		count = registered->read(file, output + length, piece);
		assert(count >= 0);
		assert(fake_locks_held == 0);
		if (count == 0)
			break;
		assert((size_t)count <= piece);
		length += (size_t)count;
	}
	output[length] = '\0';
	return length;
}

/* Checks that a write of a command is taken whole and reads back as expected. */
static void
expect_text(
	struct file *file,
	const char *command,
	const char *expected,
	size_t piece)
{
	static char output[OUTPUT_MAX];
	ssize_t written;

	written = write_text(file, command);
	assert(written == (ssize_t)strlen(command));
	read_all(file, output, piece);
	if (strcmp(output, expected) != 0) {
		fprintf(stderr, "write \"%s\": read \"%.200s\", expected \"%.200s\"\n", command, output, expected);
		abort();
	}
}

/* A table gives its bytes, sixteen to a line, whatever size the reads are. */
static void
test_table(
	struct file *file)
{
	static const uint8_t short_table[20] = {
		'T', 'P', 'M', '2', 0x34, 0x00, 0x00, 0x00,
		0x04, 0xff, 0x00, 0x0a, 0xa0, 0x7f, 0x80, 0x01,
		0x02, 0x03, 0xfe, 0x10
	};
	static const char short_text[] =
		"54 50 4D 32 34 00 00 00 04 FF 00 0A A0 7F 80 01\n"
		"02 03 FE 10\n";
	static const uint8_t even_table[32] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
		0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7,
		0xf8, 0xf9, 0xfa, 0xfb, 0xfc, 0xfd, 0xfe, 0xff
	};
	static const char even_text[] =
		"00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F\n"
		"F0 F1 F2 F3 F4 F5 F6 F7 F8 F9 FA FB FC FD FE FF\n";

	set_table("TPM2", short_table, sizeof(short_table));
	expect_text(file, "table TPM2\n", short_text, 4096);
	assert(strcmp(fake_asked, "TPM2") == 0);

	/* Without the line end, and read a few bytes at a time. */
	expect_text(file, "table TPM2", short_text, 5);
	expect_text(file, "table TPM2 \n", short_text, 1);

	/* A table that ends at the end of a line ends without an empty line. */
	set_table("SSDT", even_table, sizeof(even_table));
	expect_text(file, "table SSDT\n", even_text, 7);
}

/* A read left part way starts again at the start after the next write. */
static void
test_rewind(
	struct file *file)
{
	static const uint8_t table[4] = { 0x41, 0x42, 0x43, 0x44 };
	char first[3];
	ssize_t count;
	ssize_t written;

	set_table("ABCD", table, sizeof(table));
	written = write_text(file, "table ABCD\n");
	assert(written == 11);
	count = registered->read(file, first, 2);
	assert(count == 2);
	assert(memcmp(first, "41", 2) == 0);

	expect_text(file, "table ABCD\n", "41 42 43 44\n", 4096);
}

/* A table that is not there gives an error line, as a failed evaluation does. */
static void
test_missing(
	struct file *file)
{
	static const uint8_t table[4] = { 0, 0, 0, 0 };
	char expected[64];

	set_table("TPM2", table, sizeof(table));

	snprintf(expected, sizeof(expected), "table NOPE = error %d\n", ENOENT);
	expect_text(file, "table NOPE\n", expected, 4096);

	fake_lookup_error = ENODEV;
	snprintf(expected, sizeof(expected), "table TPM2 = error %d\n", ENODEV);
	expect_text(file, "table TPM2\n", expected, 4096);
	fake_lookup_error = 0;
}

/* A number after the signature asks for that table, and none asks for the first. */
static void
test_number(
	struct file *file)
{
	static const uint8_t table[2] = { 0x55, 0xaa };
	char expected[64];

	set_table("SSDT", table, sizeof(table));
	fake_count = 12;
	expect_text(file, "table SSDT\n", "55 AA\n", 4096);
	assert(strcmp(fake_asked, "SSDT") == 0 && fake_number == 1);
	expect_text(file, "table SSDT 1\n", "55 AA\n", 4096);
	assert(fake_number == 1);
	expect_text(file, "table SSDT 12", "55 AA\n", 4096);
	assert(fake_number == 12);

	/* A number past the last gives an error line that names it. */
	snprintf(expected, sizeof(expected), "table SSDT 13 = error %d\n", ENOENT);
	expect_text(file, "table SSDT 13\n", expected, 4096);
	assert(fake_number == 13);
	fake_count = 1;
}

/* A name that is not four letters or digits is refused and looked up nowhere. */
static void
test_bad_name(
	struct file *file)
{
	static const char *const commands[] = {
		"table ", "table \n", "table ABC\n", "table TPM2X\n", "table  TPM\n",
		"table TP-2\n", "table TPM 2\n", "table \\_SB\n",
		"table TPM2 0\n", "table TPM2  1\n", "table TPM2 -1\n", "table TPM2 1x\n",
		"table TPM2 1 2\n", "table TPM2 1000\n", "table TPM2 4294967297\n", "table TPM2\t1\n"
	};
	static const uint8_t table[2] = { 0x12, 0x34 };
	static const char with_nul[] = { 't', 'a', 'b', 'l', 'e', ' ', 'A', 'B', '\0', 'D' };
	static const char nul_number[] = { 't', 'a', 'b', 'l', 'e', ' ', 'T', 'P', 'M', '2', ' ', '1', '\0', '2' };
	static char output[OUTPUT_MAX];
	unsigned lookups;
	unsigned index;
	ssize_t written;

	set_table("TPM2", table, sizeof(table));
	expect_text(file, "table TPM2\n", "12 34\n", 4096);
	written = write_text(file, "table TPM2\n");
	assert(written == 11);
	lookups = fake_lookups;

	for (index = 0; index < sizeof(commands) / sizeof(commands[0]); index++) {
		written = write_text(file, commands[index]);
		assert(written == -EINVAL);
	}
	written = registered->write(file, with_nul, sizeof(with_nul));
	assert(written == -EINVAL);
	written = registered->write(file, nul_number, sizeof(nul_number));
	assert(written == -EINVAL);
	assert(fake_lookups == lookups);

	/* A refused write leaves the text of the write before it. */
	read_all(file, output, 4096);
	assert(strcmp(output, "12 34\n") == 0);
}

/* A large table is given whole from small blocks, and goes on after a read that found no memory. */
static void
test_large(
	struct file *file)
{
	static uint8_t table[LARGE_TABLE_BYTES];
	static char expected[OUTPUT_MAX];
	static char output[OUTPUT_MAX];
	size_t index;
	size_t length;
	ssize_t written;
	ssize_t count;
	ssize_t failed;
	char end;

	/* The expected text is made here from the bytes, apart from the driver. */
	length = 0;
	for (index = 0; index < LARGE_TABLE_BYTES; index++) {
		table[index] = (uint8_t)(index * 7U + index / 256U);
		end = ' ';
		if (index % 16U == 15U || index == LARGE_TABLE_BYTES - 1U)
			end = '\n';
		length += (size_t)snprintf(expected + length, sizeof(expected) - length, "%02X%c", (unsigned)table[index], end);
	}
	set_table("DSDT", table, sizeof(table));
	expect_text(file, "table DSDT\n", expected, 4096);

	/* No block larger than one page is needed, whatever size the reads are. */
	fake_alloc_limit = 4096;
	expect_text(file, "table DSDT\n", expected, 4096);
	expect_text(file, "table DSDT\n", expected, 777);
	expect_text(file, "table DSDT\n", expected, 1);

	/* A read that finds no memory fails and loses nothing: the reads after it go on from there. */
	written = write_text(file, "table DSDT\n");
	assert(written == 11);
	count = registered->read(file, output, 5000);
	assert(count > 0);
	fake_alloc_limit = 1;
	failed = registered->read(file, output + count, 5000);
	assert(failed == -ENOMEM);
	failed = registered->read(file, output + count, 5000);
	assert(failed == -ENOMEM);
	assert(fake_locks_held == 0);
	fake_alloc_limit = 0;
	read_all(file, output + count, 4096);
	assert(strcmp(output, expected) == 0);

	/* A path written part way through a table leaves nothing of the table. */
	written = write_text(file, "table DSDT\n");
	assert(written == 11);
	count = registered->read(file, output, 100);
	assert(count == 100);
	expect_text(file, "\\_SB.X\n", "\\_SB.X = Integer 0x2A\n", 4096);

	/* So does a table that is not there. */
	written = write_text(file, "table DSDT\n");
	assert(written == 11);
	count = registered->read(file, output, 100);
	assert(count == 100);
	length = (size_t)snprintf(output, sizeof(output), "table NOPE = error %d\n", ENOENT);
	assert(length < sizeof(output));
	expect_text(file, "table NOPE\n", output, 4096);
}

/* A path written is evaluated as before, one that only starts like the command too. */
static void
test_path(
	struct file *file)
{
	char expected[64];
	unsigned lookups;

	lookups = fake_lookups;
	expect_text(file, "\\_SB.X\n", "\\_SB.X = Integer 0x2A\n", 4096);

	snprintf(expected, sizeof(expected), "tableTPM2 = error %d\n", ENOENT);
	expect_text(file, "tableTPM2\n", expected, 4096);
	assert(fake_lookups == lookups);
}

/*
 * Runs the tests on one open of /dev/acpi.
 */
int
main(void)
{
	struct file file;
	int error;

	error = drv_acpi_device_register();
	assert(error == 0);

	file.private_data = NULL;
	error = registered->open(&file);
	assert(error == 0);

	test_table(&file);
	test_rewind(&file);
	test_missing(&file);
	test_number(&file);
	test_bad_name(&file);
	test_large(&file);
	test_path(&file);

	error = registered->close(&file);
	assert(error == 0);
	free(fake_bytes);

	printf("acpi-table-host-test: PASS\n");
	return 0;
}
