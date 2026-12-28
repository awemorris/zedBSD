/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Keeps one user's accounts and named secrets in memory, and reads and writes
 * their plaintext record form (records.h).
 *
 * Every buffer that held a secret is wiped before it is released.  Nothing
 * here touches a file or logs, and no state outlives a user's structure.
 */

#include "records.h"
#include "protocol.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of records this version knows. */
#define AC_RECORD_ACCOUNT	1U
#define AC_RECORD_SECRET	2U

/* The bytes of a new account id before they are written in hexadecimal. */
#define AC_ID_BYTES		16U

/* The bit that stands for a tag in the sets of tags below. */
#define AC_BIT(tag)		((uint32_t)1 << (tag))

/* The tags an account record holds. */
#define AC_ACCOUNT_TAGS		(AC_BIT(ACP_TAG_ID) | AC_BIT(ACP_TAG_SERVICE) | AC_BIT(ACP_TAG_USES) | \
				 AC_BIT(ACP_TAG_STATE) | AC_BIT(ACP_TAG_SUBJECT) | AC_BIT(ACP_TAG_ADDRESS) | \
				 AC_BIT(ACP_TAG_NAME) | AC_BIT(ACP_TAG_USER) | AC_BIT(ACP_TAG_SECRET) | \
				 AC_BIT(ACP_TAG_SCOPES) | AC_BIT(ACP_TAG_CLAIMS) | AC_BIT(ACP_TAG_CREATED) | \
				 AC_BIT(ACP_TAG_USED))

/* The tags a named secret record holds. */
#define AC_SECRET_TAGS		(AC_BIT(ACP_TAG_LABEL) | AC_BIT(ACP_TAG_SECRET))

static int account_room(struct ac_user *user, struct ac_account **account);
static int check_label(const char *label);
static int read_account(const void *body, size_t length, struct ac_user *user);
static int read_account_items(const void *body, size_t length, struct ac_account *account, int *foreign);
static int take_account(const struct ac_account *parsed, struct ac_user *user);
static int read_account_item(const struct acp_item *item, struct ac_account *account, int *foreign);
static int read_account_id(const struct acp_item *item, struct ac_account *account);
static int read_account_secret(const struct acp_item *item, struct ac_account *account);
static int read_time(const struct acp_item *item, int64_t *value);
static int read_secret(const void *body, size_t length, struct ac_user *user);
static int keep_unknown(struct ac_user *user, uint16_t kind, const void *data, size_t size);
static int account_terminated(const struct ac_account *account);
static void put_optional_text(struct acp_writer *writer, uint16_t tag, const char *text);
static int put_record(unsigned char *bytes, size_t size, size_t *offset, uint16_t kind, const void *data, size_t length);
static int write_account(const struct ac_account *account, unsigned char *frame, unsigned char *bytes, size_t size, size_t *offset);
static int write_secret(const struct ac_secret *secret, unsigned char *frame, unsigned char *bytes, size_t size, size_t *offset);

/*
 * Releases everything a user's state holds, wiping each secret first.
 *
 * The structure is left empty and may be used again.
 */
void
ac_user_free(
	struct ac_user *user)
{
	struct ac_secret *secret;
	size_t length;
	size_t i;

	/* Wipes the whole room of the accounts and releases it. */
	if (user->accounts != NULL) {
		pk_crypto_wipe(user->accounts, AC_ACCOUNTS_MAX * sizeof(*user->accounts));
		free(user->accounts);
	}

	/* Wipes each named secret with its label. */
	for (i = 0; i < user->secret_count; i++) {
		secret = &user->secrets[i];
		length = strlen(secret->label);
		pk_crypto_wipe(secret->label, length);
		pk_crypto_wipe(secret->data, secret->size);
		free(secret->label);
		free(secret->data);
	}
	free(user->secrets);

	/* Wipes the records kept for a later version, which may hold secrets. */
	for (i = 0; i < user->unknown_count; i++) {
		pk_crypto_wipe(user->unknown[i].data, user->unknown[i].size);
		free(user->unknown[i].data);
	}
	free(user->unknown);

