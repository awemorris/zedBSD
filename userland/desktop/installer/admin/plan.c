/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The session's requests and the plan of an installation, read and
 * checked (plan.h).  The reading is done from the bytes received so far:
 * a request not yet whole is EAGAIN, so the session reads more and asks
 * again, and nothing of a request is believed before all of it is read.
 */

#include "plan.h"
#include "target.h"

#include "userland/base/common/account.h"
#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest token other than a typed field. */
#define PLAN_TOKEN_MAX		128U

/* The most digits a typed field's length has. */
#define PLAN_FIELD_DIGITS	5U

/* Where the reading of one request has got to. */
struct plan_reader {
	const char *text;
	size_t length;
	size_t offset;
	int ended;
};

static int plan_token(struct plan_reader *reader, char *token, size_t capacity);
static int plan_word(struct plan_reader *reader, const char *word);
static int plan_choice(struct plan_reader *reader, const char *first, const char *second, int *second_chosen);
static int plan_field(struct plan_reader *reader, char *field, size_t capacity);
static int plan_decimal(const char *text, uint64_t *value);
static int plan_number(struct plan_reader *reader, uint64_t *value);
static int plan_read_disk(struct plan_reader *reader, struct plan_disk *disk);
static int plan_read_tuple(struct plan_reader *reader, struct plan_tuple *tuple);
static int plan_read_extent(struct plan_reader *reader, struct plan_extent *extent);
static int plan_read_layout(struct plan_reader *reader, struct install_plan *plan);
static int plan_read_free(struct plan_reader *reader, struct install_plan *plan);
static int plan_read_units(struct plan_reader *reader, struct install_plan *plan);
static int plan_read_people(struct plan_reader *reader, struct install_plan *plan);
static int plan_read_install(struct plan_reader *reader, struct plan_request *request);
static int plan_end(const struct plan_reader *reader);
static int plan_token_valid(const char *token);
static int plan_secrets_check(const struct install_plan *plan);
static int plan_secure_pin_valid(const char *line, const char *user);
static int plan_recovery_valid(const char *code);
static int plan_extent_inside(const struct plan_disk *disk, uint64_t start, uint64_t sectors);
static int plan_extent_aligned(const struct plan_disk *disk, const struct plan_extent *extent);
static int plan_tuple_check(const struct plan_disk *disk, const struct plan_tuple *tuple);
static int plan_whole_check(const struct plan_disk *disk, const struct install_plan *plan);
static int plan_free_check(const struct plan_disk *disk, const struct install_plan *plan);
static int plan_append(char *text, size_t capacity, size_t *used, const char *line, const char *value);

/*
 * Reads the first request of the bytes received.  Returns 0 with the
 * request and the bytes it took (consumed), EAGAIN when the bytes end
 * before the request does, EMSGSIZE when a request runs past
 * PLAN_REQUEST_MAX, and EINVAL for one that does not follow plan.h.  The
 * request's typed fields are checked by plan_install_check, not here.
 */
int
plan_request_read(
	const char *text,
	size_t length,
	struct plan_request *request,
	size_t *consumed)
{
	struct plan_reader reader;
	char verb[PLAN_TOKEN_MAX];
	int probe_diff;
	int cancel_diff;
	int install_diff;
	int error;

	/* A missing text or result. */
	if (text == NULL || request == NULL || consumed == NULL)
		return EINVAL;

	/* Reads from the first byte, the request starting empty. */
	memset(request, 0, sizeof(*request));
	reader.text = text;
	reader.length = length;
	if (reader.length > PLAN_REQUEST_MAX)
		reader.length = PLAN_REQUEST_MAX;
	reader.offset = 0;
	reader.ended = 0;

	/* The verb decides the rest. */
	error = plan_token(&reader, verb, sizeof(verb));
	if (error == 0) {
		probe_diff = strcmp(verb, "probe");
		cancel_diff = strcmp(verb, "cancel");
		install_diff = strcmp(verb, "install");
		if (probe_diff == 0) {
			/* A probe has nothing more. */
			request->verb = PLAN_PROBE;
		} else if (cancel_diff == 0) {
			/* A cancellation has nothing more. */
			request->verb = PLAN_CANCEL;
		} else if (install_diff == 0) {
			/* The installation. */
			error = plan_read_install(&reader, request);
		} else {
			/* No such request. */
			error = EINVAL;
		}
	}

	/* The request must end where its grammar does. */
	if (error == 0)
		error = plan_end(&reader);

	/* A request cut short by the end of what was received is too long once the session can hold no more. */
	if (error == EAGAIN && length >= PLAN_REQUEST_MAX)
		error = EMSGSIZE;

	/* A request not read leaves nothing of it behind, its secrets least of all. */
	if (error != 0) {
		plan_request_forget(request);
		return error;
	}

	/* Succeeded: the request and the bytes it took. */
	*consumed = reader.offset;
	return 0;
}

/*
 * Checks an installation's plan again, as the helper must: the disk's
 * geometry, a whole-disk layout that fits or a free range that holds the
 * three partitions and deletes each partition once, at least one unit and
 * none twice, and the typed fields by their rules.  Returns 0 or EINVAL.
 * Whether the partitions are still the disk's, the units the index's and
 * the user one the system may have are the session's to check.
 */
