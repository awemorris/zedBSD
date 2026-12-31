/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "table.h"
#include <uapi/block.h>
#include <uapi/gpt-type.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Machine records contain numeric fields and kernel device/GUID tokens only. */
static int machine_output;
static void show_machine(const struct dp_table *, const struct kern_block_info *);

/* The most operations one batch may carry. */
#define BATCH_OPERATIONS_MAX 32U

/* The most active entries a written GPT may have, as add enforces. */
#define BATCH_ACTIVE_MAX 16U

/*
 * The tries of the reload after a batch's write while the disk is busy, and
 * the pause between them: under 3 seconds in all.
 */
#define BATCH_RELOAD_TRIES 6U
#define BATCH_RELOAD_PAUSE_NS 500000000L

/* What one operation of a batch does to its slot. */
enum batch_kind {
	BATCH_ADD,
	BATCH_DELETE,
	BATCH_DELETE_EXACT,
	BATCH_SET
};

/*
 * One operation of a batch, parsed from the command line.
 *
 * The strings point into argv, which outlives the batch.  Fields an
 * operation does not use stay zero.
 */
struct batch_operation {
	enum batch_kind kind;
	unsigned slot;
	uint64_t start;
	uint64_t count;
	uint64_t attributes;
	const char *type;
	const char *uuid;
	const char *name;
};

/*
 * One GPT type the human listing names.
 *
 * The table is constant; a type it does not hold is shown by its GUID
 * alone.
 */
struct type_name {
	const char *guid;
	const char *name;
};

/* The GPT types the human listing names, by their canonical GUIDs. */
static const struct type_name type_names[] = {
	{ KERN_GPT_TYPE_EFI_SYSTEM, "EFI-System" },
	{ KERN_GPT_TYPE_ZEDBSD_UFS, "zedBSD-UFS" },
	{ KERN_GPT_TYPE_ZEDBSD_SWAP, "zedBSD-swap" },
	{ KERN_GPT_TYPE_ZEDBSD_UNASSIGNED, "zedBSD-unassigned" },
	{ KERN_GPT_TYPE_BASIC_DATA, "Microsoft-Basic-Data" },
	{ KERN_GPT_TYPE_MICROSOFT_RESERVED, "Microsoft-Reserved" },
	{ KERN_GPT_TYPE_WINDOWS_RECOVERY, "Windows-Recovery" },
	{ KERN_GPT_TYPE_LINUX_FILESYSTEM, "Linux-filesystem" },
	{ KERN_GPT_TYPE_LINUX_SWAP, "Linux-swap" },
	{ KERN_GPT_TYPE_FREEBSD_BOOT, "FreeBSD-boot" },
	{ KERN_GPT_TYPE_APPLE_APFS, "Apple-APFS" }
};

static const char *type_name_of(const char *guid);
static int batch_slot(const char *text, unsigned *slot);
static int batch_parse(int argc, char **argv, struct batch_operation *operations, unsigned *operation_count);
static int batch_apply(struct dp_table *table, const struct batch_operation *operations, unsigned operation_count);
static int batch_delete_exact(struct dp_table *table, const struct batch_operation *operation);
static int batch_confirm(const struct kern_block_info *info);
static int batch_reserve_result(int error);
static int batch_reread(void *context);
static int batch_reload_written(int (*reload)(void *context), void *context);
static int batch_disk(int argc, char **argv);
static const char *repair_state_word(enum dp_copy_state state);
static void repair_slots(const struct dp_repair *repair);
static void repair_report(const struct dp_repair *repair, const char *disk, int offer);
static int repair_disk(int argc, char **argv);

static void
machine_device(const struct kern_block_info *info)
{
	printf("device\t%s\t%u\t%u\t%u\t%u\t%llu\t%llu\n",
	    info->name, info->device, info->parent_device, info->flags,
	    info->sector_size, (unsigned long long)info->sector_count,
	    (unsigned long long)info->parent_offset);
}

static int fd_read(void *context, uint64_t offset, void *data, size_t size)
{
	int fd = *(int *)context;
	ssize_t n;
	do { n = pread(fd, data, size, (off_t)offset); } while (n < 0 && errno == EINTR);
	return n < 0 ? errno : (size_t)n == size ? 0 : EIO;
}
static int fd_write(void *context, uint64_t offset, const void *data, size_t size)
{
	int fd = *(int *)context;
	ssize_t n;
	/* A short write may be partial publication: never silently retry it. */
	do { n = pwrite(fd, data, size, (off_t)offset); } while (n < 0 && errno == EINTR);
	return n < 0 ? errno : (size_t)n == size ? 0 : EIO;
}
static int fd_flush(void *context)
{ return fsync(*(int *)context) < 0 ? errno : 0; }

static int query(int fd, struct kern_block_info *info)
{
	memset(info, 0, sizeof(*info));
	info->version = KERN_BLOCK_VERSION; info->struct_size = sizeof(*info);
	return ioctl(fd, BLKGETINFO, info) < 0 ? errno : 0;
}

static int device_open(const char *operand, int writable, int *fd,
	struct kern_block_info *info)
{
	char path[64];
	struct stat st;
	const char *name = !strncmp(operand, "/dev/", 5) ? operand + 5 : operand;
	int error;
	if (!*name || strlen(name) >= KERN_BLOCK_NAME_MAX || strchr(name, '/')) return EINVAL;
	snprintf(path, sizeof(path), "/dev/%s", name);
	*fd = open(path, writable ? O_RDWR : O_RDONLY);
	if (*fd < 0) return errno;
	if (fstat(*fd, &st) < 0) error = errno;
	else if (!S_ISBLK(st.st_mode)) error = EINVAL;
	else error = query(*fd, info);
	if (!error && (info->parent_device || (info->flags & KERN_BLOCK_PARTITION))) error = EINVAL;
	if (!error && writable && (info->flags & KERN_BLOCK_READ_ONLY)) error = EROFS;
	if (error) { close(*fd); *fd = -1; }
	return error;
}