	/* Leaves an empty state behind. */
	memset(user, 0, sizeof(*user));
}

/*
 * Finds the account with an id.
 *
 * Returns NULL when the user has none.  The pointer is good until an account
 * is removed or the state is freed.
 */
struct ac_account *
ac_account_find(
	struct ac_user *user,
	const char *id)
{
	size_t i;
	int differs;

	/* Compares each account's id. */
	for (i = 0; i < user->account_count; i++) {
		differs = strcmp(user->accounts[i].id, id);
		if (differs == 0)
			return &user->accounts[i];
	}

	/* Reports that there is no such account. */
	return NULL;
}

/*
 * Finds the account of a service that names the same person.
 *
 * Returns NULL when the user has none.
 */
struct ac_account *
ac_account_match(
	struct ac_user *user,
	unsigned service,
	const char *subject)
{
	size_t i;
	int differs;

	/* Compares the service and then the service's name for the person. */
	for (i = 0; i < user->account_count; i++) {
		if (user->accounts[i].service != service)
			continue;
		differs = strcmp(user->accounts[i].subject, subject);
		if (differs == 0)
			return &user->accounts[i];
	}

	/* Reports that the person has no account of the service. */
	return NULL;
}

/*
 * Adds an empty account with a fresh random id.
 *
 * Returns 0 with the account, ENOSPC when the user has as many as allowed,
 * ENOMEM, or EIO when no random bytes came.  The accounts do not move while
 * accounts are added.
 */
int
ac_account_add(
	struct ac_user *user,
	struct ac_account **account)
{
	static const char digits[] = "0123456789abcdef";
	uint8_t bytes[AC_ID_BYTES];
	char id[2U * AC_ID_BYTES + 1U];
	struct ac_account *added;
	struct ac_account *same;
	size_t i;
	int error;

	/* Finds the room of one more account. */
	error = account_room(user, &added);
	if (error != 0)
		return error;

	/* Makes an id no account of the user has. */
	do {
		error = pk_crypto_random(bytes, sizeof(bytes));
		if (error != 0)
			return EIO;

		/* Writes the bytes as hexadecimal digits. */
		for (i = 0; i < AC_ID_BYTES; i++) {
			id[2U * i] = digits[bytes[i] >> 4];
			id[2U * i + 1U] = digits[bytes[i] & 0x0fU];
		}
		id[2U * AC_ID_BYTES] = '\0';

		/* Looks for an account that already has the id. */
		same = ac_account_find(user, id);
	} while (same != NULL);

	/* Takes the room for the new account. */
	memcpy(added->id, id, sizeof(id));
	user->account_count++;
	*account = added;

	/* Succeeded: the caller fills in the rest. */
	return 0;
}

/*
 * Removes an account of the user and wipes it.
 *
 * The accounts after it move down, so pointers to accounts are stale.
 */
void
ac_account_remove(
	struct ac_user *user,
	struct ac_account *account)
{
	size_t index;
	size_t after;

	/* Finds the account's place in the array. */
	for (index = 0; index < user->account_count; index++) {
		if (&user->accounts[index] == account)
			break;
	}

	/* Leaves a pointer that is not one of the user's accounts alone. */
	if (index == user->account_count)
		return;

	/* Moves the accounts after it down and wipes the room left over. */
	after = user->account_count - index - 1U;
	if (after != 0)
		memmove(&user->accounts[index], &user->accounts[index + 1U], after * sizeof(*user->accounts));
	user->account_count--;
	pk_crypto_wipe(&user->accounts[user->account_count], sizeof(*user->accounts));
}

/*
 * Saves a secret under a label, replacing the one that was there.
 *
 * Returns 0, EINVAL for a label or a size out of range, ENOSPC when the user
 * has as many secrets as allowed, or ENOMEM.  A failure leaves the state as it
 * was.
 */
