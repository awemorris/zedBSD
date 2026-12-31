/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for what the UEFI loader's boot menu asks of the firmware:
 * bootloader/uefi/menu-keys.c, menu-files.c, menu-firmware.c and menu-save.c.
 *
 * The firmware is made here: a volume of files in memory, a table of
 * variables, a queue of keys, a record of every call and a way to make the
 * n-th call of the volume fail.  Build and run with
 * tests/uefi-menu-firmware-host-test.sh.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bootloader/common/boot-files.h"
#include "bootloader/common/boot-override.h"
#include "bootloader/uefi/menu-files.h"
#include "bootloader/uefi/menu-firmware.h"
#include "bootloader/uefi/menu-keys.h"
#include "bootloader/uefi/menu-save.h"

/* The sizes of the fake volume. */
#define FAKE_NODES 32
#define FAKE_DATA 8192
#define FAKE_NAME 700
#define FAKE_HANDLES 16
#define FAKE_LOG 64
#define FAKE_LINE 80
#define FAKE_VARIABLES 8
#define FAKE_KEYS 64

/* The warning a Delete that could not delete reports. */
#define FAKE_WARN_DELETE ((EFI_STATUS)2)

/* One file or directory of the fake volume. */
struct fake_node {
	int exists;
	int directory;
	CHAR16 name[FAKE_NAME];
	uint8_t data[FAKE_DATA];
	UINT64 size;
	EFI_TIME modified;
};

/* One open file of the fake volume; the protocol comes first. */
struct fake_handle {
	EFI_FILE_PROTOCOL protocol;
	int open;
	int node;
	UINT64 position;
	UINT64 mode;
};

/* One firmware variable. */
struct fake_variable {
	int exists;
	CHAR16 name[64];
	EFI_GUID guid;
	UINT32 attributes;
	uint8_t data[64];
	UINTN size;
};

/* The checks that failed and the checks made. */
static int failures;
static int checks;

/* The volume. */
static struct fake_node nodes[FAKE_NODES];
static struct fake_handle handles[FAKE_HANDLES];
static struct fake_handle root_handle;
static int junk_before;
static UINT64 free_space;
static UINT32 cluster_size;
static BOOLEAN read_only;

/* The record of the volume's calls, and how many times each kind was forbidden. */
static char log_lines[FAKE_LOG][FAKE_LINE];
static int log_count;
static int violations;

/* The faults. */
static int call_number;
static int fail_at;
static EFI_STATUS fail_code;
static int fail_deletes;
static int delete_warns;
static int write_half;
static int write_zero;
static int write_extra;
static long corrupt_offset;
static UINTN read_limit;
static int read_over;
static int read_short;

/* The variables. */
static struct fake_variable variables[FAKE_VARIABLES];
static int set_fails;
static int get_fails;
static int corrupt_readback;
static int variable_calls;
static int variable_fail_at;
static int variable_sets;

/* The reset and the watchdog. */
static int reset_calls;
static int reset_type;
static int watchdog_calls;
static UINTN watchdog_timeout;
static UINT64 watchdog_code;
static UINTN watchdog_size;
static CHAR16 *watchdog_data;

/* The keys. */
static EFI_KEY_DATA key_queue[FAKE_KEYS];
static int key_count;
static int key_next;
static int key_reads;
static UINT32 idle_state;
static EFI_STATUS key_error;
static EFI_INPUT_KEY plain_queue[FAKE_KEYS];
static int plain_count;
static int plain_next;

/* The list the scans fill; it is large. */
static struct zbl_boot_list list;

static void check(int good, const char *what);
static void widen(CHAR16 *to, const char *from);
static void narrow(char *to, const CHAR16 *from, size_t capacity);
static void reset_volume(void);
static struct fake_node *add_file(const char *name, const void *data, UINT64 size);
static struct fake_node *find_node(const char *name);
static void record(const char *what);
static int fault(void);
static int open_handles(void);
static void install(struct fake_handle *handle, int node, UINT64 mode);
static EFI_STATUS EFIAPI fake_open(EFI_FILE_PROTOCOL *self, EFI_FILE_PROTOCOL **out, const CHAR16 *path, UINT64 mode, UINT64 attributes);
static EFI_STATUS EFIAPI fake_close(EFI_FILE_PROTOCOL *self);
static EFI_STATUS EFIAPI fake_delete(EFI_FILE_PROTOCOL *self);
static EFI_STATUS EFIAPI fake_read(EFI_FILE_PROTOCOL *self, UINTN *size, void *buffer);
static EFI_STATUS EFIAPI fake_write(EFI_FILE_PROTOCOL *self, UINTN *size, void *buffer);
static EFI_STATUS EFIAPI fake_set_position(EFI_FILE_PROTOCOL *self, UINT64 position);
static EFI_STATUS EFIAPI fake_get_info(EFI_FILE_PROTOCOL *self, const EFI_GUID *guid, UINTN *size, void *buffer);
static EFI_STATUS EFIAPI fake_flush(EFI_FILE_PROTOCOL *self);
static EFI_STATUS EFIAPI fake_get_variable(CHAR16 *name, const EFI_GUID *guid, UINT32 *attributes, UINTN *size, void *data);
static EFI_STATUS EFIAPI fake_set_variable(CHAR16 *name, const EFI_GUID *guid, UINT32 attributes, UINTN size, const void *data);
static void EFIAPI fake_reset(int type, EFI_STATUS status, UINTN size, void *data);
static EFI_STATUS EFIAPI fake_watchdog(UINTN timeout, UINT64 code, UINTN size, CHAR16 *data);
static EFI_STATUS EFIAPI fake_read_key_ex(struct efi_simple_text_input_ex_protocol *self, EFI_KEY_DATA *data);
static EFI_STATUS EFIAPI fake_read_key(struct efi_simple_text_input_protocol *self, EFI_INPUT_KEY *key);
static struct fake_variable *find_variable(const CHAR16 *name, const EFI_GUID *guid);
static void put_variable(const char *name, const EFI_GUID *guid, const void *data, UINTN size);
static void push_key(uint16_t scan, CHAR16 character, UINT32 state);
static void reset_keys(void);
static void add_others(void);
static int others_unchanged(void);
static void fill_body(uint8_t *body, size_t size);
static void test_keys(void);
static void test_plain_keys(void);
static void test_list(void);
static void test_read(void);
static void test_room(void);
static void test_write(void);
static void test_write_faults(void);
static void test_remove(void);
static void test_variables(void);
static void test_reset_and_watchdog(void);
static void test_save_refusals(void);
static void test_save_trial(void);
static void test_save_faults(void);

/* The GUID of the try variable, as the specification's text form says it. */
static const EFI_GUID try_guid = {
	0x7a656442U, 0x5344U, 0x4b65U,
	{ 0x72U, 0x6eU, 0x65U, 0x6cU, 0x30U, 0x31U, 0x00U, 0x01U }
};

int
main(void)
{
	test_keys();
	test_plain_keys();
	test_list();
	test_read();
	test_room();
	test_write();
	test_write_faults();
	test_remove();
	test_variables();
	test_reset_and_watchdog();
	test_save_refusals();
	test_save_trial();
	test_save_faults();

	/* Nothing may ever have been opened for writing but the trial. */
	check(violations == 0, "no write to another file");

	printf("%d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Counts a check and prints it when it fails. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAILED: %s\n", what);
}

/* Writes an ASCII name as the firmware's characters. */
static void
widen(
	CHAR16 *to,
	const char *from)
{
	size_t index;

	for (index = 0; from[index] != '\0'; index++)
		to[index] = (CHAR16)(unsigned char)from[index];
	to[index] = 0;
}

/* Writes the firmware's characters back as ASCII for comparing. */
static void
narrow(
	char *to,
	const CHAR16 *from,
	size_t capacity)
{
	size_t index;

	for (index = 0; from[index] != 0 && index + 1 < capacity; index++)
		to[index] = (char)from[index];
	to[index] = '\0';
}

/* Empties the volume, the record and the faults. */
static void
reset_volume(void)
{
	memset(nodes, 0, sizeof(nodes));
	memset(handles, 0, sizeof(handles));
	install(&root_handle, -1, EFI_FILE_MODE_READ);
	junk_before = 0;
	free_space = 1024U * 1024U;
	cluster_size = 512U;
	read_only = 0;
	log_count = 0;
	call_number = 0;
	fail_at = 0;
	fail_code = EFI_DEVICE_ERROR;
	fail_deletes = 0;
	delete_warns = 0;
	write_half = 0;
	write_zero = 0;
	write_extra = 0;
	corrupt_offset = -1;
	read_limit = 0;
	read_over = 0;
	read_short = 0;
}