static void help(void)
{
	puts("usage: diskpart [list | show DISK | reload DISK | help]");
	puts("       diskpart --machine [list | show DISK]");
	puts("       diskpart add DISK SLOT START COUNT TYPE [PARTUUID [NAME]]");
	puts("       diskpart delete DISK SLOT");
	puts("       diskpart init DISK DISKUUID [START COUNT TYPE PARTUUID NAME]...");
	puts("       diskpart batch DISK OPERATION...");
	puts("       diskpart repair DISK [from primary|backup]");
	puts("repair: from names the copy that is kept; without it nothing is written.");
	puts("OPERATION: add SLOT START COUNT TYPE PARTUUID NAME | delete SLOT |");
	puts("           delete-exact SLOT START COUNT PARTUUID |");
	puts("           set SLOT TYPE PARTUUID NAME ATTRIBUTES (GPT only, one write).");
	puts("SLOT is one-based; START/COUNT are decimal logical sectors.");
	puts("TYPE: GPT GUID (PARTUUID required), or hexadecimal primary-MBR type.");
	puts("Edits require interactive device-identity confirmation. No force mode.");
	puts("init replaces the whole disk's partition map with GPT (at most 16 groups).");
	puts("init reserves the disk until close; requires exact ERASE device identity.");
	puts("add/delete require existing matching GPT or primary MBR; no format/resize/move.");
	puts("Extended MBR is displayed as a container; EBR chains are unsupported.");
	puts("GPT writes require 128-byte entries, 92-byte headers, and <=16 active slots.");
	puts("A mounted partition, even unchanged/read-only, prevents whole-disk reload.");
	puts("Write success and reload success differ; a busy disk requires reboot.");
}

static int list(void)
{
	DIR *dir = opendir("/dev");
	struct dirent *entry;
	int errors = 0;
	if (!dir) return errno;
	if (!machine_output)
		puts("DEVICE       REGISTRATION  SECTOR-SIZE  SECTORS  FLAGS");
	while ((entry = readdir(dir)) != NULL) {
		char path[64];
		struct stat st;
		struct kern_block_info info;
		int fd, error;
		if (strlen(entry->d_name) >= KERN_BLOCK_NAME_MAX) continue;
		snprintf(path, sizeof(path), "/dev/%.*s", (int)KERN_BLOCK_NAME_MAX - 1, entry->d_name);
		if (stat(path, &st) < 0 || !S_ISBLK(st.st_mode)) continue;
		fd = open(path, O_RDONLY);
		error = fd < 0 ? errno : query(fd, &info);
		if (fd >= 0 && close(fd) < 0 && error == 0) error = errno;
		if (error) { fprintf(stderr, "diskpart: %s: %s\n", path, strerror(error)); errors = error; continue; }
		if (machine_output) {
			machine_device(&info);
			continue;
		}
		if (info.flags & KERN_BLOCK_PARTITION) continue;
		printf("%s %u %u %llu %s\n", info.name, info.device, info.sector_size,
		    (unsigned long long)info.sector_count,
		    info.flags & KERN_BLOCK_READ_ONLY ? "ro" : "rw");
	}
	closedir(dir);
	if (fflush(stdout) != 0 && !errors) errors = EIO;
	if (ferror(stdout) && !errors) errors = EIO;
	return errors;
}

static void show(const struct dp_table *t)
{
	const char *kind;

	printf("%s %s table%s%s; %u active partitions (kernel mapping may differ)\n",
	    t->changed ? "Proposed" : "On-disk", t->format == DP_GPT ? "GPT" : "MBR",
	    t->restrictions & DP_DEGRADED ? " [degraded; editing refused]" : "",
	    t->restrictions & DP_UNSUPPORTED ? " [unsupported for editing]" : "", t->count);
	for (unsigned i = 0; i < t->count; i++) {
		const struct dp_part *p = &t->parts[i];

		/* Names the partition's type for the listing. */
		kind = type_name_of(p->type);
		printf("%u start=%llu count=%llu type=%s kind=%s uuid=%s name=%s\n", p->slot,
		    (unsigned long long)p->start, (unsigned long long)p->count, p->type,
		    kind, p->uuid, p->name);
	}
}

/* Describe the table and exact metadata spans without printing label text. */
static void
show_machine(const struct dp_table *table, const struct kern_block_info *info)
{
	const struct dp_part *part;
	const struct dp_copy *copy;
	uint64_t bytes;
	unsigned i;

	machine_device(info);
	printf("table\t%s\t%u\t%u\n",
	    table->format == DP_GPT ? "gpt" : "mbr", table->restrictions, table->count);
	printf("range\t0\t%u\n", info->sector_size);
	if (table->format == DP_GPT) {
		for (i = 0; i < 2; i++) {
			copy = &table->copy[i];
			if (copy->header == NULL || copy->entries == NULL)
				continue;
			bytes = ((uint64_t)copy->bytes + info->sector_size - 1U) /
			    info->sector_size * info->sector_size;
			printf("range\t%llu\t%u\n",
			    (unsigned long long)(copy->lba * info->sector_size), info->sector_size);
			printf("range\t%llu\t%llu\n",
			    (unsigned long long)(copy->table_lba * info->sector_size),
			    (unsigned long long)bytes);
		}
	}
	for (i = 0; i < table->count; i++) {
		part = &table->parts[i];
		printf("partition\t%u\t%llu\t%llu\t%s\t%s\t%llu\n",
		    part->slot, (unsigned long long)part->start,
		    (unsigned long long)part->count, part->type, part->uuid,
		    (unsigned long long)part->attributes);
	}
}

static int decimal(const char *s, uint64_t *value)
{
	uint64_t n = 0;
	if (!s || !*s) return EINVAL;
	while (*s) {
		unsigned v = (unsigned char)*s++ - '0';
		if (v > 9 || n > (UINT64_MAX - v) / 10) return EINVAL;
		n = n * 10 + v;
	}
	*value = n; return 0;
}

/* Refuse editing against a stale live mapping. In particular an addition
 * cannot overlap an old root extent merely because disk bytes were changed
 * earlier and that change has not been accepted by the kernel. */
static int live_extents_match(const struct kern_block_info *parent,
	const struct dp_table *t)
{
	DIR *dir = opendir("/dev");
	struct dirent *entry;
	int error = 0;
	if (!dir) return errno;
	while (!error && (entry = readdir(dir)) != NULL) {
		char path[64];
		struct stat st;
		struct kern_block_info child;
		int fd, found = 0;
		if (strlen(entry->d_name) >= KERN_BLOCK_NAME_MAX) continue;
		snprintf(path, sizeof(path), "/dev/%.*s", (int)KERN_BLOCK_NAME_MAX - 1, entry->d_name);
		if (stat(path, &st) < 0 || !S_ISBLK(st.st_mode)) continue;
		fd = open(path, O_RDONLY);
		error = fd < 0 ? errno : query(fd, &child);
		if (fd >= 0) close(fd);
		if (error || child.parent_device != parent->device) continue;
		for (unsigned i = 0; i < t->count; i++)
			if (child.parent_offset == t->parts[i].start && child.sector_count == t->parts[i].count)
				found = 1;
		if (!found) error = EBUSY;
	}
	closedir(dir); return error;
}

