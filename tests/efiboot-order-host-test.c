/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of what `efiboot create` does to BootOrder, with and without
 * -p, and of what efiboot tells when the kernel does not reach the firmware's
 * variables.
 *
 * It compiles userland/base/efiboot/main.c into itself with the calls that
 * reach the system replaced: the firmware's variables are a table in memory,
 * /dev holds one disk, and that disk is a GPT in memory.  Nothing of the
 * host's firmware or disks is read or written.  The expected orders are
 * derived by hand from the description of create in efiboot.8.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

static int fake_open(const char *path, int flags, ...);
static int fake_ioctl(int descriptor, unsigned long request, void *argument);
static int fake_fstat(int descriptor, struct stat *status);
static int fake_stat(const char *path, struct stat *status);
static ssize_t fake_pread(int descriptor, void *data, size_t size, off_t offset);
static int fake_close(int descriptor);
static DIR *fake_opendir(const char *path);
static struct dirent *fake_readdir(DIR *directory);
static int fake_closedir(DIR *directory);
static int fake_printf(const char *format, ...);
static int fake_fprintf(FILE *stream, const char *format, ...);
int fake_sysctlbyname(const char *name, void *value, size_t *size, const void *wanted, size_t wanted_size);

#define main efiboot_main
#define open fake_open
#define ioctl fake_ioctl
#define fstat(d, s) fake_fstat(d, s)
#define stat(p, s) fake_stat(p, s)
#define pread fake_pread
#define close fake_close
#define opendir fake_opendir
#define readdir fake_readdir
#define closedir fake_closedir
#define printf fake_printf
#define fprintf fake_fprintf
#define sysctlbyname fake_sysctlbyname

#ifndef EFIBOOT_MAIN_C
#define EFIBOOT_MAIN_C "userland/base/efiboot/main.c"
#endif
#include EFIBOOT_MAIN_C

#undef main
#undef open
#undef ioctl
#undef fstat
#undef stat
#undef pread
#undef close
#undef opendir
#undef readdir
#undef closedir
#undef printf
#undef fprintf
#undef sysctlbyname

/* The size of the disk in memory, in sectors of 512 bytes. */
#define SECTORS 8192U

/* The variables the fake firmware holds, and the bytes of one. */
#define VARIABLES 16
#define VARIABLE_BYTES 2048U

/* The descriptors fake_open gives for /dev/system and for the disk. */
#define SYSTEM_DESCRIPTOR 100
#define DISK_DESCRIPTOR 101

/* The entry number create gives the first entry after Boot0000 to Boot0002. */
#define NEW_NUMBER 3U

/* One variable of the fake firmware; a slot not in use holds none. */
struct variable {
	char name[32];
	uint8_t value[VARIABLE_BYTES];
	size_t size;
	int used;
};

/* The disk, filled by disk_prepare() and only read afterwards. */
static uint8_t disk[SECTORS * 512U];

/* The firmware's variables, emptied by firmware_reset(). */
static struct variable variables[VARIABLES];

/* How many times BootOrder was written since firmware_reset() or a clearing. */
static int order_writes;

/* The errno a write of BootOrder fails with, or zero to accept it. */
static int order_error;

/* Nonzero makes a write of BootOrder succeed without storing anything. */
static int order_discard;

/* The errno every request for a variable fails with, or zero to answer them. */
static int firmware_error;

/* The partition the machine was started from, as kern.boot.firmware_partition gives it. */
static const char *firmware_partition = "PARTUUID=0d7e0002-0000-4000-8000-000000000002";

/* What efiboot wrote to its standard output and error in the last run. */
static char written[4096];
static char diagnosed[4096];

/* How many entries /dev still has to give; the only one is the disk. */
static int directory_left;

/* The number of checks that failed. */
static int failures;

/* The load option of the other systems' entries: a path of one node of another kind. */
static const uint8_t other_option[14] = { 1, 0, 0, 0, 4, 0, 'O', 0, 0, 0, 0x7f, 0xff, 4, 0 };