/* Puts a file on the volume. */
static struct fake_node *
add_file(
	const char *name,
	const void *data,
	UINT64 size)
{
	int index;

	for (index = 0; index < FAKE_NODES; index++) {
		if (nodes[index].exists)
			continue;
		nodes[index].exists = 1;
		nodes[index].directory = 0;
		widen(nodes[index].name, name);
		nodes[index].size = size;
		if (data != 0 && size <= FAKE_DATA)
			memcpy(nodes[index].data, data, (size_t)size);
		nodes[index].modified.Year = 2026;
		nodes[index].modified.Month = 1;
		nodes[index].modified.Day = 2;
		nodes[index].modified.Hour = 3;
		nodes[index].modified.Minute = 4;
		nodes[index].modified.Second = 5;
		nodes[index].modified.TimeZone = 2047;
		return &nodes[index];
	}
	check(0, "the fake volume is full");
	return &nodes[0];
}

/* Finds a file by name. */
static struct fake_node *
find_node(
	const char *name)
{
	char text[FAKE_NAME];
	int index;

	for (index = 0; index < FAKE_NODES; index++) {
		if (!nodes[index].exists)
			continue;
		narrow(text, nodes[index].name, sizeof(text));
		if (strcmp(text, name) == 0)
			return &nodes[index];
	}
	return 0;
}

/* Adds one line to the record of calls. */
static void
record(
	const char *what)
{
	if (log_count >= FAKE_LOG)
		return;
	snprintf(log_lines[log_count], FAKE_LINE, "%s", what);
	log_count++;
}

/* Counts a call of the volume and says whether it is the one to fail. */
static int
fault(void)
{
	call_number++;
	if (fail_at != 0 && call_number == fail_at)
		return 1;
	return 0;
}

/* Counts the files left open besides the root. */
static int
open_handles(void)
{
	int count;
	int index;

	count = 0;
	for (index = 0; index < FAKE_HANDLES; index++) {
		if (handles[index].open)
			count++;
	}
	return count;
}

/* Sets a handle's protocol and place. */
static void
install(
	struct fake_handle *handle,
	int node,
	UINT64 mode)
{
	memset(handle, 0, sizeof(*handle));
	handle->protocol.Open = fake_open;
	handle->protocol.Close = fake_close;
	handle->protocol.Delete = fake_delete;
	handle->protocol.Read = fake_read;
	handle->protocol.Write = fake_write;
	handle->protocol.SetPosition = fake_set_position;
	handle->protocol.GetInfo = fake_get_info;
	handle->protocol.Flush = fake_flush;
	handle->node = node;
	handle->mode = mode;
	handle->open = node >= 0;
}

static EFI_STATUS EFIAPI
fake_open(
	EFI_FILE_PROTOCOL *self,
	EFI_FILE_PROTOCOL **out,
	const CHAR16 *path,
	UINT64 mode,
	UINT64 attributes)
{
	char text[FAKE_NAME];
	char line[FAKE_LINE];
	const char *kind;
	struct fake_node *node;
	int index;

	(void)self;
	(void)attributes;
	*out = 0;
	narrow(text, path, sizeof(text));
	kind = "r";
	if ((mode & EFI_FILE_MODE_WRITE) != 0)
		kind = "rw";
	if ((mode & EFI_FILE_MODE_CREATE) != 0)
		kind = "crw";
	snprintf(line, sizeof(line), "open %.40s %s", text, kind);
	record(line);
	if ((mode & EFI_FILE_MODE_WRITE) != 0 && strcmp(text, "\\zedtry.cfg") != 0)
		violations++;
	if (fault())
		return fail_code;

	/* Takes the name after the leading backslash. */
	if (text[0] != '\\')
		return EFI_INVALID_PARAMETER;
	node = find_node(text + 1);
	if (node == 0) {
		if ((mode & EFI_FILE_MODE_CREATE) == 0)
			return EFI_NOT_FOUND;
		node = add_file(text + 1, 0, 0);
	}
	for (index = 0; index < FAKE_HANDLES; index++) {
		if (!handles[index].open) {
			install(&handles[index], (int)(node - nodes), mode);
			*out = &handles[index].protocol;
			return EFI_SUCCESS;
		}
	}
	return EFI_OUT_OF_RESOURCES;
}