/* Replaces the complete partition map under one file-description reservation. */
static int
initialize_disk(int argc, char **argv)
{
	struct kern_block_info info;
	struct dp_table table = {0};
	struct dp_io io;
	uint8_t guid[16];
	uint64_t start;
	uint64_t count;
	char expected[80];
	char answer[96];
	size_t length;
	int fd = -1;
	int error = 0;
	int status = 1;
	int started = 0;
	int index;

	/* Refuse incomplete groups and invalid numbers before opening a device. */
	if (argc < 4 || argc > 84 || (argc - 4) % 5 != 0) {
		help();
		return 2;
	}
	if (dp_guid_parse(argv[3], guid) != 0) {
		help();
		return 2;
	}
	for (index = 4; index < argc; index += 5) {
		if (decimal(argv[index], &start) != 0 ||
		    decimal(argv[index + 1], &count) != 0 || count == 0 ||
		    dp_guid_parse(argv[index + 2], guid) != 0 ||
		    dp_guid_parse(argv[index + 3], guid) != 0) {
			help();
			return 2;
		}
	}
	error = device_open(argv[2], 1, &fd, &info);
	if (error != 0)
		goto out;
	if (ioctl(fd, BLKRESERVE, &info) < 0) {
		error = errno;
		goto out;
	}
	io = (struct dp_io){ &fd, info.sector_count, info.sector_size, fd_read, fd_write, fd_flush };
	error = dp_initialize_gpt(&table, &io, argv[3]);
	if (error != 0)
		goto out;
	for (index = 4; index < argc; index += 5) {
		/* The first pass established decimal syntax; geometry is checked here. */
		(void)decimal(argv[index], &start);
		(void)decimal(argv[index + 1], &count);
		error = dp_add(&table, (unsigned)(index - 4) / 5 + 1,
		    start, count, argv[index + 2], argv[index + 3], argv[index + 4]);
		if (error != 0)
			goto out;
	}

	printf("Target /dev/%s registration=%u sector-size=%u sectors=%llu\n",
	    info.name, info.device, info.sector_size, (unsigned long long)info.sector_count);
	puts("WARNING: Replace all existing partitions on this disk.");
	puts("No filesystem is formatted or data securely erased. This operation is not crash-atomic.");
	puts("Proposed complete GPT:");
	show(&table);
	snprintf(expected, sizeof(expected), "ERASE %s:%u", info.name, info.device);
	printf("Type '%s' to initialize: ", expected);
	if (fflush(stdout) != 0 || ferror(stdout)) {
		error = EIO;
		goto out;
	}
	if (fgets(answer, sizeof(answer), stdin) == NULL) {
		error = ECANCELED;
		goto out;
	}
	length = strlen(answer);
	if (length == 0 || answer[length - 1] != '\n') {
		error = ECANCELED;
		goto out;
	}
	answer[--length] = 0;
	if (length != 0 && answer[length - 1] == '\r')
		answer[--length] = 0;
	if (strcmp(answer, expected) != 0) {
		error = ECANCELED;
		goto out;
	}

	error = dp_write(&table, &started);
	if (error != 0)
		goto out;
	if (ioctl(fd, BLKREREADPART, 0) < 0) {
		error = errno;
		status = 3;
		fprintf(stderr, "diskpart: GPT written and verified, but kernel reload failed. No rollback performed.\n");
		goto out;
	}
	status = 0;

out:
	dp_free(&table);
	if (fd >= 0 && close(fd) < 0 && error == 0) {
		error = errno;
		status = 1;
	}
	if (status == 0) {
		puts("GPT initialized, flushed, verified; kernel partition devices reloaded.");
		if (fflush(stdout) != 0 || ferror(stdout)) {
			error = EIO;
			status = 1;
		}
	}
	if (error != 0) {
		fprintf(stderr, "diskpart: %s: %s. %s\n", argv[2], strerror(error),
		    started ? "Disk metadata may have changed; no rollback performed." :
		    "No partition metadata written.");
	}
	return status;
}