int
plan_install_check(
	const struct plan_disk *disk,
	const struct install_plan *plan)
{
	unsigned i;
	unsigned j;
	int same;
	int valid;
	int error;

	/* A missing disk or plan. */
	if (disk == NULL || plan == NULL)
		return EINVAL;

	/* A sector size the tools and the kernel take. */
	if (disk->sector_bytes != 512U && disk->sector_bytes != 4096U)
		return EINVAL;
	if (disk->sectors == 0U)
		return EINVAL;

	/* The layout. */
	if (plan->layout == PLAN_WHOLE)
		error = plan_whole_check(disk, plan);
	else if (plan->layout == PLAN_FREE)
		error = plan_free_check(disk, plan);
	else
		error = EINVAL;
	if (error != 0)
		return error;

	/* Something to install, each unit once. */
	if (plan->unit_count == 0U || plan->unit_count > PLAN_UNITS_MAX)
		return EINVAL;
	for (i = 0; i < plan->unit_count; i++) {
		for (j = i + 1U; j < plan->unit_count; j++) {
			same = strcmp(plan->unit[i], plan->unit[j]);
			if (same == 0)
				return EINVAL;
		}
	}

	/* The user, as Settings would allow one. */
	valid = plan_user_valid(plan->user);
	if (!valid)
		return EINVAL;
	valid = plan_fullname_valid(plan->fullname);
	if (!valid)
		return EINVAL;

	/* The password or the recovery code, and the PIN or the Secure PIN. */
	error = plan_secrets_check(plan);
	if (error != 0)
		return error;

	/* The hostname. */
	valid = plan_hostname_valid(plan->hostname);
	if (!valid)
		return EINVAL;

	/* Succeeded: the plan holds together. */
	return 0;
}

/*
 * Reports whether a login name is allowed (the rule of account-admin): a
 * lower-case letter, then up to 31 lower-case letters, digits, '-' or
 * '_', and not root.  The system's own accounts are refused when the
 * installed /etc/passwd is read (target.c).
 */
int
plan_user_valid(
	const char *name)
{
	size_t i;
	char c;
	int root;

	/* A missing name. */
	if (name == NULL)
		return 0;

	/* The first character, a lower-case letter. */
	if (name[0] < 'a' || name[0] > 'z')
		return 0;

	/* The rest, and the length. */
	for (i = 1; name[i] != '\0'; i++) {
		/* Too long. */
		if (i >= PLAN_USER_MAX)
			return 0;

		/* A character allowed. */
		c = name[i];
		if ((c >= 'a' && c <= 'z') ||
		    (c >= '0' && c <= '9') ||
		    c == '-' ||
		    c == '_')
			continue;
		return 0;
	}

	/* Root is the administrator, not the user made. */
	root = strcmp(name, "root");
	if (root == 0)
		return 0;

	/* Allowed. */
	return 1;
}

/*
 * Reports whether a display name is allowed (the rule of account-admin):
 * no control character, no ':', not longer than 64 bytes (UTF-8 is taken
 * as it is).  An empty one is allowed.
 */
int
plan_fullname_valid(
	const char *text)
{
	size_t i;
	unsigned char c;

	/* A missing name. */
	if (text == NULL)
		return 0;

	/* Each byte. */
	for (i = 0; text[i] != '\0'; i++) {
		/* Too long. */
		if (i >= PLAN_FULLNAME_MAX)
			return 0;

		/* A control character or the field separator of /etc/passwd. */
		c = (unsigned char)text[i];
		if (c < 0x20U || c == 0x7fU || c == ':')
			return 0;
	}

	/* Allowed. */
	return 1;
}

/*
 * Reports whether a password is allowed: the rule root's choices for an
 * account follow (account.c): not empty, not longer than 256 bytes, no
 * control character.
 */
int
plan_password_valid(
	const char *password)
{
	int reason;

	/* A missing password. */
	if (password == NULL)
		return 0;

	/* The shared rule, as root sets it. */
	reason = account_password_check(password, NULL, 1);
	if (reason != ACCOUNT_PASSWORD_OK)
		return 0;

	/* Allowed. */
	return 1;
}

/*
 * Reports whether a hostname is allowed: one label of lower-case letters,
 * digits and '-', 1 to 63 of them, neither starting nor ending with '-'.
 */
int
plan_hostname_valid(
	const char *name)
{
	size_t i;
	char c;

	/* A missing or empty name. */
	if (name == NULL || name[0] == '\0')
		return 0;

	/* Each character, and the length. */
	for (i = 0; name[i] != '\0'; i++) {
		/* Too long. */
		if (i >= PLAN_HOSTNAME_MAX)
			return 0;

		/* A character allowed. */
		c = name[i];
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			continue;
		if (c == '-' && i != 0U && name[i + 1U] != '\0')
			continue;
		return 0;
	}

	/* Allowed. */
	return 1;
}

/*
 * Reports whether a text is a GUID in lower case (8-4-4-4-12 hexadecimal
 * digits) and not all zeros, the GUID no partition may have.
 */