static EFI_STATUS EFIAPI
fake_close(
	EFI_FILE_PROTOCOL *self)
{
	struct fake_handle *handle;

	handle = (struct fake_handle *)(void *)self;
	record("close");
	check(handle->open, "close of an open file");
	handle->open = 0;
	if (fault())
		return fail_code;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_delete(
	EFI_FILE_PROTOCOL *self)
{
	struct fake_handle *handle;
	char text[FAKE_NAME];

	handle = (struct fake_handle *)(void *)self;
	record("delete");
	check(handle->open, "delete of an open file");
	handle->open = 0;
	narrow(text, nodes[handle->node].name, sizeof(text));
	if (strcmp(text, "zedtry.cfg") != 0)
		violations++;
	if (fault())
		return fail_code;
	if (fail_deletes)
		return EFI_DEVICE_ERROR;
	if (delete_warns)
		return FAKE_WARN_DELETE;
	nodes[handle->node].exists = 0;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_read(
	EFI_FILE_PROTOCOL *self,
	UINTN *size,
	void *buffer)
{
	struct fake_handle *handle;
	struct fake_node *node;
	struct fake_node junk;
	EFI_FILE_INFO *info;
	char line[FAKE_LINE];
	char text[32];
	size_t length;
	UINTN needed;
	UINTN amount;
	int index;
	int seen;

	handle = (struct fake_handle *)(void *)self;
	snprintf(line, sizeof(line), "read %llu", (unsigned long long)*size);
	record(line);
	if (fault())
		return fail_code;

	/* A file gives its bytes. */
	if (handle->node >= 0) {
		node = &nodes[handle->node];
		amount = 0;
		if (handle->position < node->size)
			amount = (UINTN)(node->size - handle->position);
		if (read_short && node->size > 2 && handle->position >= node->size - 2)
			amount = 0;
		if (amount > *size)
			amount = *size;
		if (read_limit != 0 && amount > read_limit)
			amount = read_limit;
		memcpy(buffer, node->data + handle->position, amount);
		handle->position += amount;
		if (read_over)
			amount = *size + 1;
		*size = amount;
		return EFI_SUCCESS;
	}

	/* The root gives one entry at a time: the junk first, then the files. */
	node = 0;
	if (handle->position < (UINT64)junk_before) {
		memset(&junk, 0, sizeof(junk));
		snprintf(text, sizeof(text), "junk%llu.bin", (unsigned long long)handle->position);
		widen(junk.name, text);
		junk.size = 1;
		junk.modified.Year = 2026;
		junk.modified.Month = 1;
		junk.modified.Day = 1;
		node = &junk;
	} else {
		seen = (int)(handle->position - (UINT64)junk_before);
		for (index = 0; index < FAKE_NODES; index++) {
			if (!nodes[index].exists)
				continue;
			if (seen == 0) {
				node = &nodes[index];
				break;
			}
			seen--;
		}
	}
	if (node == 0) {
		*size = 0;
		return EFI_SUCCESS;
	}
	for (length = 0; node->name[length] != 0; length++)
		;
	needed = offsetof(EFI_FILE_INFO, FileName) + (length + 1) * sizeof(CHAR16);
	if (needed > *size) {
		*size = needed;
		return EFI_BUFFER_TOO_SMALL;
	}
	if (read_over) {
		*size = *size + 1;
		return EFI_SUCCESS;
	}
	info = buffer;
	memset(info, 0, needed);
	info->Size = needed;
	info->FileSize = node->size;
	info->ModificationTime = node->modified;
	if (node->directory)
		info->Attribute = EFI_FILE_DIRECTORY;
	memcpy(info->FileName, node->name, (length + 1) * sizeof(CHAR16));
	handle->position++;
	*size = needed;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_write(
	EFI_FILE_PROTOCOL *self,
	UINTN *size,
	void *buffer)
{
	struct fake_handle *handle;
	struct fake_node *node;
	char line[FAKE_LINE];
	UINTN amount;
	UINTN index;

	handle = (struct fake_handle *)(void *)self;
	snprintf(line, sizeof(line), "write %llu", (unsigned long long)*size);
	record(line);
	if ((handle->mode & EFI_FILE_MODE_WRITE) == 0)
		violations++;
	if (fault())
		return fail_code;
	if (write_zero) {
		*size = 0;
		return EFI_SUCCESS;
	}
	node = &nodes[handle->node];
	amount = *size;
	if (write_half && amount > 1)
		amount = (amount + 1) / 2;
	if (handle->position + amount > FAKE_DATA)
		return EFI_VOLUME_FULL;
	memcpy(node->data + handle->position, buffer, amount);
	for (index = 0; index < amount; index++) {
		if (corrupt_offset >= 0 && handle->position + index == (UINT64)corrupt_offset)
			node->data[handle->position + index] ^= 0xffU;
	}
	handle->position += amount;
	if (node->size < handle->position)
		node->size = handle->position;
	if (write_extra)
		node->size = handle->position + 1;
	*size = amount;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_set_position(
	EFI_FILE_PROTOCOL *self,
	UINT64 position)
{
	struct fake_handle *handle;

	handle = (struct fake_handle *)(void *)self;
	record("setpos");
	if (fault())
		return fail_code;
	handle->position = position;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_get_info(
	EFI_FILE_PROTOCOL *self,
	const EFI_GUID *guid,
	UINTN *size,
	void *buffer)
{
	struct fake_handle *handle;
	struct fake_node *node;
	EFI_FILE_INFO *info;
	EFI_FILE_SYSTEM_INFO *volume;
	UINTN needed;
	size_t length;

	handle = (struct fake_handle *)(void *)self;
	record("getinfo");
	if (fault())
		return fail_code;
	if (memcmp(guid, &EFI_FILE_SYSTEM_INFO_ID, sizeof(*guid)) == 0) {
		needed = offsetof(EFI_FILE_SYSTEM_INFO, VolumeLabel) + sizeof(CHAR16);
		if (needed > *size) {
			*size = needed;
			return EFI_BUFFER_TOO_SMALL;
		}
		volume = buffer;
		memset(volume, 0, needed);
		volume->Size = needed;
		volume->ReadOnly = read_only;
		volume->FreeSpace = free_space;
		volume->VolumeSize = 64U * 1024U * 1024U;
		volume->BlockSize = cluster_size;
		*size = needed;
		return EFI_SUCCESS;
	}
	node = &nodes[handle->node];
	for (length = 0; node->name[length] != 0; length++)
		;
	needed = offsetof(EFI_FILE_INFO, FileName) + (length + 1) * sizeof(CHAR16);
	if (needed > *size) {
		*size = needed;
		return EFI_BUFFER_TOO_SMALL;
	}
	info = buffer;
	memset(info, 0, needed);
	info->Size = needed;
	info->FileSize = node->size;
	info->ModificationTime = node->modified;
	if (node->directory)
		info->Attribute = EFI_FILE_DIRECTORY;
	memcpy(info->FileName, node->name, (length + 1) * sizeof(CHAR16));
	*size = needed;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_flush(
	EFI_FILE_PROTOCOL *self)
{
	(void)self;
	record("flush");
	if (fault())
		return fail_code;
	return EFI_SUCCESS;
}

/* Finds a variable by name and vendor. */
static struct fake_variable *
find_variable(
	const CHAR16 *name,
	const EFI_GUID *guid)
{
	char wanted[64];
	char held[64];
	int index;

	narrow(wanted, name, sizeof(wanted));
	for (index = 0; index < FAKE_VARIABLES; index++) {
		if (!variables[index].exists)
			continue;
		narrow(held, variables[index].name, sizeof(held));
		if (strcmp(held, wanted) != 0)
			continue;
		if (memcmp(&variables[index].guid, guid, sizeof(*guid)) != 0)
			continue;
		return &variables[index];
	}
	return 0;
}

/* Sets a variable the firmware already holds. */
static void
put_variable(
	const char *name,
	const EFI_GUID *guid,
	const void *data,
	UINTN size)
{
	int index;

	for (index = 0; index < FAKE_VARIABLES; index++) {
		if (variables[index].exists)
			continue;
		variables[index].exists = 1;
		widen(variables[index].name, name);
		variables[index].guid = *guid;
		variables[index].attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
		memcpy(variables[index].data, data, size);
		variables[index].size = size;
		return;
	}
}

static EFI_STATUS EFIAPI
fake_get_variable(
	CHAR16 *name,
	const EFI_GUID *guid,
	UINT32 *attributes,
	UINTN *size,
	void *data)
{
	struct fake_variable *variable;

	variable_calls++;
	if (variable_fail_at != 0 && variable_calls == variable_fail_at)
		return EFI_DEVICE_ERROR;
	if (get_fails)
		return EFI_DEVICE_ERROR;
	variable = find_variable(name, guid);
	if (variable == 0)
		return EFI_NOT_FOUND;
	if (*size < variable->size) {
		*size = variable->size;
		return EFI_BUFFER_TOO_SMALL;
	}
	memcpy(data, variable->data, variable->size);
	if (corrupt_readback)
		((uint8_t *)data)[0] ^= 0xffU;
	*size = variable->size;
	if (attributes != 0)
		*attributes = variable->attributes;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_set_variable(
	CHAR16 *name,
	const EFI_GUID *guid,
	UINT32 attributes,
	UINTN size,
	const void *data)
{
	struct fake_variable *variable;
	char text[64];

	variable_calls++;
	if (size != 0)
		variable_sets++;
	if (variable_fail_at != 0 && variable_calls == variable_fail_at)
		return EFI_DEVICE_ERROR;
	if (set_fails)
		return EFI_DEVICE_ERROR;
	variable = find_variable(name, guid);
	if (size == 0) {
		if (variable == 0)
			return EFI_NOT_FOUND;
		variable->exists = 0;
		return EFI_SUCCESS;
	}
	if (variable == 0) {
		narrow(text, name, sizeof(text));
		put_variable(text, guid, data, size);
		variable = find_variable(name, guid);
	}
	memcpy(variable->data, data, size);
	variable->size = size;
	variable->attributes = attributes;
	return EFI_SUCCESS;
}

static void EFIAPI
fake_reset(
	int type,
	EFI_STATUS status,
	UINTN size,
	void *data)
{
	(void)status;
	(void)size;
	(void)data;
	reset_calls++;
	reset_type = type;
}

static EFI_STATUS EFIAPI
fake_watchdog(
	UINTN timeout,
	UINT64 code,
	UINTN size,
	CHAR16 *data)
{
	watchdog_calls++;
	watchdog_timeout = timeout;
	watchdog_code = code;
	watchdog_size = size;
	watchdog_data = data;
	return EFI_DEVICE_ERROR;
}

static EFI_STATUS EFIAPI
fake_read_key_ex(
	struct efi_simple_text_input_ex_protocol *self,
	EFI_KEY_DATA *data)
{
	(void)self;
	key_reads++;
	if (key_error != EFI_SUCCESS)
		return key_error;
	if (key_next >= key_count) {
		data->KeyState.KeyShiftState = idle_state;
		return EFI_NOT_READY;
	}
	*data = key_queue[key_next];
	key_next++;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI
fake_read_key(
	struct efi_simple_text_input_protocol *self,
	EFI_INPUT_KEY *key)
{
	(void)self;
	if (plain_next >= plain_count)
		return EFI_NOT_READY;
	*key = plain_queue[plain_next];
	plain_next++;
	return EFI_SUCCESS;
}

/* Puts one key event in the extended queue. */
static void
push_key(
	uint16_t scan,
	CHAR16 character,
	UINT32 state)
{
	key_queue[key_count].Key.ScanCode = scan;
	key_queue[key_count].Key.UnicodeChar = character;
	key_queue[key_count].KeyState.KeyShiftState = state;
	key_queue[key_count].KeyState.KeyToggleState = 0;
	key_count++;
}

/* Empties the key queues. */
static void
reset_keys(void)
{
	key_count = 0;
	key_next = 0;
	key_reads = 0;
	idle_state = 0;
	key_error = EFI_SUCCESS;
	plain_count = 0;
	plain_next = 0;
}

/* The extended input's table of keys and modifiers. */
static void
test_keys(void)
{
	/* The scan code and the character the firmware reports, and what the menu gets. */
	static const struct {
		uint16_t scan;
		CHAR16 character;
		enum zbl_menu_key_kind kind;
		char returned;
	} rows[] = {
		{ 0x01, 0, ZBL_MENU_KEY_UP, 0 },
		{ 0x02, 0, ZBL_MENU_KEY_DOWN, 0 },
		{ 0x03, 0, ZBL_MENU_KEY_RIGHT, 0 },
		{ 0x04, 0, ZBL_MENU_KEY_LEFT, 0 },
		{ 0x05, 0, ZBL_MENU_KEY_HOME, 0 },
		{ 0x06, 0, ZBL_MENU_KEY_END, 0 },
		{ 0x08, 0, ZBL_MENU_KEY_DELETE, 0 },
		{ 0x09, 0, ZBL_MENU_KEY_PAGE_UP, 0 },
		{ 0x0a, 0, ZBL_MENU_KEY_PAGE_DOWN, 0 },
		{ 0x17, 0, ZBL_MENU_KEY_ESCAPE, 0 },
		{ 0x07, 0, ZBL_MENU_KEY_OTHER, 0 },
		{ 0x0b, 0, ZBL_MENU_KEY_OTHER, 0 },
		{ 0x14, 0, ZBL_MENU_KEY_OTHER, 0 },
		{ 0, 0x0d, ZBL_MENU_KEY_ENTER, 0 },
		{ 0, 0x0a, ZBL_MENU_KEY_ENTER, 0 },
		{ 0, 0x08, ZBL_MENU_KEY_BACKSPACE, 0 },
		{ 0, 0x09, ZBL_MENU_KEY_OTHER, 0 },
		{ 0, 0x7f, ZBL_MENU_KEY_BACKSPACE, 0 },
		{ 0, 0x1b, ZBL_MENU_KEY_ESCAPE, 0 },
		{ 0, 0x20, ZBL_MENU_KEY_CHARACTER, ' ' },
		{ 0, 'a', ZBL_MENU_KEY_CHARACTER, 'a' },
		{ 0, 0x7e, ZBL_MENU_KEY_CHARACTER, '~' },
		{ 0, 0x1f, ZBL_MENU_KEY_OTHER, 0 },
		{ 0, 0x80, ZBL_MENU_KEY_OTHER, 0 },
		{ 0, 0x0141, ZBL_MENU_KEY_OTHER, 0 }
	};
	EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL extended;
	EFI_SYSTEM_TABLE system;
	struct zbl_uefi_boot_keys boot_keys;
	struct zbl_uefi_menu_keys keys;
	struct zbl_menu_key key;
	char what[64];
	size_t row;
	int got;
	int index;

	memset(&extended, 0, sizeof(extended));
	memset(&system, 0, sizeof(system));
	extended.ReadKeyStrokeEx = fake_read_key_ex;
	boot_keys.input = &extended;
	boot_keys.exposed = 1;
	boot_keys.held = 0;
	zbl_uefi_menu_keys_open(&keys, &boot_keys, &system);

	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		reset_keys();
		push_key(rows[row].scan, rows[row].character, 0);
		memset(&key, 0x55, sizeof(key));
		got = zbl_uefi_menu_keys_read(&keys, &key);
		snprintf(what, sizeof(what), "key row %zu", row);
		check(got == 1, what);
		check(key.kind == rows[row].kind, what);
		check(key.character == rows[row].returned, what);
		check(key.modifiers == 0, what);
	}

	/* A control character without a meaning of its own is Control with its letter. */
	{
		static const struct {
			uint16_t character;
			char letter;
		} controls[] = {
			{ 0x01, 'a' }, { 0x03, 'c' }, { 0x15, 'u' }, { 0x19, 'y' }, { 0x1a, 'z' }
		};

		for (row = 0; row < sizeof(controls) / sizeof(controls[0]); row++) {
			reset_keys();
			push_key(0, controls[row].character, 0);
			memset(&key, 0x55, sizeof(key));
			got = zbl_uefi_menu_keys_read(&keys, &key);
			snprintf(what, sizeof(what), "control row %zu", row);
			check(got == 1 && key.kind == ZBL_MENU_KEY_CHARACTER && key.character == controls[row].letter, what);
			check(key.modifiers == ZBL_BOOT_OVERRIDE_KMSG, what);
		}
	}

	/* Shift+a arrives as the character A with the Shift modifier. */
	reset_keys();
	push_key(0, 'A', EFI_SHIFT_STATE_VALID | EFI_LEFT_SHIFT_PRESSED);
	boot_keys.held = 0;
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 1 && key.kind == ZBL_MENU_KEY_CHARACTER && key.character == 'A', "shift+a is A");
	check(key.modifiers == ZBL_BOOT_OVERRIDE_LOGIN, "shift+a carries Shift");
	check(boot_keys.held == ZBL_BOOT_OVERRIDE_LOGIN, "shift adds to held");

	/* Ctrl and Alt are carried too. */
	reset_keys();
	push_key(0x01, 0, EFI_SHIFT_STATE_VALID | EFI_RIGHT_CONTROL_PRESSED | EFI_LEFT_ALT_PRESSED);
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 1 && key.kind == ZBL_MENU_KEY_UP, "ctrl+alt+up");
	check(key.modifiers == (ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_ALT), "ctrl+alt bits");

	/* Modifiers alone are not keys; the next event is read. */
	reset_keys();
	push_key(0, 0, EFI_SHIFT_STATE_VALID | EFI_LEFT_CONTROL_PRESSED);
	push_key(0, 'b', 0);
	boot_keys.held = 0;
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 1 && key.character == 'b' && key.modifiers == 0, "a modifier alone is skipped");
	check(boot_keys.held == ZBL_BOOT_OVERRIDE_KMSG, "a modifier alone is remembered");

	/* Forty of them end one call after thirty-two reads. */
	reset_keys();
	for (index = 0; index < 40; index++)
		push_key(0, 0, EFI_SHIFT_STATE_VALID | EFI_LEFT_CONTROL_PRESSED);
	push_key(0, 'c', 0);
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 0 && key_reads == 32, "one call reads thirty-two events");
	check(key.kind == ZBL_MENU_KEY_NONE, "no key is NONE");
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 1 && key.character == 'c', "the next call goes on");

	/* An empty queue with Ctrl held adds it to held. */
	reset_keys();
	idle_state = EFI_SHIFT_STATE_VALID | EFI_LEFT_CONTROL_PRESSED;
	boot_keys.held = 0;
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 0 && key.kind == ZBL_MENU_KEY_NONE, "empty queue");
	check(boot_keys.held == ZBL_BOOT_OVERRIDE_KMSG, "held state of an empty queue");

	/* A read error is no key, and its data is not trusted. */
	reset_keys();
	key_error = EFI_DEVICE_ERROR;
	boot_keys.held = 0;
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 0 && key.kind == ZBL_MENU_KEY_NONE && boot_keys.held == 0, "read error");
}