int main(int argc, char **argv)
{
	struct kern_block_info info;
	struct dp_table table;
	struct dp_io io;
	const char *verb;
	int is_batch, is_repair, status;
	int error = 0, fd = -1, editing, started = 0;
	uint64_t slot = 0, start = 0, count = 0;
	machine_output = 0;
	if (argc > 1 && !strcmp(argv[1], "--machine")) {
		machine_output = 1;
		argc--;
		argv++;
	}
	verb = argc < 2 ? "list" : argv[1];
	if (machine_output && strcmp(verb, "list") && strcmp(verb, "show")) {
		help();
		return 2;
	}
	if (!strcmp(verb, "help") && argc == 2) { help(); return 0; }
	if (!strcmp(verb, "list") && argc <= 2) {
		error = list();
		if (error) fprintf(stderr, "diskpart: list incomplete: %s\n", strerror(error));
		return error ? 1 : 0;
	}
	if (!strcmp(verb, "init"))
		return initialize_disk(argc, argv);

	/* Hands a look at or a repair of a GPT's two copies to the repair command. */
	is_repair = !strcmp(verb, "repair");
	if (is_repair) {
		status = repair_disk(argc, argv);

		/* Reports the repair command's exit status. */
		return status;
	}

	/* Hands a batch of edits to the batch command. */
	is_batch = !strcmp(verb, "batch");
	if (is_batch) {
		status = batch_disk(argc, argv);

		/* Reports the batch command's exit status. */
		return status;
	}
	editing = !strcmp(verb, "add") || !strcmp(verb, "delete");
	if ((!strcmp(verb, "show") || !strcmp(verb, "reload")) ? argc != 3 :
	    !strcmp(verb, "delete") ? argc != 4 :
	    !strcmp(verb, "add") ? argc < 7 || argc > 9 : 1) { help(); return 2; }
	if (editing && (decimal(argv[3], &slot) || !slot || slot > DP_MAX_SLOTS)) { help(); return 2; }
	if (!strcmp(verb, "add") && (decimal(argv[4], &start) || decimal(argv[5], &count))) { help(); return 2; }
	error = device_open(argv[2], editing, &fd, &info);
	if (error) goto done;
	if (!strcmp(verb, "reload")) {
		error = ioctl(fd, BLKREREADPART, 0) < 0 ? errno : 0;
		if (!error) puts("Kernel partition devices reloaded.");
		else if (error == EBUSY) puts("Disk busy: live devices unchanged; reboot required for an edited table.");
		goto done;
	}
	/* A preflight reload catches hidden mounts/claims for deletion, and makes
	 * idle devices current. An addition may continue on EBUSY only; the final
	 * notification remains authoritative. This does not reserve future use. */
	if (editing && ioctl(fd, BLKREREADPART, 0) < 0) {
		error = errno;
		if (error != EBUSY || !strcmp(verb, "delete")) goto done;
		error = 0;
	}
	io = (struct dp_io){ &fd, info.sector_count, info.sector_size, fd_read, fd_write, fd_flush };
	error = dp_load(&table, &io);
	if (error) goto done;
	if (machine_output) {
		show_machine(&table, &info);
		goto free_table;
	}
	printf("Target /dev/%s registration=%u sector-size=%u sectors=%llu\n", info.name,
	    info.device, info.sector_size, (unsigned long long)info.sector_count);
	show(&table);
	if (editing) {
		char expected[80], answer[96];
		error = live_extents_match(&info, &table);
		if (error) goto free_table;
		if (!strcmp(verb, "add")) {
			if (table.count >= 16) { error = ENOSPC; goto free_table; }
			error = dp_add(&table, (unsigned)slot, start, count, argv[6],
			    argc >= 8 ? argv[7] : NULL, argc >= 9 ? argv[8] : NULL);
		} else error = dp_delete(&table, (unsigned)slot);
		if (error) goto free_table;
		puts("Proposed table (no filesystem data is moved or formatted):"); show(&table);
		snprintf(expected, sizeof(expected), "WRITE %s:%u", info.name, info.device);
		printf("Single-administrator operation; not crash-atomic. Type '%s' to write: ", expected);
		fflush(stdout);
		if (!fgets(answer, sizeof(answer), stdin) || !strchr(answer, '\n')) { error = ECANCELED; goto free_table; }
		answer[strcspn(answer, "\r\n")] = 0;
		if (strcmp(answer, expected)) { error = ECANCELED; goto free_table; }
		/* Recheck after the interactive pause. Delete refuses every busy
		 * consumer, including mounts not visible in the ordinary namespace. */
		if (!strcmp(verb, "delete"))
			error = ioctl(fd, BLKREREADPART, 0) < 0 ? errno : 0;
		else error = live_extents_match(&info, &table);
		if (error) goto free_table;
		error = dp_write(&table, &started);
		if (error) {
			fprintf(stderr, "diskpart: %s\n", started ?
			    "Write/flush/verification failed; table may be partially changed. No reload attempted." :
			    "Write preflight failed; no table bytes written.");
			goto free_table;
		}
		if (ioctl(fd, BLKREREADPART, 0) < 0) {
			error = errno;
			fprintf(stderr, "diskpart: Table written and verified, but reload failed: %s.%s\n",
			    strerror(error), error == EBUSY ? " Reboot required; live devices unchanged" : " No rollback attempted");
			dp_free(&table); close(fd); return 3;
		}
		puts("Table written, flushed, verified; kernel partition devices reloaded.");
	}
free_table:
	dp_free(&table);
done:
	if (fd >= 0 && close(fd) < 0 && error == 0) error = errno;
	if (fflush(stdout) != 0 && !error) error = EIO;
	if (ferror(stdout) && !error) error = EIO;
	if (error) fprintf(stderr, "diskpart: %s: %s\n", argv[2], strerror(error));
	return error ? 1 : 0;
}

/* Names a GPT type for the human listing, or "-" for a type without a name. */
static const char *
type_name_of(
	const char *guid)
{
	size_t index;
	int differs;

	/* Looks the GUID up regardless of the case the table printed it in. */
	for (index = 0; index < sizeof(type_names) / sizeof(type_names[0]); index++) {
		differs = strcasecmp(type_names[index].guid, guid);
		if (differs == 0)
			return type_names[index].name;
	}

	/* The type has no name in the table. */
	return "-";
}

/* Reads a one-based slot number that a GPT may have. */
static int
batch_slot(
	const char *text,
	unsigned *slot)
{
	uint64_t value;
	int error;

	/* Reads the decimal number. */
	error = decimal(text, &value);
	if (error != 0)
		return EINVAL;

	/* Refuses slot 0 and a slot past the largest table. */
	if (value == 0 || value > DP_MAX_SLOTS)
		return EINVAL;

	/* Succeeded: the slot is in range. */
	*slot = (unsigned)value;
	return 0;
}

/*
 * Parses a batch's operations from the command line.
 *
 * Every number and GUID is checked here, before any device is opened, so
 * that a mistyped batch never reaches the disk.
 */