int
plan_guid_valid(
	const char *text)
{
	size_t length;
	size_t i;
	char c;
	int nonzero;

	/* Its length. */
	if (text == NULL)
		return 0;
	length = strlen(text);
	if (length != PLAN_GUID_TEXT)
		return 0;

	/* The dashes where they go, lower-case digits elsewhere. */
	nonzero = 0;
	for (i = 0; i < length; i++) {
		c = text[i];
		if (i == 8U || i == 13U || i == 18U || i == 23U) {
			/* A dash between the groups. */
			if (c != '-')
				return 0;
		} else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			/* A digit, any one but 0 making the GUID one a partition may have. */
			if (c != '0')
				nonzero = 1;
		} else {
			/* Anything else. */
			return 0;
		}
	}

	/* Reports whether the GUID is not the null one. */
	return nonzero;
}

/* Reports whether two tuples name the same partition. */
int
plan_tuple_same(
	const struct plan_tuple *left,
	const struct plan_tuple *right)
{
	int differs;

	/* The disk, the range. */
	if (left->disk != right->disk)
		return 0;
	if (left->start != right->start || left->sectors != right->sectors)
		return 0;

	/* The PARTUUID, both in lower case. */
	differs = strcmp(left->partuuid, right->partuuid);
	if (differs != 0)
		return 0;

	/* The same partition. */
	return 1;
}

/*
 * Writes the text of an installed system's zedbsd.cfg: the kernel from
 * the root's UFS, the root (and the swap partition, when there is one) by
 * PARTUUID, and the graphical login when the desktop is installed.  No
 * logo and no quiet kernel: the kernel's messages stay on the screen until
 * the graphical login takes it, so a boot that stops shows where.  boot0=
 * is not written: the loader adds it from the ESP it was read from.  Returns 0,
 * EINVAL for a PARTUUID that is not one, or ERANGE when the text does not
 * fit.
 */