/* The plain console input, and a firmware with neither input. */
static void
test_plain_keys(void)
{
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL plain;
	EFI_SYSTEM_TABLE system;
	struct zbl_uefi_boot_keys boot_keys;
	struct zbl_uefi_menu_keys keys;
	struct zbl_menu_key key;
	int got;

	memset(&plain, 0, sizeof(plain));
	memset(&system, 0, sizeof(system));
	plain.ReadKeyStroke = fake_read_key;
	system.ConIn = &plain;
	boot_keys.input = 0;
	boot_keys.exposed = 0;
	boot_keys.held = 0;
	zbl_uefi_menu_keys_open(&keys, &boot_keys, &system);

	reset_keys();
	plain_queue[0].ScanCode = 0;
	plain_queue[0].UnicodeChar = 0;
	plain_queue[1].ScanCode = 0x02;
	plain_queue[1].UnicodeChar = 0;
	plain_queue[2].ScanCode = 0;
	plain_queue[2].UnicodeChar = 'q';
	plain_count = 3;
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 1 && key.kind == ZBL_MENU_KEY_DOWN && key.modifiers == 0, "plain down");
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 1 && key.character == 'q' && key.modifiers == 0, "plain q");
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 0 && key.kind == ZBL_MENU_KEY_NONE, "plain empty");

	/* Neither input: never a key. */
	system.ConIn = 0;
	zbl_uefi_menu_keys_open(&keys, &boot_keys, &system);
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 0 && key.kind == ZBL_MENU_KEY_NONE, "no input");

	/* No system table at all. */
	zbl_uefi_menu_keys_open(&keys, &boot_keys, 0);
	got = zbl_uefi_menu_keys_read(&keys, &key);
	check(got == 0, "no system table");
}