int
ac_secret_put(
	struct ac_user *user,
	const char *label,
	const void *data,
	size_t size)
{
	struct ac_secret *secret;
	struct ac_secret *grown;
	unsigned char *bytes;
	char *name;
	size_t length;
	size_t i;
	int differs;
	int error;

	/* Refuses a label that is not plain text of 1 to 639 bytes. */
	error = check_label(label);
	if (error != 0)
		return error;

	/* Refuses an empty secret and one too large. */
	if (size == 0 || size > ACP_NAMED_SECRET_MAX)
		return EINVAL;

	/* Looks for a secret saved under the label. */
	secret = NULL;
	for (i = 0; i < user->secret_count; i++) {
		differs = strcmp(user->secrets[i].label, label);
		if (differs == 0) {
			secret = &user->secrets[i];
			break;
		}
	}

	/* Refuses one more secret than a user may have. */
	if (secret == NULL && user->secret_count >= AC_SECRETS_MAX)
		return ENOSPC;

	/* Copies the secret before anything of the state changes. */
	bytes = malloc(size);
	if (bytes == NULL)
		return ENOMEM;
	memcpy(bytes, data, size);

	/* Replaces the bytes of a secret that is there, wiping the old ones. */
	if (secret != NULL) {
		pk_crypto_wipe(secret->data, secret->size);
		free(secret->data);
		secret->data = bytes;
		secret->size = size;
		return 0;
	}

	/* Copies the label of a new secret. */
	length = strlen(label);
	name = malloc(length + 1U);
	if (name == NULL) {
		pk_crypto_wipe(bytes, size);
		free(bytes);
		return ENOMEM;
	}
	memcpy(name, label, length + 1U);

	/* Grows the array, which holds only pointers and sizes. */
	grown = realloc(user->secrets, (user->secret_count + 1U) * sizeof(*grown));
	if (grown == NULL) {
		pk_crypto_wipe(bytes, size);
		pk_crypto_wipe(name, length);
		free(bytes);
		free(name);
		return ENOMEM;
	}
	user->secrets = grown;

	/* Adds the new secret at the end. */
	secret = &user->secrets[user->secret_count];
	secret->label = name;
	secret->data = bytes;
	secret->size = size;
	user->secret_count++;

	/* Succeeded: the secret is in the state. */
	return 0;
}

/*
 * Finds the secret saved under a label.
 *
 * Returns NULL when there is none.  The pointer is good until a secret is
 * saved or removed, or the state is freed.
 */
const struct ac_secret *
ac_secret_find(
	const struct ac_user *user,
	const char *label)
{
	size_t i;
	int differs;

	/* Compares each label. */
	for (i = 0; i < user->secret_count; i++) {
		differs = strcmp(user->secrets[i].label, label);
		if (differs == 0)
			return &user->secrets[i];
	}

	/* Reports that nothing is saved under the label. */
	return NULL;
}

/*
 * Removes and wipes the secret saved under a label.
 *
 * Returns 0, or ENOENT when there is none.
 */
int
ac_secret_remove(
	struct ac_user *user,
	const char *label)
{
	struct ac_secret *secret;
	size_t length;
	size_t index;
	size_t after;
	int differs;

	/* Finds the secret's place in the array. */
	for (index = 0; index < user->secret_count; index++) {
		differs = strcmp(user->secrets[index].label, label);
		if (differs == 0)
			break;
	}

	/* Reports a label nothing is saved under. */
	if (index == user->secret_count)
		return ENOENT;

	/* Wipes and releases the label and the bytes. */
	secret = &user->secrets[index];
	length = strlen(secret->label);
	pk_crypto_wipe(secret->label, length);
	pk_crypto_wipe(secret->data, secret->size);
	free(secret->label);
	free(secret->data);

	/* Moves the secrets after it down. */
	after = user->secret_count - index - 1U;
	if (after != 0)
		memmove(secret, secret + 1, after * sizeof(*secret));
	user->secret_count--;

	/* Succeeded: the secret is gone. */
	return 0;
}