static int
batch_parse(
	int argc,
	char **argv,
	struct batch_operation *operations,
	unsigned *operation_count)
{
	struct batch_operation *operation;
	const char *word;
	uint8_t guid[16];
	int index;
	int error;
	int is_add;
	int is_delete;
	int is_delete_exact;
	int is_set;

	/* Reads the operations that follow the disk's name, one at a time. */
	*operation_count = 0;
	index = 3;
	while (index < argc) {
		/* Refuses a batch with more operations than it may carry. */
		if (*operation_count == BATCH_OPERATIONS_MAX)
			return E2BIG;
		operation = &operations[*operation_count];
		memset(operation, 0, sizeof(*operation));

		/* Takes the operation's word, its slot and the arguments its kind needs. */
		word = argv[index];
		is_add = strcmp(word, "add");
		is_delete = strcmp(word, "delete");
		is_delete_exact = strcmp(word, "delete-exact");
		is_set = strcmp(word, "set");
		if (is_add == 0) {
			/* Reads add SLOT START COUNT TYPE PARTUUID NAME. */
			if (argc - index < 7)
				return EINVAL;
			operation->kind = BATCH_ADD;
			error = batch_slot(argv[index + 1], &operation->slot);
			if (error != 0)
				return EINVAL;
			error = decimal(argv[index + 2], &operation->start);
			if (error != 0)
				return EINVAL;
			error = decimal(argv[index + 3], &operation->count);
			if (error != 0)
				return EINVAL;
			operation->type = argv[index + 4];
			operation->uuid = argv[index + 5];
			operation->name = argv[index + 6];
			index += 7;
		} else if (is_delete == 0) {
			/* Reads delete SLOT. */
			if (argc - index < 2)
				return EINVAL;
			operation->kind = BATCH_DELETE;
			error = batch_slot(argv[index + 1], &operation->slot);
			if (error != 0)
				return EINVAL;
			index += 2;
		} else if (is_delete_exact == 0) {
			/* Reads delete-exact SLOT START COUNT PARTUUID. */
			if (argc - index < 5)
				return EINVAL;

			/* The exact delete, on the slot given next. */
			operation->kind = BATCH_DELETE_EXACT;
			error = batch_slot(argv[index + 1], &operation->slot);
			if (error != 0)
				return EINVAL;

			/* Its first sector. */
			error = decimal(argv[index + 2], &operation->start);
			if (error != 0)
				return EINVAL;

			/* Its sector count. */
			error = decimal(argv[index + 3], &operation->count);
			if (error != 0)
				return EINVAL;

			/* Its PARTUUID, checked with the others below. */
			operation->uuid = argv[index + 4];
			index += 5;
		} else if (is_set == 0) {
			/* Reads set SLOT TYPE PARTUUID NAME ATTRIBUTES. */
			if (argc - index < 6)
				return EINVAL;
			operation->kind = BATCH_SET;
			error = batch_slot(argv[index + 1], &operation->slot);
			if (error != 0)
				return EINVAL;
			operation->type = argv[index + 2];
			operation->uuid = argv[index + 3];
			operation->name = argv[index + 4];
			error = decimal(argv[index + 5], &operation->attributes);
			if (error != 0)
				return EINVAL;
			index += 6;
		} else {
			/* Refuses a word that names no operation. */
			return EINVAL;
		}

		/* Refuses a type that is not a GUID, before the device is touched. */
		if (operation->kind == BATCH_ADD || operation->kind == BATCH_SET) {
			error = dp_guid_parse(operation->type, guid);
			if (error != 0)
				return EINVAL;
		}

		/* Refuses a PARTUUID that is not a GUID, which every operation but delete names. */
		if (operation->kind != BATCH_DELETE) {
			error = dp_guid_parse(operation->uuid, guid);
			if (error != 0)
				return EINVAL;
		}

		/* Refuses an empty addition, and an exact delete of an empty range. */
		if ((operation->kind == BATCH_ADD ||
		     operation->kind == BATCH_DELETE_EXACT) &&
		    operation->count == 0)
			return EINVAL;

		/* Counts the operation as taken. */
		(*operation_count)++;
	}

	/* Refuses a batch with nothing to do. */
	if (*operation_count == 0)
		return EINVAL;

	/* Succeeded: every operation is parsed. */
	return 0;
}

/*
 * Applies a batch's operations to the loaded table, in the order given.
 *
 * Only the table in memory changes; dp_write publishes it.  The result
 * must keep within the active entries a GPT write may have.
 */
static int
batch_apply(
	struct dp_table *table,
	const struct batch_operation *operations,
	unsigned operation_count)
{
	const struct batch_operation *operation;
	unsigned index;
	int error;

	/* Refuses an MBR, which the batch does not edit. */
	if (table->format != DP_GPT)
		return EOPNOTSUPP;

	/* Changes the table one operation at a time, stopping at a refusal. */
	for (index = 0; index < operation_count; index++) {
		operation = &operations[index];

		/* Hands the operation to the codec that its kind names. */
		switch (operation->kind) {
		case BATCH_ADD:
			error = dp_add(table, operation->slot, operation->start,
			    operation->count, operation->type, operation->uuid,
			    operation->name);
			break;
		case BATCH_DELETE:
			error = dp_delete(table, operation->slot);
			break;
		case BATCH_DELETE_EXACT:
			error = batch_delete_exact(table, operation);
			break;
		case BATCH_SET:
			error = dp_modify(table, operation->slot, operation->type,
			    operation->uuid, operation->name, operation->attributes);
			break;
		default:
			error = EINVAL;
			break;
		}

		/* Reports which operation the table refused. */
		if (error != 0) {
			fprintf(stderr, "diskpart: batch operation %u refused: %s\n",
			    index + 1, strerror(error));
			return error;
		}
	}

	/* Refuses a table with more active entries than a write may hold. */
	if (table->count > BATCH_ACTIVE_MAX)
		return ENOSPC;

	/* Succeeded: the proposed table holds every operation. */
	return 0;
}

/*
 * Deletes the entry of a slot only when it is still the partition the caller
 * named: its first sector, its size and its PARTUUID, so a table that changed
 * since it was looked at loses no other partition.  Returns 0, or ESTALE when
 * no entry is in the slot or it differs.
 */
static int
batch_delete_exact(
	struct dp_table *table,
	const struct batch_operation *operation)
{
	const struct dp_part *part;
	unsigned index;
	int differs;
	int error;

	/* Finds the entry the slot holds now. */
	part = NULL;
	for (index = 0; index < table->count; index++) {
		if (table->parts[index].slot == operation->slot)
			part = &table->parts[index];
	}

	/* Refuses a slot that holds nothing. */
	if (part == NULL)
		return ESTALE;

	/* Refuses an entry whose range is not the named one. */
	if (part->start != operation->start || part->count != operation->count)
		return ESTALE;

	/* Refuses an entry whose PARTUUID is another, the case of the digits apart. */
	differs = strcasecmp(part->uuid, operation->uuid);
	if (differs != 0)
		return ESTALE;

	/* Deletes the entry, which changes only the table in memory. */
	error = dp_delete(table, operation->slot);
	if (error != 0)
		return error;

	/* Succeeded: the slot is free in the proposed table. */
	return 0;
}