/* Lists the root directory. */
static void
test_list(void)
{
	char long_name[128];
	char longest[64];
	char huge[600];
	struct fake_node *node;
	CHAR16 *tail;
	EFI_STATUS status;

	reset_volume();
	add_file("vmunix", 0, 100);
	add_file("vmunix-35", 0, 100);
	add_file("rootfs-35.img", 0, 100);
	add_file("data.img", 0, 100);
	add_file("readme.txt", 0, 100);
	node = add_file("vmunix-dir", 0, 100);
	node->directory = 1;
	node = add_file("vmunix-x", 0, 100);
	tail = node->name;
	tail[7] = 0x0141;
	memset(long_name, 'a', 70);
	memcpy(long_name, "vmunix-", 7);
	long_name[64] = '\0';
	add_file(long_name, 0, 100);
	memset(longest, 'b', 63);
	memcpy(longest, "vmunix-", 7);
	longest[63] = '\0';
	add_file(longest, 0, 100);
	add_file("vmunix-0", 0, 0);
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_SUCCESS, "list succeeds");
	check(list.count == 5, "list takes five names");
	check(list.truncated == 0, "list is whole");
	check(strcmp(list.items[0].name, "vmunix") == 0, "first is vmunix");
	check(strcmp(list.items[1].name, "vmunix-35") == 0, "second");
	check(strcmp(list.items[2].name, "rootfs-35.img") == 0, "third");
	check(strcmp(list.items[3].name, "data.img") == 0, "fourth");
	check(strcmp(list.items[4].name, longest) == 0, "a name of 63 characters is taken");
	check(list.items[0].place == ZBL_BOOT_PLACE_FAT, "the place is FAT");
	check(list.items[0].number == 0, "no inode on FAT");
	check(list.items[0].size == 100, "the size");
	check(list.items[0].kind == ZBL_BOOT_ITEM_KERNEL, "the kind");
	/* The date add_file() gives, in seconds since 1970. */
	check(list.items[0].modified == 1767323045, "an unknown time zone adds nothing");
	check(open_handles() == 0, "no file left open");

	/* The time zone's minutes are added. */
	reset_volume();
	node = add_file("vmunix", 0, 100);
	node->modified.TimeZone = 540;
	node = add_file("vmunix-35", 0, 100);
	node->modified.TimeZone = -540;
	node = add_file("data.img", 0, 100);
	node->modified.TimeZone = 1441;
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_SUCCESS && list.count == 3, "three files");
	check(list.items[0].modified == 1767323045 + 540 * 60, "540 minutes added");
	check(list.items[1].modified == 1767323045 - 540 * 60, "-540 minutes added");
	check(list.items[2].modified == 1767323045, "a zone out of range adds nothing");

	/* An error part way keeps what was found. */
	reset_volume();
	add_file("vmunix", 0, 100);
	add_file("vmunix-35", 0, 100);
	add_file("rootfs-35.img", 0, 100);
	fail_at = 4;
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_DEVICE_ERROR, "the error is reported");
	check(list.count == 2, "the earlier names stay");

	/* A firmware that reads more than asked is refused. */
	reset_volume();
	add_file("vmunix", 0, 100);
	read_over = 1;
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_DEVICE_ERROR && list.count == 0, "too much read");

	/* An entry too large for the buffer stops the scan there. */
	reset_volume();
	add_file("vmunix", 0, 100);
	add_file("vmunix-35", 0, 100);
	memset(huge, 'h', 599);
	huge[599] = '\0';
	add_file(huge, 0, 100);
	add_file("data.img", 0, 100);
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_BUFFER_TOO_SMALL && list.count == 2, "too long an entry");

	/* A name of 255 characters fits the buffer and is passed over. */
	reset_volume();
	memset(huge, 'h', 255);
	huge[255] = '\0';
	add_file(huge, 0, 100);
	add_file("data.img", 0, 100);
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_SUCCESS && list.count == 1, "255 characters pass over");

	/* The 4096th entry is read, the 4097th is not. */
	reset_volume();
	junk_before = 4095;
	add_file("vmunix", 0, 100);
	add_file("vmunix-35", 0, 100);
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_SUCCESS && list.count == 1 && list.truncated == 1, "stops at 4096 entries");
	reset_volume();
	junk_before = 4094;
	add_file("vmunix", 0, 100);
	add_file("vmunix-35", 0, 100);
	zbl_boot_list_init(&list);
	status = zbl_uefi_files_list(&root_handle.protocol, &list);
	check(status == EFI_SUCCESS && list.count == 2 && list.truncated == 0, "4096 entries are whole");
}

/* Reads one file of the configuration. */
static void
test_read(void)
{
	static const CHAR16 path[] = { '\\', 'z', 'e', 'd', 'b', 's', 'd', '.', 'c', 'f', 'g', 0 };
	const char text[] = "0123456789abcdefg";
	char buffer[32];
	struct fake_node *node;
	UINTN size;
	enum zbl_boot_file_state state;

	reset_volume();
	size = 99;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_ABSENT, "absent");

	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	fail_at = 1;
	fail_code = EFI_ACCESS_DENIED;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_UNREADABLE, "cannot open");

	/* The open, the information, then the read. */
	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	fail_at = 2;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_UNREADABLE && open_handles() == 0, "information error");
	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	fail_at = 3;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_UNREADABLE && open_handles() == 0, "read error");

	reset_volume();
	node = add_file("zedbsd.cfg", 0, 16);
	node->directory = 1;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_REJECTED && open_handles() == 0, "a directory");

	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	memset(buffer, 0, sizeof(buffer));
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_GOOD && size == 16, "exactly the capacity");
	check(memcmp(buffer, text, 16) == 0, "the bytes");
	check(open_handles() == 0, "closed");
	check(strcmp(log_lines[0], "open \\zedbsd.cfg r") == 0, "opened for reading only");

	reset_volume();
	add_file("zedbsd.cfg", text, 17);
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_REJECTED && open_handles() == 0, "one byte too large");

	reset_volume();
	add_file("zedbsd.cfg", text, 0);
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 16, &size);
	check(state == ZBL_BOOT_FILE_GOOD && size == 0, "empty file");

	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	read_limit = 5;
	memset(buffer, 0, sizeof(buffer));
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 32, &size);
	check(state == ZBL_BOOT_FILE_GOOD && size == 16 && memcmp(buffer, text, 16) == 0, "short reads");

	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	read_over = 1;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 32, &size);
	check(state == ZBL_BOOT_FILE_UNREADABLE && open_handles() == 0, "too much read");

	reset_volume();
	add_file("zedbsd.cfg", text, 16);
	read_short = 1;
	read_limit = 14;
	state = zbl_uefi_file_read(&root_handle.protocol, path, buffer, 32, &size);
	check(state == ZBL_BOOT_FILE_UNREADABLE && open_handles() == 0, "the file ends early");
}

/* The room a save needs. */
static void
test_room(void)
{
	EFI_STATUS status;
	int enough;

	/* Four clusters of 4096 bytes rounded up to 512: 16384 bytes. */
	reset_volume();
	free_space = 16384;
	enough = 7;
	status = zbl_uefi_trial_room(&root_handle.protocol, &enough);
	check(status == EFI_SUCCESS && enough == 1, "exactly enough");

	reset_volume();
	free_space = 16384 - 512;
	status = zbl_uefi_trial_room(&root_handle.protocol, &enough);
	check(status == EFI_SUCCESS && enough == 0, "one cluster short");

	reset_volume();
	read_only = 1;
	status = zbl_uefi_trial_room(&root_handle.protocol, &enough);
	check(status == EFI_SUCCESS && enough == 0, "read only");

	/* With 32 KB clusters each file takes a whole one: 131072 bytes. */
	reset_volume();
	cluster_size = 32768;
	free_space = 131072;
	status = zbl_uefi_trial_room(&root_handle.protocol, &enough);
	check(status == EFI_SUCCESS && enough == 1, "32 KB clusters enough");
	reset_volume();
	cluster_size = 32768;
	free_space = 131072 - 32768;
	status = zbl_uefi_trial_room(&root_handle.protocol, &enough);
	check(status == EFI_SUCCESS && enough == 0, "32 KB clusters short");

	reset_volume();
	fail_at = 1;
	enough = 7;
	status = zbl_uefi_trial_room(&root_handle.protocol, &enough);
	check(status == EFI_DEVICE_ERROR && enough == 0, "information error");
}