int
plan_cfg_text(
	const struct plan_cfg *cfg,
	char *text,
	size_t capacity,
	size_t *length)
{
	size_t used;
	int valid;
	int error;

	/* A missing configuration or result. */
	if (cfg == NULL || text == NULL || length == NULL || capacity == 0U)
		return EINVAL;

	/* The PARTUUIDs the lines name. */
	valid = plan_guid_valid(cfg->root_partuuid);
	if (!valid)
		return EINVAL;
	if (cfg->swap_partuuid != NULL) {
		valid = plan_guid_valid(cfg->swap_partuuid);
		if (!valid)
			return EINVAL;
	}

	/* The kernel from the root, and the root. */
	used = 0;
	text[0] = '\0';
	error = plan_append(text, capacity, &used, "kernel=rootpart:/boot/vmunix", NULL);
	if (error != 0)
		return error;
	error = plan_append(text, capacity, &used, "rootpart=PARTUUID=", cfg->root_partuuid);
	if (error != 0)
		return error;

	/* The swap partition, when there is one. */
	if (cfg->swap_partuuid != NULL) {
		error = plan_append(text, capacity, &used, "swap0=PARTUUID=", cfg->swap_partuuid);
		if (error != 0)
			return error;
	}

	/* The graphical login, only with the desktop to log in to. */
	if (cfg->graphical) {
		error = plan_append(text, capacity, &used, "login=graphical", NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text and its length. */
	*length = used;
	return 0;
}

/* Clears a request's secrets from memory. */
void
plan_request_forget(
	struct plan_request *request)
{
	/* A missing request. */
	if (request == NULL)
		return;

	/* Every byte of each secret, so that the clearing is not left out. */
	passkey_wipe(request->install.password, sizeof(request->install.password));
	passkey_wipe(request->install.pin, sizeof(request->install.pin));
	passkey_wipe(request->install.secure_pin, sizeof(request->install.secure_pin));
	passkey_wipe(request->install.recovery, sizeof(request->install.recovery));
}

/*
 * Reads one token, up to the space or the newline after it (which it
 * takes, a newline ending the request).  Returns EAGAIN when the bytes end
 * first, EINVAL after the request's end, for an empty token, a byte that
 * is not printable ASCII, or one longer than the capacity.
 */
static int
plan_token(
	struct plan_reader *reader,
	char *token,
	size_t capacity)
{
	size_t used;
	char c;

	/* Nothing follows the newline. */
	if (reader->ended)
		return EINVAL;

	/* The bytes up to the separator. */
	used = 0;
	while (reader->offset + used < reader->length) {
		c = reader->text[reader->offset + used];
		if (c == ' ' || c == '\n') {
			/* An empty token, as two spaces make. */
			if (used == 0U)
				return EINVAL;

			/* Takes the token and its separator. */
			token[used] = '\0';
			reader->offset += used + 1U;
			if (c == '\n')
				reader->ended = 1;
			return 0;
		}

		/* A byte a token may not have, or one too many. */
		if ((unsigned char)c < 0x21U || (unsigned char)c > 0x7eU)
			return EINVAL;
		if (used + 1U >= capacity)
			return EINVAL;
		token[used] = c;
		used++;
	}

	/* The token goes on past what was received. */
	return EAGAIN;
}

/* Reads one token that must be the word given. */
static int
plan_word(
	struct plan_reader *reader,
	const char *word)
{
	char token[PLAN_TOKEN_MAX];
	int differs;
	int error;

	/* The token. */
	error = plan_token(reader, token, sizeof(token));
	if (error != 0)
		return error;

	/* Another word. */
	differs = strcmp(token, word);
	if (differs != 0)
		return EINVAL;

	/* Succeeded: the word was there. */
	return 0;
}

/* Reads one token that must be one of two words, and tells whether it is the second. */
static int
plan_choice(
	struct plan_reader *reader,
	const char *first,
	const char *second,
	int *second_chosen)
{
	char token[PLAN_TOKEN_MAX];
	int first_diff;
	int second_diff;
	int error;

	/* The token. */
	error = plan_token(reader, token, sizeof(token));
	if (error != 0)
		return error;

	/* One of the two words, and no other. */
	first_diff = strcmp(token, first);
	second_diff = strcmp(token, second);
	if (first_diff != 0 && second_diff != 0)
		return EINVAL;

	/* Which of the two it is. */
	*second_chosen = 0;
	if (second_diff == 0)
		*second_chosen = 1;

	/* Succeeded: one of the words was there. */
	return 0;
}

/*
 * Reads one typed field, LENGTH:BYTES and its separator, into a string.
 * Returns EAGAIN when the bytes end first, EINVAL for a length that is not
 * decimal, longer than the capacity allows, a NUL among the bytes or no
 * separator after them.
 */
static int
plan_field(
	struct plan_reader *reader,
	char *field,
	size_t capacity)
{
	size_t digits;
	size_t size;
	size_t start;
	char c;
	void *nul;

	/* Nothing follows the newline. */
	if (reader->ended)
		return EINVAL;

	/* The length, up to the colon. */
	size = 0;
	digits = 0;
	for (;;) {
		/* The length goes on past what was received. */
		if (reader->offset + digits >= reader->length)
			return EAGAIN;

		/* The colon ends it; anything else must be a digit. */
		c = reader->text[reader->offset + digits];
		if (c == ':')
			break;
		if (c < '0' || c > '9' || digits >= PLAN_FIELD_DIGITS)
			return EINVAL;
		size = size * 10U + (size_t)(c - '0');
		digits++;
	}

	/* A length, and one that fits. */
	if (digits == 0U || size + 1U > capacity)
		return EINVAL;

	/* The bytes and the separator after them. */
	start = reader->offset + digits + 1U;
	if (start + size >= reader->length)
		return EAGAIN;
	c = reader->text[start + size];
	if (c != ' ' && c != '\n')
		return EINVAL;

	/* A NUL would cut the string short of what was sent. */
	nul = memchr(reader->text + start, '\0', size);
	if (nul != NULL)
		return EINVAL;

	/* Takes the field and its separator. */
	memcpy(field, reader->text + start, size);
	field[size] = '\0';
	reader->offset = start + size + 1U;
	if (c == '\n')
		reader->ended = 1;

	/* Succeeded: the field is read. */
	return 0;
}

/* Reads a decimal number without a sign, refusing one that does not fit 64 bits. */
static int
plan_decimal(
	const char *text,
	uint64_t *value)
{
	uint64_t number;
	unsigned digit;
	size_t i;

	/* At least one digit. */
	if (text[0] == '\0')
		return EINVAL;

	/* Each digit, the number checked before it grows. */
	number = 0;
	for (i = 0; text[i] != '\0'; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		digit = (unsigned)(text[i] - '0');
		if (number > (UINT64_MAX - digit) / 10U)
			return EINVAL;
		number = number * 10U + digit;
	}

	/* Succeeded: the number. */
	*value = number;
	return 0;
}

/* Reads one token that is a decimal number. */
static int
plan_number(
	struct plan_reader *reader,
	uint64_t *value)
{
	char token[PLAN_TOKEN_MAX];
	int error;

	/* The token. */
	error = plan_token(reader, token, sizeof(token));
	if (error != 0)
		return error;

	/* Its number. */
	error = plan_decimal(token, value);
	if (error != 0)
		return error;

	/* Succeeded: the number is read. */
	return 0;
}

/* Reads "disk REGISTRATION NAME SECTOR-BYTES SECTORS DIGEST". */
static int
plan_read_disk(
	struct plan_reader *reader,
	struct plan_disk *disk)
{
	char token[PLAN_TOKEN_MAX];
	uint64_t sector_bytes;
	size_t length;
	int valid;
	int error;

	/* The word, the registration number. */
	error = plan_word(reader, "disk");
	if (error != 0)
		return error;
	error = plan_number(reader, &disk->registration);
	if (error != 0)
		return error;

	/* The device name, a name under /dev of one component. */
	error = plan_token(reader, token, sizeof(token));
	if (error != 0)
		return error;
	length = strlen(token);
	if (length > PLAN_DEVICE_MAX)
		return EINVAL;
	valid = plan_token_valid(token);
	if (!valid)
		return EINVAL;
	memcpy(disk->name, token, length + 1U);

	/* The geometry. */
	error = plan_number(reader, &sector_bytes);
	if (error != 0)
		return error;
	if (sector_bytes > UINT32_MAX)
		return EINVAL;
	disk->sector_bytes = (uint32_t)sector_bytes;
	error = plan_number(reader, &disk->sectors);
	if (error != 0)
		return error;

	/* The digest of the table the screen showed. */
	error = plan_token(reader, token, sizeof(token));
	if (error != 0)
		return error;
	error = index_hex_digest(token, disk->table_digest);
	if (error != 0)
		return error;

	/* Succeeded: the disk is read. */
	return 0;
}

/* Reads a tuple, REGISTRATION:START:SECTORS:PARTUUID. */
static int
plan_read_tuple(
	struct plan_reader *reader,
	struct plan_tuple *tuple)
{
	char token[PLAN_TOKEN_MAX];
	char *part[4];
	char *colon;
	unsigned count;
	size_t i;
	int valid;
	int error;

	/* The token. */
	error = plan_token(reader, token, sizeof(token));
	if (error != 0)
		return error;

	/* Cut at its three colons. */
	part[0] = token;
	count = 1;
	colon = strchr(token, ':');
	while (colon != NULL) {
		if (count >= 4U)
			return EINVAL;
		*colon = '\0';
		part[count] = colon + 1;
		count++;
		colon = strchr(colon + 1, ':');
	}

	/* A tuple has exactly four parts. */
	if (count != 4U)
		return EINVAL;

	/* The numbers. */
	error = plan_decimal(part[0], &tuple->disk);
	if (error != 0)
		return error;
	error = plan_decimal(part[1], &tuple->start);
	if (error != 0)
		return error;
	error = plan_decimal(part[2], &tuple->sectors);
	if (error != 0)
		return error;

	/* The PARTUUID, taken in lower case. */
	for (i = 0; part[3][i] != '\0'; i++) {
		if (part[3][i] >= 'A' && part[3][i] <= 'F')
			part[3][i] = (char)(part[3][i] - 'A' + 'a');
	}

	/* Refuses a PARTUUID that is not a GUID. */
	valid = plan_guid_valid(part[3]);
	if (!valid)
		return EINVAL;
	memcpy(tuple->partuuid, part[3], PLAN_GUID_TEXT + 1U);

	/* Succeeded: the tuple is read. */
	return 0;
}

/* Reads "START COUNT", a new partition's sectors. */
static int
plan_read_extent(
	struct plan_reader *reader,
	struct plan_extent *extent)
{
	int error;

	/* The first sector. */
	error = plan_number(reader, &extent->start);
	if (error != 0)
		return error;

	/* The size in sectors. */
	error = plan_number(reader, &extent->sectors);
	if (error != 0)
		return error;

	/* Succeeded: the extent is read. */
	return 0;
}

/* Reads LAYOUT: "whole ESP-BYTES SWAP-BYTES" or "free ...". */
static int
plan_read_layout(
	struct plan_reader *reader,
	struct install_plan *plan)
{
	char kind[PLAN_TOKEN_MAX];
	int whole_diff;
	int free_diff;
	int error;

	/* Which layout. */
	error = plan_token(reader, kind, sizeof(kind));
	if (error != 0)
		return error;

	/* The whole disk: the sizes of the ESP and of the swap partition. */
	whole_diff = strcmp(kind, "whole");
	free_diff = strcmp(kind, "free");
	if (whole_diff == 0) {
		plan->layout = PLAN_WHOLE;
		error = plan_number(reader, &plan->whole_esp_bytes);
		if (error != 0)
			return error;
		error = plan_number(reader, &plan->whole_swap_bytes);
		if (error != 0)
			return error;

		/* Succeeded: the whole disk's layout is read. */
		return 0;
	}

	/* Anything but the two layouts. */
	if (free_diff != 0)
		return EINVAL;

	/* A free range: its sectors, the sizes and the partitions to delete. */
	error = plan_read_free(reader, plan);
	if (error != 0)
		return error;

	/* Succeeded: the free range's layout is read. */
	return 0;
}

/* Reads the rest of a "free" layout: START COUNT ESP-BYTES SWAP-BYTES delete N TUPLE{N}. */
static int
plan_read_free(
	struct plan_reader *reader,
	struct install_plan *plan)
{
	uint64_t count;
	unsigned i;
	int error;

	/* The range the partitions go in. */
	plan->layout = PLAN_FREE;
	error = plan_read_extent(reader, &plan->free);
	if (error != 0)
		return error;

	/* The sizes of the ESP and of the swap partition. */
	error = plan_number(reader, &plan->free_esp_bytes);
	if (error != 0)
		return error;

	/* The swap partition's size. */
	error = plan_number(reader, &plan->free_swap_bytes);
	if (error != 0)
		return error;

	/* The word and the count of the partitions to delete. */
	error = plan_word(reader, "delete");
	if (error != 0)
		return error;

	/* How many partitions are deleted. */
	error = plan_number(reader, &count);
	if (error != 0)
		return error;

	/* No more than a table holds. */
	if (count > PLAN_DELETES_MAX)
		return EINVAL;

	/* Each partition to delete. */
	for (i = 0; i < (unsigned)count; i++) {
		error = plan_read_tuple(reader, &plan->deleted[i]);
		if (error != 0)
			return error;
	}

	/* Keeps the number read. */
	plan->delete_count = (unsigned)count;

	/* Succeeded: the layout is read. */
	return 0;
}

/* Reads "units N NAME...". */
static int
plan_read_units(
	struct plan_reader *reader,
	struct install_plan *plan)
{
	char token[PLAN_TOKEN_MAX];
	uint64_t count;
	size_t length;
	unsigned i;
	int valid;
	int error;

	/* The word and the count. */
	error = plan_word(reader, "units");
	if (error != 0)
		return error;
	error = plan_number(reader, &count);
	if (error != 0)
		return error;
	if (count == 0U || count > PLAN_UNITS_MAX)
		return EINVAL;

	/* Each name. */
	for (i = 0; i < (unsigned)count; i++) {
		error = plan_token(reader, token, sizeof(token));
		if (error != 0)
			return error;
		length = strlen(token);
		if (length >= INDEX_NAME_MAX)
			return EINVAL;
		valid = plan_token_valid(token);
		if (!valid)
			return EINVAL;
		memcpy(plan->unit[i], token, length + 1U);
	}

	/* Keeps the number of names read. */
	plan->unit_count = (unsigned)count;

	/* Succeeded: the units are read. */
	return 0;
}

/* Reads the user, the password or recovery code, the PIN or Secure PIN, the automatic login and the hostname. */
static int
plan_read_people(
	struct plan_reader *reader,
	struct install_plan *plan)
{
	char answer[PLAN_TOKEN_MAX];
	int recovery;
	int secure;
	int yes_diff;
	int no_diff;
	int error;

	/* The user's login name and display name. */
	error = plan_word(reader, "user");
	if (error != 0)
		return error;
	error = plan_field(reader, plan->user, sizeof(plan->user));
	if (error != 0)
		return error;
	error = plan_word(reader, "fullname");
	if (error != 0)
		return error;
	error = plan_field(reader, plan->fullname, sizeof(plan->fullname));
	if (error != 0)
		return error;

	/* The user's password, or the recovery code of an account without one. */
	error = plan_choice(reader, "password", "recovery", &recovery);
	if (error != 0)
		return error;
	if (recovery)
		error = plan_field(reader, plan->recovery, sizeof(plan->recovery));
	else
		error = plan_field(reader, plan->password, sizeof(plan->password));
	if (error != 0)
		return error;

	/* The PIN, or the line of a Secure PIN. */
	error = plan_choice(reader, "pin", "secure-pin", &secure);
	if (error != 0)
		return error;

	/* An account without a password signs in only with a Secure PIN. */
	if (recovery && !secure)
		return EINVAL;

	/* The PIN's digits or the line. */
	if (secure)
		error = plan_field(reader, plan->secure_pin, sizeof(plan->secure_pin));
	else
		error = plan_field(reader, plan->pin, sizeof(plan->pin));
	if (error != 0)
		return error;

	/* The automatic login: yes or no. */
	error = plan_word(reader, "autologin");
	if (error != 0)
		return error;
	error = plan_token(reader, answer, sizeof(answer));
	if (error != 0)
		return error;
	yes_diff = strcmp(answer, "yes");
	no_diff = strcmp(answer, "no");
	if (yes_diff == 0)
		plan->autologin = 1;
	else if (no_diff == 0)
		plan->autologin = 0;
	else
		return EINVAL;

	/* The hostname. */
	error = plan_word(reader, "hostname");
	if (error != 0)
		return error;
	error = plan_field(reader, plan->hostname, sizeof(plan->hostname));
	if (error != 0)
		return error;

	/* The default packages are installed unless the request says no. */
	plan->packages = 1;
	if (reader->ended)
		return 0;

	/* The packages' word and its answer: yes or no. */
	error = plan_word(reader, "packages");
	if (error != 0)
		return error;
	error = plan_token(reader, answer, sizeof(answer));
	if (error != 0)
		return error;
	yes_diff = strcmp(answer, "yes");
	no_diff = strcmp(answer, "no");
	if (yes_diff == 0)
		plan->packages = 1;
	else if (no_diff == 0)
		plan->packages = 0;
	else
		return EINVAL;

	/* Succeeded: the people are read. */
	return 0;
}

/* Reads the rest of an install request, after "install". */
static int
plan_read_install(
	struct plan_reader *reader,
	struct plan_request *request)
{
	int error;

	/* The disk and its layout. */
	request->verb = PLAN_INSTALL;
	error = plan_read_disk(reader, &request->disk);
	if (error != 0)
		return error;
	error = plan_read_layout(reader, &request->install);
	if (error != 0)
		return error;

	/* What goes, and for whom. */
	error = plan_read_units(reader, &request->install);
	if (error != 0)
		return error;
	error = plan_read_people(reader, &request->install);
	if (error != 0)
		return error;

	/* Succeeded: the plan is read. */
	return 0;
}

/* Reports whether the request ended (its last token took the newline). */
static int
plan_end(
	const struct plan_reader *reader)
{
	/* A token more than the grammar has. */
	if (!reader->ended)
		return EINVAL;

	/* Succeeded: the request ended where it should. */
	return 0;
}

/*
 * Reports whether a token may name a device or a unit: letters, digits,
 * '-', '_', '.' and '+', not starting with '.' or '-'.
 */
static int
plan_token_valid(
	const char *token)
{
	size_t i;
	char c;

	/* A name that could be read as an option or a hidden file. */
	if (token[0] == '\0' || token[0] == '.' || token[0] == '-')
		return 0;

	/* Each character. */
	for (i = 0; token[i] != '\0'; i++) {
		c = token[i];
		if ((c >= 'a' && c <= 'z') ||
		    (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') ||
		    c == '-' ||
		    c == '_' ||
		    c == '.' ||
		    c == '+')
			continue;
		return 0;
	}

	/* Allowed. */
	return 1;
}

/*
 * Reports whether sectors lie on the disk clear of its partition tables:
 * from 1 MiB on, ending 1 MiB before its end at the latest.
 */
static int
plan_extent_inside(
	const struct plan_disk *disk,
	uint64_t start,
	uint64_t sectors)
{
	uint64_t margin;

	/* The sectors of 1 MiB. */
	margin = PLAN_ALIGN_BYTES / disk->sector_bytes;

	/* Not empty, not before the first 1 MiB, not into the last. */
	if (sectors == 0U || start < margin)
		return 0;
	if (disk->sectors < margin || start > disk->sectors - margin)
		return 0;
	if (sectors > disk->sectors - margin - start)
		return 0;

	/* On the disk. */
	return 1;
}

/* Checks a new partition's extent: on the disk and on the 1 MiB grid. */
static int
plan_extent_aligned(
	const struct plan_disk *disk,
	const struct plan_extent *extent)
{
	uint64_t grid;
	int inside;

	/* On the disk. */
	inside = plan_extent_inside(disk, extent->start, extent->sectors);
	if (!inside)
		return EINVAL;

	/* Its start and its size whole MiB. */
	grid = PLAN_ALIGN_BYTES / disk->sector_bytes;
	if (extent->start % grid != 0U || extent->sectors % grid != 0U)
		return EINVAL;

	/* Succeeded: the extent may be made. */
	return 0;
}

/* Checks that a tuple names a partition of the request's disk, on the disk. */
static int
plan_tuple_check(
	const struct plan_disk *disk,
	const struct plan_tuple *tuple)
{
	/* Another disk's partition. */
	if (tuple->disk != disk->registration)
		return EINVAL;

	/* Not on the disk. */
	if (tuple->sectors == 0U || tuple->start >= disk->sectors)
		return EINVAL;
	if (tuple->sectors > disk->sectors - tuple->start)
		return EINVAL;

	/* Succeeded: the tuple may be the disk's. */
	return 0;
}

/*
 * Checks a whole-disk layout: an ESP of at least 512 MiB and a swap
 * partition, both whole MiB, leaving the root at least 1 MiB
 * between the first and the last 1 MiB of the disk.  The root's size for
 * what is installed is the session's to check.
 */
static int
plan_whole_check(
	const struct plan_disk *disk,
	const struct install_plan *plan)
{
	uint64_t disk_bytes;
	uint64_t taken;

	/* An ESP not smaller than a new one is made, and a swap partition. */
	if (plan->whole_esp_bytes < PLAN_ESP_MIN_BYTES || plan->whole_swap_bytes == 0U)
		return EINVAL;

	/* Both sizes whole MiB. */
	if (plan->whole_esp_bytes % PLAN_ALIGN_BYTES != 0U || plan->whole_swap_bytes % PLAN_ALIGN_BYTES != 0U)
		return EINVAL;

	/* The disk's size, which no size here may pass. */
	if (disk->sectors > UINT64_MAX / disk->sector_bytes)
		return EINVAL;
	disk_bytes = disk->sectors * disk->sector_bytes;
	if (plan->whole_esp_bytes > disk_bytes)
		return EINVAL;
	if (plan->whole_swap_bytes > disk_bytes - plan->whole_esp_bytes)
		return EINVAL;

	/* The tables' MiB at both ends and 1 MiB of root besides the ESP and the swap. */
	taken = plan->whole_esp_bytes + plan->whole_swap_bytes;
	if (disk_bytes - taken < PLAN_ALIGN_BYTES * 3U)
		return EINVAL;

	/* Succeeded: the layout fits. */
	return 0;
}

/*
 * Checks a free-range layout: the range on the disk and on the 1 MiB grid,
 * an ESP of at least 512 MiB and a swap partition, both whole MiB, leaving
 * the root at least 1 MiB of the range, and partitions to delete on the
 * disk, none named twice.  Whether the range is clear of the partitions
 * that stay is the session's to check, against the table.
 */
static int
plan_free_check(
	const struct plan_disk *disk,
	const struct install_plan *plan)
{
	uint64_t range_bytes;
	unsigned i;
	unsigned j;
	int same;
	int error;

	/* The range: not empty, on the grid, clear of the disk's ends. */
	error = plan_extent_aligned(disk, &plan->free);
	if (error != 0)
		return error;

	/* An ESP not smaller than a new one is made, and a swap partition. */
	if (plan->free_esp_bytes < PLAN_ESP_MIN_BYTES || plan->free_swap_bytes == 0U)
		return EINVAL;

	/* Both sizes whole MiB. */
	if (plan->free_esp_bytes % PLAN_ALIGN_BYTES != 0U || plan->free_swap_bytes % PLAN_ALIGN_BYTES != 0U)
		return EINVAL;

	/* The range in bytes, which the disk's size bounds. */
	if (disk->sectors > UINT64_MAX / disk->sector_bytes)
		return EINVAL;

	/* The range's bytes. */
	range_bytes = plan->free.sectors * disk->sector_bytes;

	/* The ESP, the swap partition and 1 MiB of root at least, subtracted so that no sum wraps. */
	if (plan->free_esp_bytes > range_bytes)
		return EINVAL;

	/* The swap partition fits after the ESP. */
	if (plan->free_swap_bytes > range_bytes - plan->free_esp_bytes)
		return EINVAL;

	/* And 1 MiB of root after both. */
	if (range_bytes - plan->free_esp_bytes - plan->free_swap_bytes < PLAN_ALIGN_BYTES)
		return EINVAL;

	/* At most a table's worth of partitions to delete. */
	if (plan->delete_count > PLAN_DELETES_MAX)
		return EINVAL;

	/* Each on the disk, and none named twice. */
	for (i = 0; i < plan->delete_count; i++) {
		error = plan_tuple_check(disk, &plan->deleted[i]);
		if (error != 0)
			return error;

		/* Compares with the ones before it. */
		for (j = 0; j < i; j++) {
			same = plan_tuple_same(&plan->deleted[i], &plan->deleted[j]);
			if (same)
				return EINVAL;
		}
	}

	/* Succeeded: the layout holds together. */
	return 0;
}

/* Appends one line (a text and an optional value) to the cfg's text. */
static int
plan_append(
	char *text,
	size_t capacity,
	size_t *used,
	const char *line,
	const char *value)
{
	int written;

	/* The line, refused when it would not fit. */
	if (value == NULL)
		value = "";
	written = snprintf(text + *used, capacity - *used, "%s%s\n", line, value);
	if (written < 0 || (size_t)written >= capacity - *used)
		return ERANGE;

	/* Succeeded: the line is added. */
	*used += (size_t)written;
	return 0;
}

/*
 * Checks the account's secrets: a password or the recovery code of an
 * account without one, and a PIN or a Secure PIN's line, never both of a
 * pair, and a recovery code only with a Secure PIN.  Returns 0 or EINVAL.
 */
static int
plan_secrets_check(
	const struct install_plan *plan)
{
	int valid;

	/* One of each pair only. */
	if (plan->password[0] != '\0' && plan->recovery[0] != '\0')
		return EINVAL;
	if (plan->pin[0] != '\0' && plan->secure_pin[0] != '\0')
		return EINVAL;

	/* An account without a password signs in only with a Secure PIN. */
	if (plan->recovery[0] != '\0' && plan->secure_pin[0] == '\0')
		return EINVAL;

	/* The recovery code in its kept form, or the user's password, set. */
	if (plan->recovery[0] != '\0')
		valid = plan_recovery_valid(plan->recovery);
	else
		valid = plan_password_valid(plan->password);
	if (!valid)
		return EINVAL;

	/* The Secure PIN's line of this user, or the PIN, four to six digits. */
	if (plan->secure_pin[0] != '\0')
		valid = plan_secure_pin_valid(plan->secure_pin, plan->user);
	else
		valid = passkey_is_pin(plan->pin);
	if (!valid)
		return EINVAL;

	/* Succeeded: the secrets hold together. */
	return 0;
}

/*
 * Reports whether a text has the form of a Secure PIN's line of the user:
 * it starts with "user:1000:tpm:" and has no control character, so that it
 * stays one line of /etc/passkey.  The rest is passkey-tpm's to read.
 */
static int
plan_secure_pin_valid(
	const char *line,
	const char *user)
{
	char prefix[PLAN_USER_MAX + 24U];
	size_t prefix_length;
	size_t i;
	unsigned char c;
	int written;
	int differs;

	/* The start a line of the installed user's Secure PIN has. */
	written = snprintf(prefix, sizeof(prefix), "%s:%u:tpm:", user, TARGET_USER_ID);
	if (written < 0 || (size_t)written >= sizeof(prefix))
		return 0;

	/* The line starts with it, the name ending where the colon is. */
	prefix_length = (size_t)written;
	differs = strncmp(line, prefix, prefix_length);
	if (differs != 0)
		return 0;

	/* No control character, a newline least of all. */
	for (i = 0; line[i] != '\0'; i++) {
		c = (unsigned char)line[i];
		if (c < 0x20U || c == 0x7fU)
			return 0;
	}

	/* Allowed. */
	return 1;
}

/* Reports whether a recovery code is in the form that is hashed (recovery.h). */
static int
plan_recovery_valid(
	const char *code)
{
	char kept[PASSKEY_RECOVERY_SIZE];
	int differs;
	int error;

	/* The code as it would be read: a text with anything to leave out or turn is not one. */
	error = passkey_recovery_normalize(code, kept);
	if (error != 0)
		return 0;
	differs = strcmp(kept, code);
	passkey_wipe(kept, sizeof(kept));
	if (differs != 0)
		return 0;

	/* Allowed. */
	return 1;
}