static int disk_prepare(void);
static int memory_read(void *context, uint64_t offset, void *data, size_t size);
static int memory_write(void *context, uint64_t offset, const void *data, size_t size);
static int memory_flush(void *context);
static struct variable *variable_find(const char *name);
static void variable_store(const char *name, const void *value, size_t size);
static void firmware_reset(const char *order);
static void order_set(const char *order);
static void order_text(char *text, size_t capacity);
static int run(const char *options);
static void check(const char *name, int condition);
static void check_order(const char *name, const char *expected);
static void check_others(const char *name);
static void test_append(void);
static void test_first(void);
static void test_first_moves(void);
static void test_first_kept(void);
static void test_first_without_order(void);
static void test_first_duplicates(void);
static void test_first_full(void);
static void test_first_write_error(void);
static void test_first_write_lost(void);
static void test_first_prune(void);
static void test_option_order(void);
static int run_command(const char *command, const char *operand);
static void test_unreachable(void);

/*
 * Runs every case and reports the result.
 */
int
main(
	void)
{
	int error;

	/* Makes the disk the entries point at. */
	error = disk_prepare();
	if (error != 0) {
		printf("efiboot-order-host-test: cannot make the disk: %s\n", strerror(error));
		return 2;
	}

	/* Runs the cases. */
	test_append();
	test_first();
	test_first_moves();
	test_first_kept();
	test_first_without_order();
	test_first_duplicates();
	test_first_full();
	test_first_write_error();
	test_first_write_lost();
	test_first_prune();
	test_option_order();
	test_unreachable();

	/* Reports the failures. */
	if (failures != 0) {
		printf("efiboot-order-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case behaved. */
	printf("efiboot-order-host-test: PASS\n");
	return 0;
}

/* Gives a descriptor for /dev/system or for the disk. */
static int
fake_open(
	const char *path,
	int flags,
	...)
{
	int same;

	/* The flags change nothing here. */
	(void)flags;

	/* Tells the two files apart. */
	same = strcmp(path, "/dev/system");
	if (same == 0)
		return SYSTEM_DESCRIPTOR;

	/* Succeeded: any other path is the disk. */
	return DISK_DESCRIPTOR;
}

/* Answers the requests for the disk's size and for the firmware's variables. */
static int
fake_ioctl(
	int descriptor,
	unsigned long request,
	void *argument)
{
	struct system_firmware_variable *asked;
	struct kern_block_info *info;
	struct variable *found;
	int index;
	int same;

	/* The descriptor does not matter: each request names what it wants. */
	(void)descriptor;

	/* The disk's geometry. */
	if (request == BLKGETINFO) {
		info = argument;
		info->sector_count = SECTORS;
		info->sector_size = 512U;
		return 0;
	}

	/* A kernel that does not reach the variables answers every request the same. */
	if (firmware_error != 0) {
		errno = firmware_error;
		return -1;
	}

	/* One variable read. */
	asked = argument;
	if (request == KERN_SYSTEM_FIRMWARE_VARIABLE_GET) {
		found = variable_find(asked->name);
		if (found == NULL) {
			errno = ENOENT;
			return -1;
		}

		/* Refuses a buffer smaller than the variable. */
		if (found->size > asked->value_size) {
			errno = ERANGE;
			return -1;
		}

		/* Hands the value out. */
		memcpy((void *)(uintptr_t)asked->value, found->value, found->size);
		asked->value_size = (uint32_t)found->size;
		return 0;
	}

	/* One variable written, with the failures the cases ask of BootOrder. */
	if (request == KERN_SYSTEM_FIRMWARE_VARIABLE_SET) {
		same = strcmp(asked->name, "BootOrder");
		if (same == 0) {
			order_writes++;
			if (order_error != 0) {
				errno = order_error;
				return -1;
			}

			/* A firmware that answers success and keeps the old value. */
			if (order_discard != 0)
				return 0;
		}

		/* Stores the value. */
		variable_store(asked->name, (const void *)(uintptr_t)asked->value, asked->value_size);
		return 0;
	}

	/* The variable after the one named, in the order of the table. */
	if (request == KERN_SYSTEM_FIRMWARE_VARIABLE_NEXT) {
		index = 0;
		if (asked->name[0] != '\0') {
			found = variable_find(asked->name);
			if (found != NULL)
				index = (int)(found - variables) + 1;
		}

		/* Skips the slots not in use. */
		while (index < VARIABLES && !variables[index].used)
			index++;
		if (index == VARIABLES) {
			errno = ENOENT;
			return -1;
		}

		/* Names the variable found. */
		snprintf(asked->space, sizeof(asked->space), "%s", EFI_GLOBAL_VARIABLE);
		snprintf(asked->name, sizeof(asked->name), "%s", variables[index].name);
		return 0;
	}

	/* No other request is made. */
	errno = EINVAL;
	return -1;
}

/* Says the disk is a block device. */
static int
fake_fstat(
	int descriptor,
	struct stat *status)
{
	(void)descriptor;

	/* Only the type is looked at. */
	memset(status, 0, sizeof(*status));
	status->st_mode = S_IFBLK;

	/* Succeeded. */
	return 0;
}

/* Says every name in the fake /dev is a block device. */
static int
fake_stat(
	const char *path,
	struct stat *status)
{
	(void)path;

	/* Only the type is looked at. */
	memset(status, 0, sizeof(*status));
	status->st_mode = S_IFBLK;

	/* Succeeded. */
	return 0;
}

/* Reads the disk in memory. */
static ssize_t
fake_pread(
	int descriptor,
	void *data,
	size_t size,
	off_t offset)
{
	(void)descriptor;

	/* Copies the extent out. */
	memcpy(data, disk + offset, size);

	/* Succeeded: the whole extent was read. */
	return (ssize_t)size;
}

/* Closes nothing. */
static int
fake_close(
	int descriptor)
{
	(void)descriptor;

	/* Succeeded. */
	return 0;
}

/* Starts a walk of the fake /dev. */
static DIR *
fake_opendir(
	const char *path)
{
	static int token;

	(void)path;

	/* The one disk is still to be given. */
	directory_left = 1;

	/* Succeeded: the handle is only passed back. */
	return (DIR *)(void *)&token;
}

/* Gives the disk once. */
static struct dirent *
fake_readdir(
	DIR *directory)
{
	static struct dirent entry;

	(void)directory;

	/* Ends the walk after the disk. */
	if (directory_left == 0)
		return NULL;
	directory_left = 0;

	/* Succeeded: names the disk. */
	snprintf(entry.d_name, sizeof(entry.d_name), "d0");
	return &entry;
}

/* Ends a walk of the fake /dev. */
static int
fake_closedir(
	DIR *directory)
{
	(void)directory;

	/* Succeeded. */
	return 0;
}

/* Keeps what efiboot writes to its standard output. */
static int
fake_printf(
	const char *format,
	...)
{
	va_list arguments;
	size_t length;
	int count;

	/* Appends to what the run has written. */
	length = strlen(written);
	va_start(arguments, format);
	count = vsnprintf(written + length, sizeof(written) - length, format, arguments);
	va_end(arguments);

	/* Reports the number of characters. */
	return count;
}

/* Keeps what efiboot writes to its standard error. */
static int
fake_fprintf(
	FILE *stream,
	const char *format,
	...)
{
	va_list arguments;
	size_t length;
	int count;

	(void)stream;

	/* Appends to what the run has diagnosed. */
	length = strlen(diagnosed);
	va_start(arguments, format);
	count = vsnprintf(diagnosed + length, sizeof(diagnosed) - length, format, arguments);
	va_end(arguments);

	/* Reports the number of characters. */
	return count;
}

/* Tells the partition the machine was started from, the one value asked for. */
int
fake_sysctlbyname(
	const char *name,
	void *value,
	size_t *size,
	const void *wanted,
	size_t wanted_size)
{
	size_t length;
	int same;

	(void)wanted;
	(void)wanted_size;

	/* Has no other value. */
	same = strcmp(name, "kern.boot.firmware_partition");
	if (same != 0) {
		errno = ENOENT;
		return -1;
	}

	/* Gives the text with its end, when it fits. */
	length = strlen(firmware_partition) + 1U;
	if (*size < length) {
		errno = ENOMEM;
		return -1;
	}
	memcpy(value, firmware_partition, length);
	*size = length;

	/* Succeeded: the text is given. */
	return 0;
}

/* Writes a GPT with one partition, the ESP, onto the disk in memory. */
static int
disk_prepare(
	void)
{
	struct dp_io io;
	struct dp_table table;
	int started;
	int error;

	/* Reaches the disk in memory. */
	memset(&io, 0, sizeof(io));
	io.sectors = SECTORS;
	io.sector_size = 512U;
	io.read = memory_read;
	io.write = memory_write;
	io.flush = memory_flush;

	/* Makes the table and its partition. */
	memset(&table, 0, sizeof(table));
	error = dp_initialize_gpt(&table, &io, "0d7e0001-0000-4000-8000-000000000001");
	if (error != 0)
		return error;
	error = dp_add(&table, 1, 2048, 2048, "c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
		       "0d7e0002-0000-4000-8000-000000000002", "esp");
	if (error != 0) {
		dp_free(&table);
		return error;
	}

	/* Writes it out. */
	error = dp_write(&table, &started);
	dp_free(&table);
	if (error != 0)
		return error;

	/* Succeeded: the disk holds the ESP. */
	return 0;
}

/* Reads the disk in memory for diskpart. */
static int
memory_read(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	(void)context;

	/* Copies the extent out. */
	memcpy(data, disk + offset, size);

	/* Succeeded. */
	return 0;
}

/* Writes the disk in memory for diskpart. */
static int
memory_write(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	(void)context;

	/* Copies the extent in. */
	memcpy(disk + offset, data, size);

	/* Succeeded. */
	return 0;
}

/* Memory needs no flush. */
static int
memory_flush(
	void *context)
{
	(void)context;

	/* Succeeded. */
	return 0;
}

/* Finds a variable in use by its name. */
static struct variable *
variable_find(
	const char *name)
{
	int index;
	int same;

	/* Looks at each slot in use. */
	for (index = 0; index < VARIABLES; index++) {
		if (!variables[index].used)
			continue;
		same = strcmp(variables[index].name, name);
		if (same == 0)
			return &variables[index];
	}

	/* The firmware holds no such variable. */
	return NULL;
}

/* Stores a variable, or deletes it when size is zero. */
static void
variable_store(
	const char *name,
	const void *value,
	size_t size)
{
	struct variable *slot;
	int index;

	/* Takes the variable's slot, or the first free one. */
	slot = variable_find(name);
	for (index = 0; slot == NULL && index < VARIABLES; index++) {
		if (!variables[index].used)
			slot = &variables[index];
	}

	/* Stops a test that holds more than the table. */
	if (slot == NULL || size > VARIABLE_BYTES)
		abort();

	/* Keeps the value. */
	snprintf(slot->name, sizeof(slot->name), "%s", name);
	if (size != 0)
		memcpy(slot->value, value, size);
	slot->size = size;
	slot->used = size != 0;
}

/* Empties the firmware but for three other systems' entries, in the order given. */
static void
firmware_reset(
	const char *order)
{
	/* Removes every variable and every failure asked for. */
	memset(variables, 0, sizeof(variables));
	order_error = 0;
	order_discard = 0;

	/* Puts the other systems' entries. */
	variable_store("Boot0000", other_option, sizeof(other_option));
	variable_store("Boot0001", other_option, sizeof(other_option));
	variable_store("Boot0002", other_option, sizeof(other_option));

	/* Sets BootOrder, and counts its writes from here. */
	order_set(order);
	order_writes = 0;
}

/* Sets BootOrder from a comma-separated list of numbers; NULL removes it. */
static void
order_set(
	const char *order)
{
	uint8_t bytes[VARIABLE_BYTES];
	unsigned number;
	size_t size;
	char *end;

	/* Removes the variable for no order. */
	if (order == NULL) {
		variable_store("BootOrder", NULL, 0);
		return;
	}

	/* Encodes each number little-endian. */
	size = 0;
	while (*order != '\0') {
		number = (unsigned)strtoul(order, &end, 16);
		bytes[size] = (uint8_t)number;
		bytes[size + 1U] = (uint8_t)(number >> 8);
		size += 2U;
		order = end;
		if (*order == ',')
			order++;
	}

	/* Stores the order. */
	variable_store("BootOrder", bytes, size);
}

/* Writes BootOrder as a comma-separated list, or an empty text without one. */
static void
order_text(
	char *text,
	size_t capacity)
{
	const struct variable *found;
	const char *separator;
	size_t length;
	size_t index;

	/* Writes each number with four digits. */
	text[0] = '\0';
	found = variable_find("BootOrder");
	if (found == NULL)
		return;
	length = 0;
	separator = "";
	for (index = 0; index + 1U < found->size; index += 2U) {
		snprintf(text + length, capacity - length, "%s%04X", separator,
			 (unsigned)(found->value[index] | found->value[index + 1U] << 8));
		length = strlen(text);
		separator = ",";
	}
}

/*
 * Runs `efiboot create` of the loader on the ESP with the options given,
 * separated by spaces, and reports its status.
 */
static int
run(
	const char *options)
{
	static char words[128];
	static char *argument[16];
	char *word;
	int count;
	int status;

	/* Starts the command line. */
	count = 0;
	argument[count++] = "efiboot";
	argument[count++] = "create";

	/* Adds the options. */
	snprintf(words, sizeof(words), "%s", options);
	word = strtok(words, " ");
	while (word != NULL) {
		argument[count++] = word;
		word = strtok(NULL, " ");
	}

	/* Adds the disk, the ESP and the loader. */
	argument[count++] = "/dev/d0";
	argument[count++] = "1";
	argument[count++] = "/EFI/BOOT/BOOTX64.EFI";
	argument[count] = NULL;

	/* Runs it with nothing written yet. */
	written[0] = '\0';
	diagnosed[0] = '\0';
	status = efiboot_main(count, argument);

	/* Reports the status. */
	return status;
}

/* Records and shows one check. */
static void
check(
	const char *name,
	int condition)
{
	/* Says how it went. */
	if (condition) {
		printf("PASS %s\n", name);
	} else {
		printf("FAIL %s\n", name);
		failures++;
	}
}

/* Checks that BootOrder holds the numbers expected. */
static void
check_order(
	const char *name,
	const char *expected)
{
	char actual[4096];
	int same;

	/* Compares the text of the order. */
	order_text(actual, sizeof(actual));
	same = strcmp(actual, expected);
	check(name, same == 0);
	if (same != 0)
		printf("     expected [%.60s] got [%.60s]\n", expected, actual);
}

/* Checks that the other systems' entries are as they were. */
static void
check_others(
	const char *name)
{
	static const char *const names[3] = { "Boot0000", "Boot0001", "Boot0002" };
	const struct variable *found;
	int index;
	int kept;
	int same;

	/* Compares each with what it was put as. */
	kept = 1;
	for (index = 0; index < 3; index++) {
		found = variable_find(names[index]);
		if (found == NULL || found->size != sizeof(other_option)) {
			kept = 0;
			continue;
		}
		same = memcmp(found->value, other_option, sizeof(other_option));
		if (same != 0)
			kept = 0;
	}

	/* Says how it went. */
	check(name, kept);
}

/* Without -p the entry joins the end, and an entry in the order stays where it is. */
static void
test_append(
	void)
{
	int status;

	/* A new entry is appended. */
	firmware_reset("0000,0001,0002");
	status = run("");
	check("without -p: succeeds", status == 0);
	check_order("without -p: appends", "0000,0001,0002,0003");
	check_others("without -p: other entries kept");

	/* A second run writes no order. */
	order_writes = 0;
	status = run("");
	check("without -p again: succeeds", status == 0);
	check("without -p again: no write", order_writes == 0);

	/* An entry in the middle does not move. */
	order_set("0000,0003,0001");
	order_writes = 0;
	status = run("");
	check("without -p, in the middle: succeeds", status == 0);
	check("without -p, in the middle: no write", order_writes == 0);
	check_order("without -p, in the middle: not moved", "0000,0003,0001");
}

/* With -p a new entry leads the order. */
static void
test_first(
	void)
{
	int status;

	/* The other entries follow in their order. */
	firmware_reset("0000,0001,0002");
	status = run("-p");
	check("-p: succeeds", status == 0);
	check("-p: one write", order_writes == 1);
	check_order("-p: new entry first", "0003,0000,0001,0002");
	check_others("-p: other entries kept");
	check("-p: names the entry", strcmp(written, "Boot0003\n") == 0);
}

/* With -p an entry already in the order moves to its front, keeping its number. */
static void
test_first_moves(
	void)
{
	int status;

	/* From the middle. */
	firmware_reset("0000,0001,0002");
	status = run("");
	check("-p from the middle: entry made", status == 0);
	order_set("0000,0003,0001,0002");
	status = run("-p");
	check("-p from the middle: succeeds", status == 0);
	check_order("-p from the middle: moved", "0003,0000,0001,0002");
	check("-p from the middle: same number", strcmp(written, "Boot0003\n") == 0);
	check("-p from the middle: no second entry", variable_find("Boot0004") == NULL);

	/* From the end. */
	order_set("0002,0000,0001,0003");
	status = run("-p");
	check("-p from the end: succeeds", status == 0);
	check_order("-p from the end: moved", "0003,0002,0000,0001");
}

/* With -p an entry that leads already leaves the order unwritten. */
static void
test_first_kept(
	void)
{
	int status;

	/* Runs twice. */
	firmware_reset("0000,0001,0002");
	status = run("-p");
	check("-p already first: entry made", status == 0);
	order_writes = 0;
	status = run("-p");
	check("-p already first: succeeds", status == 0);
	check("-p already first: no write", order_writes == 0);
	check_order("-p already first: order", "0003,0000,0001,0002");
}

/* With -p and no BootOrder the order holds that one entry. */
static void
test_first_without_order(
	void)
{
	int status;

	/* The variable does not exist. */
	firmware_reset(NULL);
	status = run("-p");
	check("-p without an order: succeeds", status == 0);
	check_order("-p without an order: one entry", "0003");
}

/* With -p the entry's number is left once; other numbers' repeats stay. */
static void
test_first_duplicates(
	void)
{
	int status;

	/* The number leads and appears again. */
	firmware_reset("0000,0001,0002");
	status = run("");
	check("-p duplicates: entry made", status == 0);
	order_set("0003,0000,0003,0001");
	status = run("-p");
	check("-p first and later: succeeds", status == 0);
	check_order("-p first and later: once", "0003,0000,0001");

	/* The number appears twice further down. */
	order_set("0000,0003,0001,0003");
	status = run("-p");
	check("-p twice later: succeeds", status == 0);
	check_order("-p twice later: once", "0003,0000,0001");

	/* Another number's repeat is not efiboot's to take out. */
	order_set("0000,0001,0000,0002");
	status = run("-p");
	check("-p other repeats: succeeds", status == 0);
	check_order("-p other repeats: kept", "0003,0000,0001,0000,0002");
}

/* With -p a full order takes no new entry but moves one it holds. */
static void
test_first_full(
	void)
{
	static char order[512 * 5 + 1];
	static char expected[512 * 5 + 1];
	size_t length;
	unsigned index;
	int status;

	/* 512 numbers that are not the new entry's. */
	length = 0;
	for (index = 0; index < 512U; index++) {
		snprintf(order + length, sizeof(order) - length, "%s%04X", index == 0 ? "" : ",", 0x100U + index);
		length = strlen(order);
	}

	/* The new entry finds no room. */
	firmware_reset(order);
	status = run("-p");
	check("-p full: fails", status != 0);
	check("-p full: says so", strstr(diagnosed, "BootOrder is full") != NULL);
	check("-p full: no write", order_writes == 0);
	check_order("-p full: order unchanged", order);
	check("-p full: no number on stdout", strstr(written, "Boot") == NULL);

	/* The same numbers with the entry at place 300 of 512. */
	length = 0;
	for (index = 0; index < 512U; index++) {
		snprintf(order + length, sizeof(order) - length, "%s%04X", index == 0 ? "" : ",",
			 index == 300U ? NEW_NUMBER : 0x100U + index);
		length = strlen(order);
	}

	/* What moving it to the front leaves. */
	snprintf(expected, sizeof(expected), "%04X", NEW_NUMBER);
	length = strlen(expected);
	for (index = 0; index < 512U; index++) {
		if (index == 300U)
			continue;
		snprintf(expected + length, sizeof(expected) - length, ",%04X", 0x100U + index);
		length = strlen(expected);
	}

	/* The entry moves. */
	order_set(order);
	status = run("-p");
	check("-p full with the entry: succeeds", status == 0);
	check_order("-p full with the entry: moved", expected);
}

/* A firmware that refuses the order leaves it, and the entry it took stays. */
static void
test_first_write_error(
	void)
{
	int status;

	/* The write of BootOrder fails. */
	firmware_reset("0000,0001,0002");
	order_error = EIO;
	status = run("-p -n");
	check("-p write error: fails", status != 0);
	check("-p write error: says so", strstr(diagnosed, "BootOrder") != NULL);
	check("-p write error: no number on stdout", strstr(written, "Boot") == NULL);
	check_order("-p write error: order unchanged", "0000,0001,0002");
	check("-p write error: entry stays", variable_find("Boot0003") != NULL);
	check("-p write error: no BootNext", variable_find("BootNext") == NULL);
}

/* A firmware that answers success and keeps the old order is found out. */
static void
test_first_write_lost(
	void)
{
	int status;

	/* The write is discarded. */
	firmware_reset("0000,0001,0002");
	order_discard = 1;
	status = run("-p");
	check("-p write lost: fails", status != 0);
	check("-p write lost: says so", strstr(diagnosed, "did not keep Boot0003 first") != NULL);
	check("-p write lost: no number on stdout", strstr(written, "Boot") == NULL);
}

/* prune after -p takes the stale entry out and leaves the new one first. */
static void
test_first_prune(
	void)
{
	static char *argument[] = { "efiboot", "prune", NULL };
	uint8_t stale[VARIABLE_BYTES];
	const struct variable *found;
	int status;

	/* The new entry leads. */
	firmware_reset("0000,0001,0002");
	status = run("-p");
	check("prune: entry made", status == 0);

	/* A copy of it naming a partition no disk has. */
	found = variable_find("Boot0003");
	if (found == NULL) {
		check("prune: entry present", 0);
		return;
	}
	memcpy(stale, found->value, found->size);

	/* The label "zedBSD" ends at offset 20, and the partition's GUID is 24 bytes into the path. */
	stale[20U + 24U] ^= 0xffU;
	variable_store("Boot0004", stale, found->size);
	order_set("0003,0004,0000,0001,0002");

	/* The stale entry goes. */
	written[0] = '\0';
	status = efiboot_main(2, argument);
	check("prune: succeeds", status == 0);
	check("prune: names the stale entry", strcmp(written, "Boot0004\n") == 0);
	check_order("prune: new entry still first", "0003,0000,0001,0002");
}

/* -l, -n and -p work in any order. */
static void
test_option_order(
	void)
{
	static const char *const options[3] = { "-p -n -l zedBSD", "-n -l zedBSD -p", "-l zedBSD -p -n" };
	const struct variable *next;
	int index;
	int status;
	int named;

	/* Runs each arrangement on a fresh firmware. */
	for (index = 0; index < 3; index++) {
		firmware_reset("0000,0001,0002");
		status = run(options[index]);
		check(options[index], status == 0);
		check_order(options[index], "0003,0000,0001,0002");

		/* BootNext names the entry. */
		next = variable_find("BootNext");
		named = 0;
		if (next != NULL && next->size == 2U && next->value[0] == 3 && next->value[1] == 0)
			named = 1;
		check(options[index], named);
	}
}

/* Runs an efiboot command with one operand, or none, and reports its status. */
static int
run_command(
	const char *command,
	const char *operand)
{
	static char words[2][32];
	static char *argument[4];
	int count;
	int status;

	/* Makes the command line. */
	count = 0;
	argument[count++] = "efiboot";
	snprintf(words[0], sizeof(words[0]), "%s", command);
	argument[count++] = words[0];
	if (operand != NULL) {
		snprintf(words[1], sizeof(words[1]), "%s", operand);
		argument[count++] = words[1];
	}
	argument[count] = NULL;

	/* Runs it with nothing written yet. */
	written[0] = '\0';
	diagnosed[0] = '\0';
	status = efiboot_main(count, argument);

	/* Reports the status. */
	return status;
}

/*
 * A kernel that an old loader started does not reach the variables of the
 * firmware: every command says so and names the way out, once.  A machine that
 * BIOS started has no variables, and another failure has another reason, so
 * neither is told that.
 */
static void
test_unreachable(
	void)
{
	static const struct {
		const char *name;
		const char *command;
		const char *operand;
	} cases[] = {
		{ "list", "list", NULL },
		{ "delete", "delete", "0001" },
		{ "order", "order", "0001" },
		{ "next", "next", "0001" },
		{ "prune", "prune", NULL }
	};
	const char *advice;
	const char *second;
	const char *first;
	char name[64];
	size_t index;
	int status;

	/* Each command on a machine that UEFI started. */
	firmware_reset("0000,0001,0002");
	firmware_error = EOPNOTSUPP;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		status = run_command(cases[index].command, cases[index].operand);
		first = strstr(diagnosed, "Operation not supported");
		advice = strstr(diagnosed, "sysinst upgrade");
		second = NULL;
		if (advice != NULL)
			second = strstr(advice + 1, "sysinst upgrade");
		snprintf(name, sizeof(name), "%s says that the variables are not reached", cases[index].name);
		check(name, status == 1 && first != NULL);
		snprintf(name, sizeof(name), "%s names the way out once, after the reason", cases[index].name);
		check(name, advice != NULL && second == NULL && advice > first);
	}

	/* The entry of a new system, as the installer makes it. */
	status = run("-p");
	advice = strstr(diagnosed, "sysinst upgrade");
	check("create names the way out", status == 1 && advice != NULL);

	/* A machine that BIOS started. */
	firmware_partition = "unavailable";
	status = run_command("list", NULL);
	advice = strstr(diagnosed, "sysinst upgrade");
	check("a machine that BIOS started is told only the reason", status == 1 && advice == NULL);
	firmware_partition = "PARTUUID=0d7e0002-0000-4000-8000-000000000002";

	/* Another failure. */
	firmware_error = EIO;
	status = run_command("list", NULL);
	advice = strstr(diagnosed, "sysinst upgrade");
	check("another failure is told only its reason", status == 1 && advice == NULL);
	firmware_error = 0;
}