/* The other files' contents, to see that nothing changes them. */
static void
add_others(void)
{
	add_file("zedbsd.cfg", "usual\n", 6);
	add_file("zedbsd.bak", "before\n", 7);
	add_file("zedtry.ok", "mark\n", 5);
	add_file("zedonce.cfg", "once\n", 5);
}

/* Reports whether the other files are still as they were. */
static int
others_unchanged(void)
{
	static const struct {
		const char *name;
		const char *data;
		UINT64 size;
	} others[] = {
		{ "zedbsd.cfg", "usual\n", 6 },
		{ "zedbsd.bak", "before\n", 7 },
		{ "zedtry.ok", "mark\n", 5 },
		{ "zedonce.cfg", "once\n", 5 }
	};
	struct fake_node *node;
	size_t index;

	for (index = 0; index < 4; index++) {
		node = find_node(others[index].name);
		if (node == 0 || node->size != others[index].size)
			return 0;
		if (memcmp(node->data, others[index].data, (size_t)others[index].size) != 0)
			return 0;
	}
	return 1;
}

/* A body of n bytes that differ from place to place. */
static void
fill_body(
	uint8_t *body,
	size_t size)
{
	size_t index;

	for (index = 0; index < size; index++)
		body[index] = (uint8_t)(index * 7 + 3);
}

/* Writes the trial configuration. */
static void
test_write(void)
{
	/* Remove the old, create, write, flush, close, then read back in pieces of 512 bytes. */
	static const char *const with_old[] = {
		"open \\zedtry.cfg rw",
		"delete",
		"open \\zedtry.cfg crw",
		"write 1000",
		"flush",
		"close",
		"open \\zedtry.cfg r",
		"getinfo",
		"read 512",
		"read 488",
		"close"
	};
	static uint8_t body[4097];
	struct fake_node *node;
	EFI_STATUS status;
	int index;
	int same;

	fill_body(body, sizeof(body));

	reset_volume();
	add_others();
	add_file("zedtry.cfg", "old trial", 9);
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(status == EFI_SUCCESS, "write succeeds");
	node = find_node("zedtry.cfg");
	check(node != 0 && node->size == 1000 && memcmp(node->data, body, 1000) == 0, "the bytes are there");
	check(log_count == 11, "eleven calls");
	same = log_count == 11;
	for (index = 0; same && index < 11; index++) {
		if (strcmp(log_lines[index], with_old[index]) != 0)
			same = 0;
	}
	check(same, "the order of the calls");
	check(others_unchanged(), "the others are unchanged");
	check(open_handles() == 0, "no file left open");

	/* With no old trial the delete is not there. */
	reset_volume();
	add_others();
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(status == EFI_SUCCESS && log_count == 10, "ten calls without an old trial");
	check(strcmp(log_lines[1], "open \\zedtry.cfg crw") == 0, "creates next");

	/* A write that takes half at a time is finished. */
	reset_volume();
	add_others();
	write_half = 1;
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	node = find_node("zedtry.cfg");
	check(status == EFI_SUCCESS && node != 0 && node->size == 1000 && memcmp(node->data, body, 1000) == 0, "half writes");

	/* A write that takes nothing fails. */
	reset_volume();
	add_others();
	write_zero = 1;
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(EFI_ERROR(status) && find_node("zedtry.cfg") == 0 && open_handles() == 0, "no progress");

	/* A firmware that says it wrote but kept other bytes, in either piece. */
	reset_volume();
	add_others();
	corrupt_offset = 3;
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(EFI_ERROR(status) && find_node("zedtry.cfg") == 0, "a wrong first piece");
	check(open_handles() == 0 && others_unchanged(), "cleaned up");
	reset_volume();
	add_others();
	corrupt_offset = 700;
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(EFI_ERROR(status) && find_node("zedtry.cfg") == 0, "a wrong second piece");

	/* A file longer than what was written is refused. */
	reset_volume();
	add_others();
	write_extra = 1;
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(EFI_ERROR(status) && find_node("zedtry.cfg") == 0, "a wrong size");

	/* A delete that only warns is a failure; the old file then stays. */
	reset_volume();
	add_others();
	add_file("zedtry.cfg", "old trial", 9);
	delete_warns = 1;
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1000);
	check(EFI_ERROR(status), "a warning from delete fails");
	check(open_handles() == 0 && others_unchanged(), "nothing else happened");
	node = find_node("zedtry.cfg");
	check(node != 0 && node->size == 9, "the old trial was not overwritten");

	/* The sizes the writing takes. */
	reset_volume();
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 0);
	check(status == EFI_INVALID_PARAMETER && log_count == 0, "nothing to write");
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 4097);
	check(status == EFI_INVALID_PARAMETER && log_count == 0, "too much to write");
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 4096);
	node = find_node("zedtry.cfg");
	check(status == EFI_SUCCESS && node != 0 && node->size == 4096, "4096 bytes");
	status = zbl_uefi_trial_write(&root_handle.protocol, body, 1);
	node = find_node("zedtry.cfg");
	check(status == EFI_SUCCESS && node != 0 && node->size == 1, "one byte over a longer one");
}

/* Makes each call of the write fail in turn. */
static void
test_write_faults(void)
{
	static uint8_t body[1000];
	char what[64];
	EFI_STATUS status;
	int old;
	int n;
	int calls;

	fill_body(body, sizeof(body));
	for (old = 0; old < 2; old++) {
		/* Eleven calls with an old trial, ten without. */
		calls = 10 + old;
		for (n = 1; n <= calls; n++) {
			reset_volume();
			add_others();
			if (old)
				add_file("zedtry.cfg", "old trial", 9);
			fail_at = n;
			fail_code = EFI_VOLUME_FULL;
			status = zbl_uefi_trial_write(&root_handle.protocol, body, sizeof(body));
			snprintf(what, sizeof(what), "call %d fails (old %d)", n, old);
			check(status == EFI_VOLUME_FULL, what);
			check(find_node("zedtry.cfg") == 0, what);
			check(others_unchanged(), what);
			check(open_handles() == 0, what);

			/* With the delete failing too a remain is allowed, but the failure is not. */
			reset_volume();
			add_others();
			if (old)
				add_file("zedtry.cfg", "old trial", 9);
			fail_at = n;
			fail_deletes = 1;
			status = zbl_uefi_trial_write(&root_handle.protocol, body, sizeof(body));
			check(EFI_ERROR(status), what);
			check(others_unchanged() && open_handles() == 0, what);
		}
	}
}

/* Removes the trial. */
static void
test_remove(void)
{
	EFI_STATUS status;

	reset_volume();
	add_others();
	status = zbl_uefi_trial_remove(&root_handle.protocol);
	check(status == EFI_SUCCESS, "nothing to remove");

	add_file("zedtry.cfg", "trial", 5);
	status = zbl_uefi_trial_remove(&root_handle.protocol);
	check(status == EFI_SUCCESS && find_node("zedtry.cfg") == 0, "removed");
	check(others_unchanged() && open_handles() == 0, "only the trial");

	reset_volume();
	add_file("zedtry.cfg", "trial", 5);
	fail_at = 1;
	fail_code = EFI_ACCESS_DENIED;
	status = zbl_uefi_trial_remove(&root_handle.protocol);
	check(status == EFI_ACCESS_DENIED, "cannot open");

	reset_volume();
	add_file("zedtry.cfg", "trial", 5);
	delete_warns = 1;
	status = zbl_uefi_trial_remove(&root_handle.protocol);
	check(EFI_ERROR(status) && open_handles() == 0, "a warning is a failure");
}