/*
 * Reads a plaintext of records into a user's state.
 *
 * The records are added to what the state holds.  Returns 0, EINVAL for a
 * record that breaks the form or a limit, or ENOMEM.  On a failure the state
 * holds part of the records and the caller frees it.
 */
int
ac_records_read(
	const void *bytes,
	size_t length,
	struct ac_user *user)
{
	struct acp_reader reader;
	struct acp_item record;
	int found;
	int error;

	/*
	 * A record's header has the form of an item's header, so the records
	 * are walked as items whose tag is the kind.
	 */
	acp_read(&reader, bytes, length);
	for (;;) {
		found = acp_next(&reader, &record);
		if (found < 0)
			return EINVAL;
		if (found == 0)
			break;

		/* Takes the record by its kind. */
		switch (record.tag) {
		case AC_RECORD_ACCOUNT:
			error = read_account(record.data, record.length, user);
			break;
		case AC_RECORD_SECRET:
			error = read_secret(record.data, record.length, user);
			break;
		default:
			error = keep_unknown(user, record.tag, record.data, record.length);
			break;
		}

		/* Stops at the first record that cannot be taken. */
		if (error != 0)
			return error;
	}

	/* Succeeded: every record is in the state. */
	return 0;
}

/*
 * Writes a user's state as a plaintext of records.
 *
 * Returns 0 with the length, EINVAL for an account that cannot be written,
 * ENOSPC when the buffer is too small, or ENOMEM.  The buffer may hold
 * secrets after a failure too, and the caller wipes it.
 */
int
ac_records_write(
	const struct ac_user *user,
	void *bytes,
	size_t size,
	size_t *length)
{
	unsigned char *frame;
	size_t offset;
	size_t i;
	int error;

	/* Refuses counts past what a state can hold. */
	if (user->account_count > AC_ACCOUNTS_MAX || user->secret_count > AC_SECRETS_MAX)
		return EINVAL;

	/* Takes the room in which one record's items are put together. */
	frame = malloc(ACP_FRAME_MAX);
	if (frame == NULL)
		return ENOMEM;

	/* Writes the accounts. */
	offset = 0;
	error = 0;
	for (i = 0; i < user->account_count; i++) {
		error = write_account(&user->accounts[i], frame, bytes, size, &offset);
		if (error != 0)
			goto done;
	}

	/* Writes the named secrets. */
	for (i = 0; i < user->secret_count; i++) {
		error = write_secret(&user->secrets[i], frame, bytes, size, &offset);
		if (error != 0)
			goto done;
	}

	/* Writes back the records of a later version as they came. */
	for (i = 0; i < user->unknown_count; i++) {
		error = put_record(bytes, size, &offset, user->unknown[i].kind, user->unknown[i].data, user->unknown[i].size);
		if (error != 0)
			goto done;
	}

	*length = offset;

done:
	/* Wipes the secrets left in the working room. */
	pk_crypto_wipe(frame, ACP_FRAME_MAX);
	free(frame);

	/* Reports a state that could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the records are in the buffer. */
	return 0;
}

/* Gives the zeroed room of the next account, without counting it yet. */
static int
account_room(
	struct ac_user *user,
	struct ac_account **account)
{
	/* Refuses one more account than a user may have. */
	if (user->account_count >= AC_ACCOUNTS_MAX)
		return ENOSPC;

	/*
	 * The room of every account is taken at once, so that no copy of a
	 * secret is left behind by a move.
	 */
	if (user->accounts == NULL) {
		user->accounts = calloc(AC_ACCOUNTS_MAX, sizeof(*user->accounts));
		if (user->accounts == NULL)
			return ENOMEM;
	}

	/* Empties the room. */
	*account = &user->accounts[user->account_count];
	memset(*account, 0, sizeof(**account));

	/* Succeeded. */
	return 0;
}