/* Asks for the exact WRITE phrase of the disk the batch is about to change. */
static int
batch_confirm(
	const struct kern_block_info *info)
{
	char expected[80];
	char answer[96];
	char *ending;
	char *line;
	size_t ending_at;
	int different;
	int flushed;

	/* Shows the phrase that names this disk's registration. */
	snprintf(expected, sizeof(expected), "WRITE %s:%u", info->name, info->device);
	printf("Single-administrator operation; not crash-atomic. Type '%s' to write: ", expected);
	flushed = fflush(stdout);
	if (flushed != 0)
		return EIO;

	/* Reads one complete answer line. */
	line = fgets(answer, sizeof(answer), stdin);
	if (line == NULL)
		return ECANCELED;
	ending = strchr(answer, '\n');
	if (ending == NULL)
		return ECANCELED;
	ending_at = strcspn(answer, "\r\n");
	answer[ending_at] = '\0';

	/* Refuses any answer but the phrase itself. */
	different = strcmp(answer, expected);
	if (different != 0)
		return ECANCELED;

	/* Succeeded: the operator named this disk. */
	return 0;
}

/*
 * Judges what BLKRESERVE said.  Returns 0 to go on with the write, or the
 * errno value that refuses it.
 */
static int
batch_reserve_result(
	int error)
{
	/* A file-backed disk cannot be reserved; the compare before the write and the reload still guard it. */
	if (error == EOPNOTSUPP)
		return 0;

	/* Refused. */
	if (error != 0)
		return error;

	/* Succeeded: the disk is reserved. */
	return 0;
}

/* Asks the kernel to reread the table of the disk whose descriptor context points to. */
static int
batch_reread(
	void *context)
{
	int requested;

	/* The reload. */
	requested = ioctl(*(int *)context, BLKREREADPART, 0);
	if (requested < 0)
		return errno;

	/* Succeeded: the kernel uses the table. */
	return 0;
}

/*
 * Reloads the table a batch wrote, again a few times while the disk is busy
 * for a moment; nothing is written again.  Returns what the last try said.
 */
static int
batch_reload_written(
	int (*reload)(void *context),
	void *context)
{
	struct timespec pause;
	unsigned tries;
	int error;

	/* The reload, tried again only for a busy disk. */
	pause.tv_sec = 0;
	pause.tv_nsec = BATCH_RELOAD_PAUSE_NS;
	for (tries = 0;; tries++) {
		error = reload(context);
		if (error != EBUSY || tries + 1U >= BATCH_RELOAD_TRIES)
			break;

		/* A moment before the next try. */
		(void)nanosleep(&pause, NULL);
	}

	/* A reload that did not work is reported as its last answer. */
	if (error != 0)
		return error;

	/* Succeeded: the kernel uses the table. */
	return 0;
}

/*
 * Applies several GPT edits with one confirmation and one write.
 *
 * The disk's partitions must all be idle: the kernel must accept a reload
 * before the batch is shown and again right before it is written, so that
 * no mounted partition is changed and the new table is the one the kernel
 * uses afterwards.  The disk is then reserved until it is closed, so that no
 * partition is opened or mounted between the write and its reload.  The
 * exit status is 0 when the table is written and
 * reloaded, 3 when it is written but the reload failed, 2 for a bad
 * command line and 1 for anything else.
 */
static int
batch_disk(
	int argc,
	char **argv)
{
	struct batch_operation operations[BATCH_OPERATIONS_MAX];
	struct kern_block_info info;
	struct dp_table table;
	struct dp_table loaded_view;
	struct dp_part *loaded_parts;
	struct dp_io io;
	const char *failure;
	const char *advice;
	unsigned operation_count;
	int reloaded;
	int reserved;
	int loaded;
	int started;
	int closed;
	int flushed;
	int error;
	int fd;

	/* Starts with no copy of the table's extents. */
	loaded_parts = NULL;

	/* Refuses a malformed batch before any device is opened. */
	if (argc < 4) {
		help();
		return 2;
	}

	/* Reads and checks the operations before the device is opened. */
	error = batch_parse(argc, argv, operations, &operation_count);
	if (error != 0) {
		help();
		return 2;
	}

	/* Opens the whole disk for writing. */
	fd = -1;
	loaded = 0;
	started = 0;
	error = device_open(argv[2], 1, &fd, &info);
	if (error != 0)
		goto out;

	/* Requires idle partitions: the kernel must accept a reload now. */
	reloaded = ioctl(fd, BLKREREADPART, 0);
	if (reloaded < 0) {
		error = errno;
		goto out;
	}

	/* Reads the table and refuses one the kernel maps differently. */
	io.context = &fd;
	io.sectors = info.sector_count;
	io.sector_size = info.sector_size;
	io.read = fd_read;
	io.write = fd_write;
	io.flush = fd_flush;
	error = dp_load(&table, &io);
	if (error != 0)
		goto out;
	loaded = 1;
	error = live_extents_match(&info, &table);
	if (error != 0)
		goto out;

	/*
	 * Keeps the extents of the table as it was read: after the pause the
	 * kernel must still map those (a deleted entry is still mapped until
	 * the write and its reload), not the proposed table's.
	 */
	loaded_parts = calloc(table.count + 1U, sizeof(*loaded_parts));
	if (loaded_parts == NULL) {
		error = ENOMEM;
		goto out;
	}

	/* Copies the extents and makes a view of the table as it was read. */
	memcpy(loaded_parts, table.parts, table.count * sizeof(*loaded_parts));
	memset(&loaded_view, 0, sizeof(loaded_view));
	loaded_view.count = table.count;
	loaded_view.parts = loaded_parts;

	/* Shows the disk and the table as it is before the batch. */
	printf("Target /dev/%s registration=%u sector-size=%u sectors=%llu\n", info.name,
	    info.device, info.sector_size, (unsigned long long)info.sector_count);
	show(&table);

	/* Builds the proposed table and shows it. */
	error = batch_apply(&table, operations, operation_count);
	if (error != 0)
		goto out;
	puts("Proposed table (no filesystem data is moved or formatted):");
	show(&table);

	/* Asks the operator to name the disk. */
	error = batch_confirm(&info);
	if (error != 0)
		goto out;

	/* Requires idle partitions again after the interactive pause. */
	reloaded = ioctl(fd, BLKREREADPART, 0);
	if (reloaded < 0) {
		error = errno;
		goto out;
	}

	/* Requires the kernel to still map the extents that were read. */
	error = live_extents_match(&info, &loaded_view);
	if (error != 0)
		goto out;

	/*
	 * Reserves the disk until it is closed: the kernel refuses it while a
	 * partition is open or mounted, and refuses any new open afterwards.
	 * This comes after the comparison above, which opens the partitions.  A
	 * table written meanwhile is caught by the write's own compare.
	 */
	error = 0;
	reserved = ioctl(fd, BLKRESERVE, &info);
	if (reserved < 0)
		error = errno;

	/* Judges what BLKRESERVE said. */
	error = batch_reserve_result(error);
	if (error != 0)
		goto out;

	/* Writes both GPT copies and verifies them. */
	error = dp_write(&table, &started);
	if (error != 0) {
		failure = "Write preflight failed; no table bytes written.";
		if (started)
			failure = "Write/flush/verification failed; table may be partially changed. No reload attempted.";
		fprintf(stderr, "diskpart: %s\n", failure);
		goto out;
	}

	/* Makes the kernel use the new table; a failure leaves it written. */
	error = batch_reload_written(batch_reread, &fd);
	if (error != 0) {
		advice = " No rollback attempted";
		if (error == EBUSY)
			advice = " Reboot required; live devices unchanged";
		fprintf(stderr, "diskpart: Table written and verified, but reload failed: %s.%s\n",
		    strerror(error), advice);
		dp_free(&table);
		free(loaded_parts);
		close(fd);
		return 3;
	}

	/* Tells the operator the table is in use. */
	puts("Table written, flushed, verified; kernel partition devices reloaded.");

out:
	/* Releases the table, its first extents and the disk, keeping the first error. */
	if (loaded)
		dp_free(&table);
	free(loaded_parts);
	if (fd >= 0) {
		closed = close(fd);
		if (closed < 0 && error == 0)
			error = errno;
	}

	/* Flushes the output, keeping the first error. */
	flushed = fflush(stdout);
	if (flushed != 0 && error == 0)
		error = EIO;

	/* Reports a failure, and whether the disk may have changed. */
	if (error != 0) {
		fprintf(stderr, "diskpart: %s: %s\n", argv[2], strerror(error));
		return 1;
	}

	/* Succeeded: the batch is written and the kernel uses it. */
	return 0;
}