/* The variables: the trial's mark and the way into the firmware's settings. */
static void
test_variables(void)
{
	EFI_SYSTEM_TABLE system;
	EFI_RUNTIME_SERVICES runtime;
	EFI_RUNTIME_SERVICES empty;
	struct fake_variable *variable;
	CHAR16 name[32];
	uint8_t eight[8];
	uint64_t value;
	EFI_STATUS status;
	static const uint8_t expected[8] = { 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01 };

	memset(&system, 0, sizeof(system));
	memset(&runtime, 0, sizeof(runtime));
	memset(&empty, 0, sizeof(empty));
	runtime.GetVariable = fake_get_variable;
	runtime.SetVariable = fake_set_variable;
	system.RuntimeServices = &runtime;

	memset(variables, 0, sizeof(variables));
	set_fails = 0;
	get_fails = 0;
	corrupt_readback = 0;
	status = zbl_uefi_try_variable_set(&system, 0x0102030405060708ULL);
	check(status == EFI_SUCCESS, "the mark is set");
	widen(name, "ZedbsdBootTry");
	variable = find_variable(name, &try_guid);
	check(variable != 0, "the name and the vendor");
	check(variable != 0 && variable->size == 8 && memcmp(variable->data, expected, 8) == 0, "little endian");
	check(variable != 0 && variable->attributes == (EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS), "gone at a power cycle");

	status = zbl_uefi_try_variable_clear(&system);
	check(status == EFI_SUCCESS && find_variable(name, &try_guid) == 0, "cleared");
	status = zbl_uefi_try_variable_clear(&system);
	check(status == EFI_SUCCESS, "clearing what is not there succeeds");
	set_fails = 1;
	status = zbl_uefi_try_variable_clear(&system);
	check(status == EFI_DEVICE_ERROR, "a failed clear");
	status = zbl_uefi_try_variable_set(&system, 1);
	check(status == EFI_DEVICE_ERROR, "a failed set");
	set_fails = 0;

	corrupt_readback = 1;
	status = zbl_uefi_try_variable_set(&system, 0x0102030405060708ULL);
	check(EFI_ERROR(status) && find_variable(name, &try_guid) == 0, "a wrong read back clears");
	corrupt_readback = 0;
	get_fails = 1;
	status = zbl_uefi_try_variable_set(&system, 0x0102030405060708ULL);
	check(EFI_ERROR(status) && find_variable(name, &try_guid) == 0, "an unreadable mark clears");
	get_fails = 0;

	/* The firmware's settings. */
	memset(variables, 0, sizeof(variables));
	check(zbl_uefi_settings_supported(&system) == 0, "no support variable");
	memset(eight, 0, sizeof(eight));
	put_variable("OsIndicationsSupported", &EFI_GLOBAL_VARIABLE_GUID, eight, 8);
	check(zbl_uefi_settings_supported(&system) == 0, "bit 0 clear");
	status = zbl_uefi_settings_request(&system);
	widen(name, "OsIndications");
	check(status == EFI_UNSUPPORTED && find_variable(name, &EFI_GLOBAL_VARIABLE_GUID) == 0, "refused without support");

	memset(variables, 0, sizeof(variables));
	eight[0] = 1;
	put_variable("OsIndicationsSupported", &EFI_GLOBAL_VARIABLE_GUID, eight, 4);
	check(zbl_uefi_settings_supported(&system) == 0, "a support variable of 4 bytes");

	memset(variables, 0, sizeof(variables));
	put_variable("OsIndicationsSupported", &EFI_GLOBAL_VARIABLE_GUID, eight, 8);
	check(zbl_uefi_settings_supported(&system) == 1, "bit 0 set");
	status = zbl_uefi_settings_request(&system);
	variable = find_variable(name, &EFI_GLOBAL_VARIABLE_GUID);
	value = 0;
	if (variable != 0)
		memcpy(&value, variable->data, 8);
	check(status == EFI_SUCCESS && variable != 0 && variable->size == 8 && value == 1, "asked, from none");
	check(variable != 0 && variable->attributes == (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS), "it stays across the reset");

	if (variable != 0) {
		variable->data[0] = 4;
		status = zbl_uefi_settings_request(&system);
		memcpy(&value, variable->data, 8);
		check(status == EFI_SUCCESS && value == 5, "the other bits stay");

		variable->size = 4;
		variable->data[0] = 4;
		status = zbl_uefi_settings_request(&system);
		check(EFI_ERROR(status) && variable->size == 4 && variable->data[0] == 4, "4 bytes of OsIndications stay");
		variable->size = 16;
		status = zbl_uefi_settings_request(&system);
		check(EFI_ERROR(status) && variable->size == 16, "16 bytes of OsIndications stay");
	}

	get_fails = 1;
	check(zbl_uefi_settings_supported(&system) == 0, "unreadable support");
	get_fails = 0;

	/* Tables and services that are not there. */
	system.RuntimeServices = 0;
	check(zbl_uefi_try_variable_set(&system, 1) == EFI_UNSUPPORTED, "set without runtime");
	check(zbl_uefi_try_variable_clear(&system) == EFI_UNSUPPORTED, "clear without runtime");
	check(zbl_uefi_settings_supported(&system) == 0, "settings without runtime");
	check(zbl_uefi_settings_request(&system) == EFI_UNSUPPORTED, "request without runtime");
	system.RuntimeServices = &empty;
	check(zbl_uefi_try_variable_set(&system, 1) == EFI_UNSUPPORTED, "set without services");
	check(zbl_uefi_try_variable_clear(&system) == EFI_UNSUPPORTED, "clear without services");
	check(zbl_uefi_settings_supported(&system) == 0, "settings without services");
	check(zbl_uefi_settings_request(&system) == EFI_UNSUPPORTED, "request without services");
	check(zbl_uefi_try_variable_set(0, 1) == EFI_UNSUPPORTED, "set without a table");
	check(zbl_uefi_settings_supported(0) == 0, "settings without a table");
}

/* The reset and the watchdog. */
static void
test_reset_and_watchdog(void)
{
	EFI_SYSTEM_TABLE system;
	EFI_RUNTIME_SERVICES runtime;
	EFI_BOOT_SERVICES boot;

	memset(&system, 0, sizeof(system));
	memset(&runtime, 0, sizeof(runtime));
	memset(&boot, 0, sizeof(boot));
	runtime.ResetSystem = fake_reset;
	boot.SetWatchdogTimer = fake_watchdog;
	system.RuntimeServices = &runtime;
	system.BootServices = &boot;

	reset_calls = 0;
	reset_type = -1;
	zbl_uefi_reset_system(&system, ZBL_UEFI_RESET_RESTART);
	check(reset_calls == 1 && reset_type == 0, "a restart is a cold reset");
	zbl_uefi_reset_system(&system, ZBL_UEFI_RESET_POWER_OFF);
	check(reset_calls == 2 && reset_type == 2, "power off is shutdown");

	watchdog_calls = 0;
	watchdog_timeout = 1;
	watchdog_code = 1;
	watchdog_size = 1;
	watchdog_data = (CHAR16 *)(void *)&system;
	zbl_uefi_watchdog_off(&system);
	check(watchdog_calls == 1 && watchdog_timeout == 0 && watchdog_code == 0 && watchdog_size == 0 && watchdog_data == 0, "the watchdog is set to nothing");

	/* Tables and services that are not there are not called. */
	memset(&runtime, 0, sizeof(runtime));
	memset(&boot, 0, sizeof(boot));
	zbl_uefi_reset_system(&system, ZBL_UEFI_RESET_RESTART);
	zbl_uefi_watchdog_off(&system);
	system.RuntimeServices = 0;
	system.BootServices = 0;
	zbl_uefi_reset_system(&system, ZBL_UEFI_RESET_RESTART);
	zbl_uefi_watchdog_off(&system);
	zbl_uefi_reset_system(0, ZBL_UEFI_RESET_RESTART);
	zbl_uefi_watchdog_off(0);
	check(reset_calls == 2 && watchdog_calls == 1, "nothing called");
}

/* The volume's serial and the settings a save is judged against. */
#define SAVE_UUID "1234-ABCD"
#define SAVE_TEXT "kernel=vmunix\nrootpart=PARTUUID=11111111-2222-3333-4444-555555555555\nmenu.wait=1\n"

static struct zbl_uefi_settings save_settings;
static struct zbl_config_workspace save_workspace;
static struct zbl_config save_config;
static EFI_SYSTEM_TABLE save_system;
static EFI_RUNTIME_SERVICES save_runtime;
static struct zbl_uefi_save save;