/* Checks that a label is plain text of 1 to 639 bytes. */
static int
check_label(
	const char *label)
{
	struct acp_item item;
	char copy[ACP_LABEL_MAX + 1U];
	size_t length;
	int error;

	/* Refuses an empty label and one too long. */
	length = strnlen(label, ACP_LABEL_MAX + 1U);
	if (length == 0 || length > ACP_LABEL_MAX)
		return EINVAL;

	/* Refuses bytes that are not plain text. */
	item.tag = ACP_TAG_LABEL;
	item.data = (const unsigned char *)label;
	item.length = length;
	error = acp_text(&item, copy, sizeof(copy));
	pk_crypto_wipe(copy, sizeof(copy));
	if (error != 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/*
 * Reads one account record.  An account of a service, or with a use, that this
 * version does not know is kept as it came, like a record of an unknown kind:
 * it is not one of the state's accounts and is written back unchanged.
 */
static int
read_account(
	const void *body,
	size_t length,
	struct ac_user *user)
{
	struct ac_account *parsed;
	int foreign;
	int error;

	/* Takes the room the record is read into, before it is known where it goes. */
	parsed = calloc(1, sizeof(*parsed));
	if (parsed == NULL)
		return ENOMEM;

	/* Reads the items, checking their form. */
	foreign = 0;
	error = read_account_items(body, length, parsed, &foreign);

	/* Keeps a later version's account, or adds the account to the state. */
	if (error == 0) {
		if (foreign)
			error = keep_unknown(user, AC_RECORD_ACCOUNT, body, length);
		else
			error = take_account(parsed, user);
	}

	/* Wipes the secret read into the room. */
	pk_crypto_wipe(parsed, sizeof(*parsed));
	free(parsed);

	/* Reports a record that could not be taken. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads the items of an account record into a zeroed account. */
static int
read_account_items(
	const void *body,
	size_t length,
	struct ac_account *account,
	int *foreign)
{
	struct acp_reader reader;
	struct acp_item item;
	uint32_t seen;
	uint32_t bit;
	int found;
	int error;

	/* Takes the record's items one by one. */
	seen = 0;
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found < 0)
			return EINVAL;
		if (found == 0)
			break;

		/* Passes a tag an account record of this version does not hold. */
		if (item.tag >= 32U)
			continue;
		bit = AC_BIT(item.tag);
		if ((AC_ACCOUNT_TAGS & bit) == 0)
			continue;

		/* Refuses a tag that comes twice. */
		if ((seen & bit) != 0)
			return EINVAL;
		seen |= bit;

		/* Fills in the field of the tag. */
		error = read_account_item(&item, account, foreign);
		if (error != 0)
			return error;
	}

	/* Refuses an account without its id or its service. */
	if ((seen & AC_BIT(ACP_TAG_ID)) == 0 || (seen & AC_BIT(ACP_TAG_SERVICE)) == 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Adds an account that was read to the state. */
static int
take_account(
	const struct ac_account *parsed,
	struct ac_user *user)
{
	struct ac_account *account;
	struct ac_account *same;
	int error;

	/* Refuses a second account with the same id. */
	same = ac_account_find(user, parsed->id);
	if (same != NULL)
		return EINVAL;

	/* Finds the room of the account; more than the limit is damage. */
	error = account_room(user, &account);
	if (error == ENOSPC)
		return EINVAL;
	if (error != 0)
		return error;

	/* Copies the account in and counts it. */
	memcpy(account, parsed, sizeof(*account));
	user->account_count++;

	/* Succeeded. */
	return 0;
}

/* Reads one item of an account record into its field; foreign is set for a service or a use this version does not know. */
static int
read_account_item(
	const struct acp_item *item,
	struct ac_account *account,
	int *foreign)
{
	uint32_t number;
	int error;

	/* Fills the field the tag names, within the field's limit. */
	number = 0;
	switch (item->tag) {
	case ACP_TAG_ID:
		error = read_account_id(item, account);
		break;
	case ACP_TAG_SERVICE:
		error = acp_u32(item, &number);
		if (error == 0 &&
		    (number < ACP_SERVICE_MIN ||
		     number > ACP_SERVICE_MAX))
			*foreign = 1;
		account->service = number;
		break;
	case ACP_TAG_USES:
		error = acp_u32(item, &number);
		if (error == 0 && (number & ~ACP_USES_MASK) != 0)
			*foreign = 1;
		account->uses = number;
		break;
	case ACP_TAG_STATE:
		error = acp_u32(item, &number);
		account->state = number;
		break;
	case ACP_TAG_SUBJECT:
		error = acp_text(item, account->subject, sizeof(account->subject));
		break;
	case ACP_TAG_ADDRESS:
		error = acp_text(item, account->address, sizeof(account->address));
		break;
	case ACP_TAG_NAME:
		error = acp_text(item, account->name, sizeof(account->name));
		break;
	case ACP_TAG_USER:
		error = acp_text(item, account->user, sizeof(account->user));
		break;
	case ACP_TAG_SECRET:
		error = read_account_secret(item, account);
		break;
	case ACP_TAG_SCOPES:
		error = acp_text(item, account->scopes, sizeof(account->scopes));
		break;
	case ACP_TAG_CLAIMS:
		error = acp_text(item, account->claims, sizeof(account->claims));
		break;
	case ACP_TAG_CREATED:
		error = read_time(item, &account->created);
		break;
	case ACP_TAG_USED:
		error = read_time(item, &account->used);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports an item the field cannot take. */
	if (error != 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Reads an account id, 32 lower-case hexadecimal digits. */
static int
read_account_id(
	const struct acp_item *item,
	struct ac_account *account)
{
	size_t i;

	/* Refuses another length. */
	if (item->length != ACP_ID_LEN)
		return EINVAL;

	/* Refuses any other character. */
	for (i = 0; i < item->length; i++) {
		if (item->data[i] >= '0' && item->data[i] <= '9')
			continue;
		if (item->data[i] >= 'a' && item->data[i] <= 'f')
			continue;
		return EINVAL;
	}

	/* Copies the digits and ends the string. */
	memcpy(account->id, item->data, ACP_ID_LEN);
	account->id[ACP_ID_LEN] = '\0';

	/* Succeeded. */
	return 0;
}

/*
 * Reads the refresh token or the password of an account.  A password may hold
 * any byte but zero, which the string cannot keep.
 */
static int
read_account_secret(
	const struct acp_item *item,
	struct ac_account *account)
{
	const void *zero;

	/* Refuses a secret longer than the field. */
	if (item->length >= sizeof(account->secret))
		return EINVAL;

	/* Refuses a secret with a zero inside. */
	zero = memchr(item->data, 0, item->length);
	if (zero != NULL)
		return EINVAL;

	/* Copies the secret and ends the string. */
	memcpy(account->secret, item->data, item->length);
	account->secret[item->length] = '\0';

	/* Succeeded. */
	return 0;
}

/* Reads a time, which is never before the epoch. */
static int
read_time(
	const struct acp_item *item,
	int64_t *value)
{
	uint64_t wide;
	int error;

	/* Reads the number. */
	error = acp_u64(item, &wide);
	if (error != 0)
		return EINVAL;

	/* Refuses one a signed time cannot hold. */
	if (wide > (uint64_t)INT64_MAX)
		return EINVAL;
	*value = (int64_t)wide;

	/* Succeeded. */
	return 0;
}

/* Reads one named secret record and saves the secret in the state. */
static int
read_secret(
	const void *body,
	size_t length,
	struct ac_user *user)
{
	struct acp_reader reader;
	struct acp_item item;
	struct acp_item data;
	const struct ac_secret *same;
	char label[ACP_LABEL_MAX + 1U];
	uint32_t seen;
	uint32_t bit;
	int found;
	int error;

	/* Takes the record's items one by one. */
	seen = 0;
	memset(&data, 0, sizeof(data));
	label[0] = '\0';
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found < 0)
			return EINVAL;
		if (found == 0)
			break;

		/* Passes a tag a secret record of this version does not hold. */
		if (item.tag >= 32U)
			continue;
		bit = AC_BIT(item.tag);
		if ((AC_SECRET_TAGS & bit) == 0)
			continue;

		/* Refuses a tag that comes twice. */
		if ((seen & bit) != 0)
			return EINVAL;
		seen |= bit;

		/* Keeps the label, or notes where the secret's bytes are. */
		if (item.tag == ACP_TAG_LABEL) {
			error = acp_text(&item, label, sizeof(label));
			if (error != 0)
				return EINVAL;
		} else {
			data = item;
		}
	}

	/* Refuses a record without both items. */
	if (seen != AC_SECRET_TAGS)
		return EINVAL;

	/* Refuses a second secret under the same label. */
	same = ac_secret_find(user, label);
	if (same != NULL)
		return EINVAL;

	/* Saves the secret; a limit broken in a file is damage. */
	error = ac_secret_put(user, label, data.data, data.length);
	pk_crypto_wipe(label, sizeof(label));
	if (error == ENOSPC)
		return EINVAL;
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Keeps a record of a kind this version does not know. */
static int
keep_unknown(
	struct ac_user *user,
	uint16_t kind,
	const void *data,
	size_t size)
{
	struct ac_unknown *grown;
	struct ac_unknown *unknown;
	unsigned char *bytes;
	size_t room;

	/* Copies the record's content; an empty one still gets a buffer. */
	room = size;
	if (room == 0)
		room = 1;
	bytes = malloc(room);
	if (bytes == NULL)
		return ENOMEM;
	if (size != 0)
		memcpy(bytes, data, size);

	/* Grows the array, which holds only pointers and sizes. */
	grown = realloc(user->unknown, (user->unknown_count + 1U) * sizeof(*grown));
	if (grown == NULL) {
		pk_crypto_wipe(bytes, size);
		free(bytes);
		return ENOMEM;
	}
	user->unknown = grown;

	/* Adds the record at the end. */
	unknown = &user->unknown[user->unknown_count];
	unknown->kind = kind;
	unknown->data = bytes;
	unknown->size = size;
	user->unknown_count++;

	/* Succeeded. */
	return 0;
}

/* Checks that every string of an account ends inside its field. */
static int
account_terminated(
	const struct ac_account *account)
{
	size_t length;

	/* Looks for the end of each string. */
	length = strnlen(account->id, sizeof(account->id));
	if (length == sizeof(account->id))
		return EINVAL;
	length = strnlen(account->subject, sizeof(account->subject));
	if (length == sizeof(account->subject))
		return EINVAL;
	length = strnlen(account->address, sizeof(account->address));
	if (length == sizeof(account->address))
		return EINVAL;
	length = strnlen(account->name, sizeof(account->name));
	if (length == sizeof(account->name))
		return EINVAL;
	length = strnlen(account->user, sizeof(account->user));
	if (length == sizeof(account->user))
		return EINVAL;
	length = strnlen(account->secret, sizeof(account->secret));
	if (length == sizeof(account->secret))
		return EINVAL;
	length = strnlen(account->scopes, sizeof(account->scopes));
	if (length == sizeof(account->scopes))
		return EINVAL;
	length = strnlen(account->claims, sizeof(account->claims));
	if (length == sizeof(account->claims))
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Puts a text item unless the text is empty. */
static void
put_optional_text(
	struct acp_writer *writer,
	uint16_t tag,
	const char *text)
{
	/* Leaves an empty string out of the record. */
	if (text[0] == '\0')
		return;

	/* Puts the string. */
	acp_put_text(writer, tag, text);
}

/* Appends one record, its header and its content, to the plaintext. */
static int
put_record(
	unsigned char *bytes,
	size_t size,
	size_t *offset,
	uint16_t kind,
	const void *data,
	size_t length)
{
	unsigned char *target;
	size_t room;

	/* Refuses a record that does not fit, without adding sizes that could wrap. */
	room = size - *offset;
	if (room < ACP_ITEM_HEADER_SIZE || length > room - ACP_ITEM_HEADER_SIZE)
		return ENOSPC;

	/* Writes the kind, the reserved zero and the length, little endian. */
	target = bytes + *offset;
	target[0] = (unsigned char)(kind & 0xffU);
	target[1] = (unsigned char)((kind >> 8) & 0xffU);
	target[2] = 0;
	target[3] = 0;
	target[4] = (unsigned char)(length & 0xffU);
	target[5] = (unsigned char)((length >> 8) & 0xffU);
	target[6] = (unsigned char)((length >> 16) & 0xffU);
	target[7] = (unsigned char)((length >> 24) & 0xffU);

	/* Writes the content. */
	if (length != 0)
		memcpy(target + ACP_ITEM_HEADER_SIZE, data, length);
	*offset += ACP_ITEM_HEADER_SIZE + length;

	/* Succeeded. */
	return 0;
}

/* Writes one account record. */
static int
write_account(
	const struct ac_account *account,
	unsigned char *frame,
	unsigned char *bytes,
	size_t size,
	size_t *offset)
{
	struct acp_writer writer;
	size_t length;
	int error;

	/* Refuses a string that runs past its field, or a time before the epoch. */
	error = account_terminated(account);
	if (error != 0)
		return error;
	if (account->created < 0 || account->used < 0)
		return EINVAL;

	/* Refuses a service or a use that the next read would not count as an account. */
	if (account->service < ACP_SERVICE_MIN || account->service > ACP_SERVICE_MAX)
		return EINVAL;
	if ((account->uses & ~ACP_USES_MASK) != 0)
		return EINVAL;

	/* Puts the items together with the protocol's writer. */
	acp_begin(&writer, frame, ACP_FRAME_MAX, 0, 0);
	acp_put_text(&writer, ACP_TAG_ID, account->id);
	acp_put_u32(&writer, ACP_TAG_SERVICE, account->service);
	acp_put_u32(&writer, ACP_TAG_USES, account->uses);
	acp_put_u32(&writer, ACP_TAG_STATE, account->state);
	put_optional_text(&writer, ACP_TAG_SUBJECT, account->subject);
	put_optional_text(&writer, ACP_TAG_ADDRESS, account->address);
	put_optional_text(&writer, ACP_TAG_NAME, account->name);
	put_optional_text(&writer, ACP_TAG_USER, account->user);
	put_optional_text(&writer, ACP_TAG_SECRET, account->secret);
	put_optional_text(&writer, ACP_TAG_SCOPES, account->scopes);
	put_optional_text(&writer, ACP_TAG_CLAIMS, account->claims);
	acp_put_u64(&writer, ACP_TAG_CREATED, (uint64_t)account->created);
	acp_put_u64(&writer, ACP_TAG_USED, (uint64_t)account->used);
	length = acp_end(&writer);
	if (length == 0)
		return EINVAL;

	/* Appends the items, without the frame's header, as one record. */
	error = put_record(bytes, size, offset, AC_RECORD_ACCOUNT, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes one named secret record. */
static int
write_secret(
	const struct ac_secret *secret,
	unsigned char *frame,
	unsigned char *bytes,
	size_t size,
	size_t *offset)
{
	struct acp_writer writer;
	size_t length;
	int error;

	/* Puts the label and the secret together with the protocol's writer. */
	acp_begin(&writer, frame, ACP_FRAME_MAX, 0, 0);
	acp_put_text(&writer, ACP_TAG_LABEL, secret->label);
	acp_put_bytes(&writer, ACP_TAG_SECRET, secret->data, secret->size);
	length = acp_end(&writer);
	if (length == 0)
		return EINVAL;

	/* Appends the items, without the frame's header, as one record. */
	error = put_record(bytes, size, offset, AC_RECORD_SECRET, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