/* Says in a word what dp_inspect found of a copy. */
static const char *
repair_state_word(
	enum dp_copy_state state)
{
	/* Each state has its own words. */
	switch (state) {
	case DP_COPY_VALID:
		return "valid";
	case DP_COPY_HEADER_BAD:
		return "damaged header";
	case DP_COPY_ENTRIES_BAD:
		return "damaged entries";
	case DP_COPY_RECORDS_BAD:
		return "invalid entries";
	case DP_COPY_UNREADABLE:
		return "cannot be read";
	}

	/* A state that does not exist. */
	return "unknown";
}

/* Prints the slots in which the two valid copies' entries differ. */
static void
repair_slots(
	const struct dp_repair *repair)
{
	uint8_t empty[128];
	const uint8_t *primary;
	const uint8_t *backup;
	unsigned slots;
	unsigned slot;
	unsigned found;
	int differs;

	/* A slot past the end of one table counts as empty there. */
	memset(empty, 0, sizeof(empty));
	slots = repair->view[0].slots;
	if (repair->view[1].slots > slots)
		slots = repair->view[1].slots;

	/* Names each slot whose 128 bytes are not the same in both. */
	found = 0;
	for (slot = 0; slot < slots; slot++) {
		primary = empty;
		if (slot < repair->view[0].slots)
			primary = repair->view[0].edited + (size_t)slot * 128U;
		backup = empty;
		if (slot < repair->view[1].slots)
			backup = repair->view[1].edited + (size_t)slot * 128U;
		differs = memcmp(primary, backup, 128);
		if (differs != 0) {
			if (found == 0)
				printf("Partition entries differ in slot(s):");
			printf(" %u", slot + 1);
			found++;
		}
	}

	/* Ends the line, or says that only the headers differ. */
	if (found != 0)
		printf("\n");
	else
		puts("No partition entry differs; the headers do.");
}

/*
 * Prints what the two copies are and what may be done about them.  offer adds
 * the commands to type next, for a look that writes nothing.
 */
static void
repair_report(
	const struct dp_repair *repair,
	const char *disk,
	int offer)
{
	const struct dp_table *view;
	const char *word;
	char guid[37];
	uint64_t lba;
	unsigned index;

	/* Each copy: where it lies, its state and, when valid, its table. */
	for (index = 0; index < 2; index++) {
		view = &repair->view[index];
		lba = 1;
		if (index == 1)
			lba = view->io.sectors - 1;
		word = repair_state_word(repair->state[index]);
		printf("%s copy (sector %llu): %s", index == 0 ? "Primary" : "Backup",
		    (unsigned long long)lba, word);
		if (repair->state[index] == DP_COPY_UNREADABLE)
			printf(" (%s)", strerror(repair->read_error[index]));
		printf("\n");

		/* A valid copy shows its disk GUID and its partitions. */
		if (repair->state[index] == DP_COPY_VALID) {
			dp_guid_text(view->copy[index].header + 56, guid);
			printf("Disk GUID: %s\n", guid);
			show(view);
		}
	}

	/* What the two copies mean together. */
	switch (repair->verdict) {
	case DP_REPAIR_SAME:
		puts("The two copies agree; there is nothing to repair.");
		break;
	case DP_REPAIR_ONE:
		/* The valid copy is the only one that can be kept. */
		index = 0;
		if (repair->state[0] != DP_COPY_VALID)
			index = 1;
		printf("Only the %s copy is valid.\n", index == 0 ? "primary" : "backup");
		if (offer) {
			puts("\"from\" names the copy that is kept; the other is rewritten from it:");
			printf("  diskpart repair %s from %s\n", disk, index == 0 ? "primary" : "backup");
		}
		break;
	case DP_REPAIR_DIFFERENT:
		puts("Both copies are valid and differ.");
		repair_slots(repair);
		puts("diskpart and the installer write the backup copy first, so after a write that stopped part way the backup is the newer one.");
		if (offer) {
			puts("\"from\" names the copy that is kept; the other is replaced:");
			printf("  diskpart repair %s from primary\n", disk);
			printf("  diskpart repair %s from backup\n", disk);
		}
		break;
	case DP_REPAIR_REFUSED:
		/* The caller prints the reason with the refusal. */
		break;
	}
}

/*
 * Shows the two copies of a disk's GPT, or rewrites one from the other.
 *
 * Without "from" the disk is opened for reading only and nothing is written.
 * With it the disk is reserved until it is closed, and only the copy that is
 * not named is written, after the operator has named the disk.  The exit
 * status is 0 when the copies agree or the repair is done, 1 for a refusal or
 * a failure, 2 for a bad command line, 3 when the copy is written and verified
 * but the kernel did not reread the table, and 4 when a repairable difference
 * was found and nothing was written.
 */