/* A volume with the usual files and no trial, and a save of a good text on it. */
static void
save_world(const char *text)
{
	reset_volume();
	add_others();
	memset(variables, 0, sizeof(variables));
	set_fails = 0;
	get_fails = 0;
	corrupt_readback = 0;
	variable_calls = 0;
	variable_fail_at = 0;
	variable_sets = 0;
	memset(&save_settings, 0, sizeof(save_settings));
	save_settings.files.zedbsd = ZBL_BOOT_FILE_GOOD;
	save_settings.files.backup = ZBL_BOOT_FILE_GOOD;
	memset(&save_config, 0, sizeof(save_config));
	save_config.size = strlen(text);
	memcpy(save_config.text, text, save_config.size);
	memset(&save_system, 0, sizeof(save_system));
	memset(&save_runtime, 0, sizeof(save_runtime));
	save_runtime.GetVariable = fake_get_variable;
	save_runtime.SetVariable = fake_set_variable;
	save_system.RuntimeServices = &save_runtime;
	save.system = &save_system;
	save.root = &root_handle.protocol;
	save.uuid = SAVE_UUID;
	save.partuuid = "11111111-2222-3333-4444-555555555555";
	save.settings = &save_settings;
	save.workspace = &save_workspace;
}

/* Whether any call of the record changes the volume. */
static int
wrote_something(void)
{
	int index;

	for (index = 0; index < log_count; index++) {
		if (strstr(log_lines[index], " rw") != 0 || strstr(log_lines[index], " crw") != 0)
			return 1;
		if (strncmp(log_lines[index], "write", 5) == 0 || strncmp(log_lines[index], "delete", 6) == 0)
			return 1;
	}
	return 0;
}

/* The mark, when there is one. */
static struct fake_variable *
try_mark(void)
{
	CHAR16 name[32];

	widen(name, "ZedbsdBootTry");
	return find_variable(name, &try_guid);
}

/* The sentence asked for is the one given, and nothing was written. */
static void
refused_with(const char *what, const char *expected)
{
	const char *got;

	got = zbl_uefi_save_refusal(&save, &save_config);
	check(got != 0 && strcmp(got, expected) == 0, what);
	if (got == 0 || strcmp(got, expected) != 0)
		printf("  got \"%s\"\n", got != 0 ? got : "(nothing)");
	check(!wrote_something(), "a refusal writes nothing");
	check(variable_sets == 0 && try_mark() == 0, "a refusal sets no variable");
}

/* The refusals, from the top of the table, each a sentence. */
static void
test_save_refusals(void)
{
	static const char unfinished[] = "The last save is not finished. Start zedBSD, or see bootconfirm(8).";
	static const char unreadable[] = "zedbsd.cfg cannot be read, so nothing can be saved.";
	static const char backup_unreadable[] = "zedbsd.bak cannot be read, so nothing can be saved.";
	static const char not_writable[] = "These settings cannot be written to zedbsd.cfg.";
	static const char elsewhere[] = "boot0= names another partition, so these settings cannot be saved.";
	static const char no_volume[] = "The EFI partition cannot be written.";
	static const char no_room[] = "The EFI partition has too little room to save.";

	save_world(SAVE_TEXT);
	check(zbl_uefi_save_refusal(&save, &save_config) == 0, "good settings are not refused");
	check(!wrote_something() && variable_sets == 0, "asking writes nothing");

	save_world(SAVE_TEXT);
	save_settings.choice.save_refused = 1;
	save_settings.files.zedbsd = ZBL_BOOT_FILE_UNREADABLE;
	refused_with("an unfinished save comes first", unfinished);

	save_world(SAVE_TEXT);
	save_settings.files.zedbsd = ZBL_BOOT_FILE_UNREADABLE;
	refused_with("an unreadable zedbsd.cfg", unreadable);

	save_world(SAVE_TEXT);
	save_settings.files.backup = ZBL_BOOT_FILE_UNREADABLE;
	refused_with("an unreadable zedbsd.bak", backup_unreadable);

	save_world(SAVE_TEXT);
	save_settings.files.zedbsd = ZBL_BOOT_FILE_REJECTED;
	save_settings.files.backup = ZBL_BOOT_FILE_UNREADABLE;
	check(zbl_uefi_save_refusal(&save, &save_config) == 0, "a rejected usual file needs no backup");

	save_world("");
	refused_with("no text", not_writable);

	save_world(SAVE_TEXT);
	save_config.size = sizeof(save_config.text) + 1U;
	refused_with("a text beyond the bound", not_writable);

	save_world("rootpart=PARTUUID=11111111-2222-3333-4444-555555555555\n");
	refused_with("a text without a kernel", not_writable);

	save_world(SAVE_TEXT "boot0=UUID=9999-9999\n");
	refused_with("boot0 of another volume", elsewhere);

	save_world(SAVE_TEXT);
	free_space = 0;
	refused_with("no room", no_room);

	save_world(SAVE_TEXT);
	read_only = 1;
	refused_with("a read-only volume", no_room);

	save_world(SAVE_TEXT);
	fail_at = 1;
	refused_with("a volume that cannot tell its room", no_volume);
}

/* A trial is written whole and marked, and the volume's top is flushed last. */
static void
test_save_trial(void)
{
	static const char text[] = SAVE_TEXT;
	struct fake_variable *mark;
	struct fake_node *trial;
	const char *got;
	uint64_t hash;
	unsigned index;
	int good;

	save_world(text);
	got = zbl_uefi_save_trial(&save, &save_config);
	check(got == 0, "the trial is saved");
	trial = find_node("zedtry.cfg");
	check(trial != 0 && trial->size == strlen(text) && memcmp(trial->data, text, strlen(text)) == 0, "the trial's bytes");
	mark = try_mark();
	hash = zbl_boot_hash(text, strlen(text));
	good = mark != 0 && mark->size == 8;
	for (index = 0; good && index < 8; index++)
		good = mark->data[index] == (uint8_t)(hash >> (8 * index));
	check(good, "the mark is the trial's hash, low byte first");
	check(log_count > 0 && strcmp(log_lines[log_count - 1], "flush") == 0, "the top is flushed last");
	check(others_unchanged(), "the other files are untouched");
	check(find_node("zedbsd.bad") == 0, "no zedbsd.bad");
}

/*
 * Every call of the volume and of the variables made to fail in turn: a
 * sentence, no trial and no mark.  The one call whose result is not looked at
 * is the flush of the volume's top at the end.
 */
static void
test_save_faults(void)
{
	static const char no_trial[] = "zedtry.cfg could not be written. The usual settings are unchanged.";
	static const char no_mark[] = "The firmware did not take the mark of a trial. The usual settings are unchanged.";
	const char *got;
	int volume_calls;
	int calls;
	int old;
	int at;

	/* Once without and once with an old trial to remove. */
	for (old = 0; old < 2; old++) {
		save_world(SAVE_TEXT);
		if (old)
			add_file("zedtry.cfg", "old\n", 4);
		got = zbl_uefi_save_trial(&save, &save_config);
		check(got == 0, "the trial is saved without faults");
		volume_calls = call_number;

		for (at = 1; at <= volume_calls; at++) {
			save_world(SAVE_TEXT);
			if (old)
				add_file("zedtry.cfg", "old\n", 4);
			fail_at = at;
			got = zbl_uefi_save_trial(&save, &save_config);
			if (at == volume_calls) {
				check(got == 0 && try_mark() != 0, "a failed flush of the top is not looked at");
				continue;
			}
			check(got != 0 && strcmp(got, no_trial) == 0, "a failed call of the volume is said");
			check(find_node("zedtry.cfg") == 0, "no trial is left");
			check(try_mark() == 0 && variable_sets == 0, "no mark is left or tried");
			check(others_unchanged(), "the other files are untouched");
			check(open_handles() == 0, "nothing is left open");
		}
	}

	/* The calls of the variables. */
	save_world(SAVE_TEXT);
	got = zbl_uefi_save_trial(&save, &save_config);
	check(got == 0, "the trial is saved without faults");
	calls = variable_calls;
	for (at = 1; at <= calls; at++) {
		save_world(SAVE_TEXT);
		variable_fail_at = at;
		got = zbl_uefi_save_trial(&save, &save_config);
		check(got != 0 && strcmp(got, no_mark) == 0, "a failed call of the variables is said");
		check(find_node("zedtry.cfg") == 0, "the trial is removed");
		check(try_mark() == 0, "no mark");
		check(others_unchanged(), "the other files are untouched");
		check(open_handles() == 0, "nothing is left open");
	}

	/* A trial that cannot be removed stays, unmarked. */
	save_world(SAVE_TEXT);
	variable_fail_at = 1;
	fail_deletes = 1;
	got = zbl_uefi_save_trial(&save, &save_config);
	check(got != 0 && try_mark() == 0, "an unremovable trial leaves no mark");
	check(others_unchanged(), "the other files are untouched");
}