static int
repair_disk(
	int argc,
	char **argv)
{
	struct kern_block_info info;
	struct dp_repair repair;
	struct dp_table loaded;
	struct dp_io io;
	const char *busy;
	uint64_t blocks;
	uint64_t first;
	uint64_t last;
	unsigned source;
	unsigned count;
	int writing;
	int looked;
	int started;
	int reserved;
	int differs;
	int closed;
	int flushed;
	int status;
	int error;
	int fd;

	/* Takes "repair DISK" or "repair DISK from primary|backup". */
	if (argc != 3 && argc != 5) {
		help();
		return 2;
	}
	writing = 0;
	source = 0;
	if (argc == 5) {
		writing = 1;
		differs = strcmp(argv[3], "from");
		if (differs != 0) {
			help();
			return 2;
		}

		/* The word after "from" is the copy that is kept. */
		differs = strcmp(argv[4], "primary");
		if (differs != 0) {
			source = 1;
			differs = strcmp(argv[4], "backup");
			if (differs != 0) {
				help();
				return 2;
			}
		}
	}

	/* Opens the whole disk, for writing only when "from" was given. */
	fd = -1;
	looked = 0;
	started = 0;
	status = 1;
	busy = "";
	memset(&repair, 0, sizeof(repair));
	error = device_open(argv[2], writing, &fd, &info);
	if (error != 0)
		goto out;

	/*
	 * Reserves a disk that will be written before it is read, so nothing
	 * else changes it until it is closed.  A disk that cannot be reserved is
	 * not written.
	 */
	if (writing) {
		reserved = ioctl(fd, BLKRESERVE, &info);
		if (reserved < 0) {
			error = errno;
			busy = " The disk is in use. Unmount its partitions, or start from another medium.";
			goto out;
		}
	}

	/* Looks at both copies, without a way to write when nothing will be written. */
	io.context = &fd;
	io.sectors = info.sector_count;
	io.sector_size = info.sector_size;
	io.read = fd_read;
	io.write = NULL;
	io.flush = NULL;
	if (writing) {
		io.write = fd_write;
		io.flush = fd_flush;
	}
	error = dp_inspect(&repair, &io);
	if (error != 0)
		goto out;
	looked = 1;

	/* A look, or a repair that can go on, shows what it found. */
	if (!writing || repair.verdict != DP_REPAIR_REFUSED) {
		printf("Target /dev/%s registration=%u sector-size=%u sectors=%llu\n", info.name,
		    info.device, info.sector_size, (unsigned long long)info.sector_count);
		repair_report(&repair, argv[2], !writing);
	}

	/* A refusal ends the command without a write. */
	if (repair.verdict == DP_REPAIR_REFUSED) {
		fprintf(stderr, "diskpart: %s\n", repair.reason);
		error = repair.refusal;
		goto out;
	}

	/* Copies that agree need nothing, whether or not "from" was given. */
	if (repair.verdict == DP_REPAIR_SAME) {
		status = 0;
		goto out;
	}

	/* A look stops here, saying that a repair is possible. */
	if (!writing) {
		status = 4;
		goto out;
	}

	/* Refuses to keep a copy that is not valid. */
	if (repair.state[source] != DP_COPY_VALID) {
		fprintf(stderr, "diskpart: The copy named by \"from\" is not valid.\n");
		error = EINVAL;
		goto out;
	}

	/* Says which sectors will be written, and which will not. */
	blocks = repair.view[source].copy[source].bytes / info.sector_size;
	first = 1;
	last = 1 + blocks;
	if (source == 0) {
		first = info.sector_count - 1 - blocks;
		last = info.sector_count - 1;
	}
	printf("This writes the %s copy (sectors %llu to %llu) from the %s copy. The %s copy, the protective MBR and all partition data are not written.\n",
	    source == 0 ? "BACKUP" : "PRIMARY", (unsigned long long)first, (unsigned long long)last,
	    source == 0 ? "primary" : "backup", source == 0 ? "primary" : "backup");
	if (repair.verdict == DP_REPAIR_DIFFERENT)
		puts("The other copy is replaced and cannot be brought back.");

	/* Asks the operator to name the disk. */
	error = batch_confirm(&info);
	if (error != 0)
		goto out;

	/* Writes the other copy and reads it back. */
	count = repair.view[source].count;
	error = dp_repair_write(&repair, source, &started);
	if (error != 0) {
		if (started)
			fprintf(stderr, "diskpart: Write/flush/verification failed. The copy the repair reads from is unchanged; run the repair again.\n");
		else
			fprintf(stderr, "diskpart: Write preflight failed; no table bytes written.\n");
		goto out;
	}

	/* The whole table must now load, unrestricted, with the kept copy's partitions. */
	error = dp_load(&loaded, &io);
	if (error == 0) {
		if (loaded.restrictions != 0 || loaded.count != count)
			error = EIO;
		dp_free(&loaded);
	}
	if (error != 0) {
		fprintf(stderr, "diskpart: The repaired table does not load. The copy the repair reads from is unchanged; run the repair again.\n");
		goto out;
	}

	/* Makes the kernel use the repaired table; a failure leaves it written. */
	error = batch_reload_written(batch_reread, &fd);
	if (error != 0) {
		fprintf(stderr, "diskpart: Copy repaired and verified, but reload failed: %s. Reboot required.\n",
		    strerror(error));
		dp_repair_free(&repair);
		close(fd);
		return 3;
	}

	/* Tells the operator the table is in use. */
	puts("Copy repaired, flushed, verified; kernel partition devices reloaded.");
	status = 0;

out:
	/* Releases the copies and the disk, keeping the first error. */
	if (looked)
		dp_repair_free(&repair);
	if (fd >= 0) {
		closed = close(fd);
		if (closed < 0 && error == 0)
			error = errno;
	}

	/* Flushes the output, keeping the first error. */
	flushed = fflush(stdout);
	if (flushed != 0 && error == 0)
		error = EIO;

	/* Reports a failure. */
	if (error != 0) {
		fprintf(stderr, "diskpart: %s: %s.%s\n", argv[2], strerror(error), busy);
		return 1;
	}

	/* Succeeded: the status says what was found or done. */
	return status;
}
