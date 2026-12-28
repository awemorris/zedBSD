/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads and writes the encrypted files of the users (vault.h).
 *
 * The MAC is checked before anything is decrypted.  A file whose content is
 * damaged is renamed to "<uid>.bad" and the user starts empty; a file that
 * cannot be read at all is left as it is.  Every buffer of plaintext or key
 * is wiped before it is released.  Only the uid is logged.
 */

#include "vault.h"
#include "key.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

/* The parts of the file's form. */
#define VAULT_HEAD_SIZE		8U
#define VAULT_WORD_SIZE		4U
#define VAULT_IV_SIZE		16U
#define VAULT_MAC_SIZE		32U
#define VAULT_BLOCK_SIZE	16U

/* The longest login name. */
#define VAULT_LOGIN_MAX		64U

/* The bytes of a file around its ciphertext, for a name of a length. */
#define VAULT_OVERHEAD(name)	(VAULT_HEAD_SIZE + 3U * VAULT_WORD_SIZE + (name) + VAULT_IV_SIZE + VAULT_MAC_SIZE)

/* The smallest file: a name of one byte and one block of ciphertext. */
#define VAULT_FILE_MIN		(VAULT_OVERHEAD(1U) + VAULT_BLOCK_SIZE)

/* The room of a file name: a uid in decimal and a suffix. */
#define VAULT_NAME_SIZE		32U

/* The room of the text a key is derived with: the words, a uid and a name. */
#define VAULT_INFO_SIZE		128U

/*
 * The 8 bytes a user's file starts with.  It is constant.
 */
static const unsigned char vault_head[VAULT_HEAD_SIZE] = { 'K', 'L', 'A', 'C', 'C', 'T', '1', '\n' };

/*
 * The salt the file keys are derived with.  It is constant.
 */
static const unsigned char vault_salt[10] = { 'a', 'c', 'c', 'o', 'u', 'n', 't', 'd', ' ', '1' };

static void vault_name(char *name, uid_t uid, const char *suffix);
static void put32(unsigned char *bytes, uint32_t value);
static uint32_t get32(const unsigned char *bytes);
static int derive_keys(const unsigned char *key, uid_t uid, const char *login, unsigned char *encrypt, unsigned char *mac);
static int decode(const unsigned char *key, const unsigned char *bytes, size_t size, struct ac_user *user);
static int decrypt_records(const unsigned char *key, const unsigned char *iv, const unsigned char *cipher, size_t size, struct ac_user *user);
static int set_aside(int directory, uid_t uid);
static int check_readable(const unsigned char *plain, size_t length);
static int encode(const unsigned char *key, const struct ac_user *user, unsigned char *plain, size_t room, unsigned char **bytes, size_t *size);

/*
 * Reads a user's file into an empty state.
 *
 * Returns 0 with the state, which is empty with on_disk 0 when the user has no
 * file or had a damaged one (renamed to "<uid>.bad" and logged).  Any other
 * value is the errno of a file that could not be read: nothing was moved or
 * changed, and the state is left empty without a name, so it cannot be
 * written.
 */
int
ac_vault_read(
	int directory,
	const unsigned char key[32],
	uid_t uid,
	const char *login,
	struct ac_user *user)
{
	char name[VAULT_NAME_SIZE];
	struct stat state;
	unsigned char *bytes;
	size_t length;
	size_t size;
	int file;
	int error;

	/* Starts with an empty state of the user. */
	memset(user, 0, sizeof(*user));
	length = strnlen(login, VAULT_LOGIN_MAX + 1U);
	if (length == 0 || length > VAULT_LOGIN_MAX)
		return EINVAL;
	user->uid = uid;
	memcpy(user->login, login, length + 1U);

	/* Opens the user's file; a user without one is empty. */
	vault_name(name, uid, "");
	error = ac_file_open(directory, name, &file, &state);
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		ac_user_free(user);
		return error;
	}

	/* Takes a size no file of this form has as damage, without reading it. */
	bytes = NULL;
	size = 0;
	error = EBADMSG;
	if (state.st_size >= (off_t)VAULT_FILE_MIN && state.st_size <= (off_t)AC_FILE_MAX) {
		/* Reads the whole file and decodes it. */
		size = (size_t)state.st_size;
		bytes = malloc(size);
		error = ENOMEM;
		if (bytes != NULL) {
			error = ac_file_read(file, bytes, size);

			/* A failing device must not pass for a damaged file. */
			if (error == EBADMSG)
				error = EIO;
		}
		if (error == 0)
			error = decode(key, bytes, size, user);
	}
	(void)close(file);
	free(bytes);

	/* Remembers which file the state came from. */
	if (error == 0) {
		user->on_disk = 1;
		user->inode = state.st_ino;
		user->changed = state.st_mtim;
		return 0;
	}

	/* Drops whatever part of a failed read the state took. */
	ac_user_free(user);
	if (error != EBADMSG)
		return error;

	/* Moves a damaged file out of the way. */
	error = set_aside(directory, uid);
	if (error != 0)
		return error;
	syslog(LOG_WARNING, "the account file of user %lu is damaged and was set aside", (unsigned long)uid);

	/* Succeeded: the user starts empty. */
	user->uid = uid;
	memcpy(user->login, login, length + 1U);
	return 0;
}

/*
 * Tells whether the user's file is still the one the state came from.
 *
 * Returns 0 when it is (for a state that never had a file: there is still
 * none), ESTALE when it was removed, replaced or made, or the errno of the
 * look.
 */
int
ac_vault_same(
	int directory,
	const struct ac_user *user)
{
	char name[VAULT_NAME_SIZE];
	struct stat state;
	int result;

	/* Looks at the file under the user's name. */
	vault_name(name, user->uid, "");
	result = fstatat(directory, name, &state, AT_SYMLINK_NOFOLLOW);
	if (result != 0) {
		if (errno != ENOENT)
			return errno;

		/* A file that was there is gone. */
		if (user->on_disk != 0)
			return ESTALE;
		return 0;
	}

	/* A file appeared where the state had none. */
	if (user->on_disk == 0)
		return ESTALE;

	/* Another file, or the same one written since. */
	if (state.st_ino != user->inode)
		return ESTALE;
	if (state.st_mtim.tv_sec != user->changed.tv_sec || state.st_mtim.tv_nsec != user->changed.tv_nsec)
		return ESTALE;

	/* Succeeded: the state still belongs to the file. */
	return 0;
}

/*
 * Writes a user's state to the user's file.
 *
 * Returns 0, ESTALE when the file the state came from is gone or changed (the
 * caller drops the state), ENOENT for a user without a file unless create is
 * set, ENOSPC when the file would pass 1 MiB, EINVAL for a state that could
 * not be read back, or the errno of the failure.  Before the new file is in
 * place the old one is as it was.
 */
int
ac_vault_write(
	int directory,
	const unsigned char key[32],
	struct ac_user *user,
	int create)
{
	char name[VAULT_NAME_SIZE];
	char temporary[VAULT_NAME_SIZE];
	struct stat state;
	unsigned char *plain;
	unsigned char *bytes;
	size_t length;
	size_t room;
	size_t size;
	int error;

	/* Refuses a state without a name. */
	length = strnlen(user->login, sizeof(user->login));
	if (length == 0 || length > VAULT_LOGIN_MAX)
		return EINVAL;

	/* Writes over a file only when it is still the one that was read. */
	if (user->on_disk != 0) {
		error = ac_vault_same(directory, user);
		if (error != 0)
			return error;
	} else if (create == 0) {
		return ENOENT;
	}

	/* Takes room for the largest plaintext a file can hold with its padding. */
	room = AC_FILE_MAX - VAULT_OVERHEAD(length);
	room -= room % VAULT_BLOCK_SIZE;
	plain = malloc(room);
	if (plain == NULL)
		return ENOMEM;

	/* Puts the records into the file's form and wipes the plaintext. */
	bytes = NULL;
	size = 0;
	error = encode(key, user, plain, room, &bytes, &size);
	pk_crypto_wipe(plain, room);
	free(plain);
	if (error != 0)
		return error;

	/* Replaces the user's file. */
	vault_name(name, user->uid, "");
	vault_name(temporary, user->uid, ".new");
	error = ac_file_replace(directory, name, temporary, bytes, size, &state);
	free(bytes);
	if (error != 0)
		return error;

	/* Remembers the file the state now belongs to. */
	user->on_disk = 1;
	user->inode = state.st_ino;
	user->changed = state.st_mtim;

	/* Succeeded: the state is saved. */
	return 0;
}

/* Makes the name of a user's file: the uid in decimal and a suffix. */
static void
vault_name(
	char *name,
	uid_t uid,
	const char *suffix)
{
	/* The room holds any uid with any suffix used here. */
	(void)snprintf(name, VAULT_NAME_SIZE, "%lu%s", (unsigned long)uid, suffix);
}

/* Writes a 32-bit number little endian. */
static void
put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* Stores the low byte first. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}

/* Reads a 32-bit little endian number. */
static uint32_t
get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Joins the four bytes. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8;
	value |= (uint32_t)bytes[2] << 16;
	value |= (uint32_t)bytes[3] << 24;

	/* Reports the number. */
	return value;
}

/* Derives a user's encryption key and MAC key from the machine key. */
static int
derive_keys(
	const unsigned char *key,
	uid_t uid,
	const char *login,
	unsigned char *encrypt,
	unsigned char *mac)
{
	char info[VAULT_INFO_SIZE];
	int error;

	/* Derives the encryption key for this uid and name. */
	(void)snprintf(info, sizeof(info), "file enc %lu %s", (unsigned long)uid, login);
	error = pk_crypto_hkdf_sha256(vault_salt, sizeof(vault_salt), key, AC_KEY_SIZE, info, encrypt, PK_AES256_KEY_SIZE);
	if (error != 0)
		return EIO;

	/* Derives the MAC key for this uid and name. */
	(void)snprintf(info, sizeof(info), "file mac %lu %s", (unsigned long)uid, login);
	error = pk_crypto_hkdf_sha256(vault_salt, sizeof(vault_salt), key, AC_KEY_SIZE, info, mac, PK_SHA256_SIZE);
	if (error != 0)
		return EIO;

	/* Succeeded. */
	return 0;
}

/*
 * Checks a file's head, name, lengths and MAC, and only then decrypts it into
 * the state.  Returns 0, EBADMSG for damage, or the errno of a failure that
 * says nothing about the file.
 */
static int
decode(
	const unsigned char *key,
	const unsigned char *bytes,
	size_t size,
	struct ac_user *user)
{
	unsigned char encrypt[PK_AES256_KEY_SIZE];
	unsigned char mac_key[PK_SHA256_SIZE];
	unsigned char mac[PK_SHA256_SIZE];
	const unsigned char *iv;
	size_t offset;
	size_t name_length;
	size_t login_length;
	size_t cipher_length;
	uint32_t uid;
	int differs;
	int equal;
	int error;

	/* Refuses another head. */
	differs = memcmp(bytes, vault_head, VAULT_HEAD_SIZE);
	if (differs != 0)
		return EBADMSG;
	offset = VAULT_HEAD_SIZE;

	/* Refuses a file of another uid or with a name of a wrong length. */
	uid = get32(bytes + offset);
	offset += VAULT_WORD_SIZE;
	name_length = get32(bytes + offset);
	offset += VAULT_WORD_SIZE;
	if (uid != (uint32_t)user->uid)
		return EBADMSG;
	if (name_length == 0 ||
	    name_length > VAULT_LOGIN_MAX ||
	    size < VAULT_OVERHEAD(name_length))
		return EBADMSG;

	/* Refuses another name. */
	login_length = strlen(user->login);
	if (name_length != login_length)
		return EBADMSG;
	differs = memcmp(bytes + offset, user->login, name_length);
	if (differs != 0)
		return EBADMSG;
	offset += name_length;

	/* Refuses a ciphertext length that is not what the file holds. */
	cipher_length = get32(bytes + offset);
	offset += VAULT_WORD_SIZE;
	if (cipher_length != size - VAULT_OVERHEAD(name_length))
		return EBADMSG;
	if (cipher_length == 0 || cipher_length % VAULT_BLOCK_SIZE != 0)
		return EBADMSG;
	iv = bytes + offset;
	offset += VAULT_IV_SIZE;

	/* Derives the user's keys. */
	error = derive_keys(key, user->uid, user->login, encrypt, mac_key);
	if (error != 0)
		goto done;

	/* Checks the MAC over everything before it, before decrypting. */
	error = pk_crypto_hmac_sha256(mac_key, sizeof(mac_key), bytes, size - VAULT_MAC_SIZE, mac);
	if (error != 0) {
		error = EIO;
		goto done;
	}
	equal = pk_crypto_equal(mac, bytes + size - VAULT_MAC_SIZE, VAULT_MAC_SIZE);
	if (equal == 0) {
		error = EBADMSG;
		goto done;
	}

	/* Decrypts the records into the state. */
	error = decrypt_records(encrypt, iv, bytes + offset, cipher_length, user);

done:
	/* Wipes the keys. */
	pk_crypto_wipe(encrypt, sizeof(encrypt));
	pk_crypto_wipe(mac_key, sizeof(mac_key));
	pk_crypto_wipe(mac, sizeof(mac));

	/* Reports why the file could not be decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the state holds the file's records. */
	return 0;
}

/* Decrypts a ciphertext, takes off its padding and reads its records. */
static int
decrypt_records(
	const unsigned char *key,
	const unsigned char *iv,
	const unsigned char *cipher,
	size_t size,
	struct ac_user *user)
{
	unsigned char *plain;
	size_t padding;
	size_t i;
	int error;

	/* Takes room for the plaintext. */
	plain = malloc(size);
	if (plain == NULL)
		return ENOMEM;

	/* Decrypts the blocks. */
	error = pk_crypto_aes256_cbc(0, key, iv, cipher, size, plain);
	if (error != 0) {
		error = EIO;
		goto done;
	}

	/* Refuses padding PKCS#7 does not make. */
	padding = plain[size - 1U];
	if (padding == 0 || padding > VAULT_BLOCK_SIZE) {
		error = EBADMSG;
		goto done;
	}
	for (i = size - padding; i < size; i++) {
		if (plain[i] != (unsigned char)padding) {
			error = EBADMSG;
			goto done;
		}
	}

	/* Reads the records; a record that breaks the form is damage. */
	error = ac_records_read(plain, size - padding, user);
	if (error == EINVAL)
		error = EBADMSG;

done:
	/* Wipes the plaintext. */
	pk_crypto_wipe(plain, size);
	free(plain);

	/* Reports why the records could not be taken. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Renames a damaged file to "<uid>.bad", over an earlier one. */
static int
set_aside(
	int directory,
	uid_t uid)
{
	char name[VAULT_NAME_SIZE];
	char bad[VAULT_NAME_SIZE];
	int result;

	/* Renames the file. */
	vault_name(name, uid, "");
	vault_name(bad, uid, ".bad");
	result = renameat(directory, name, directory, bad);
	if (result != 0)
		return errno;

	/*
	 * Makes the rename durable if it can.  The file is out of the way either
	 * way; a rename that is lost is made again by the next read.
	 */
	(void)fsync(directory);

	/* Succeeded. */
	return 0;
}

/*
 * Reads back a plaintext about to be saved, so that nothing is written that
 * the next read would take as damage.
 */
static int
check_readable(
	const unsigned char *plain,
	size_t length)
{
	struct ac_user copy;
	int error;

	/* Reads the records into a state of its own and drops it. */
	memset(&copy, 0, sizeof(copy));
	error = ac_records_read(plain, length, &copy);
	ac_user_free(&copy);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes the content of a user's file from the state.  plain is the caller's
 * working room of room bytes, a whole number of blocks, which the caller wipes.
 */
static int
encode(
	const unsigned char *key,
	const struct ac_user *user,
	unsigned char *plain,
	size_t room,
	unsigned char **bytes,
	size_t *size)
{
	unsigned char encrypt[PK_AES256_KEY_SIZE];
	unsigned char mac_key[PK_SHA256_SIZE];
	unsigned char *made;
	unsigned char *iv;
	size_t name_length;
	size_t cipher_length;
	size_t length;
	size_t total;
	size_t offset;
	int error;

	/* Writes the records, leaving at least one byte for the padding. */
	error = ac_records_write(user, plain, room - 1U, &length);
	if (error != 0)
		return error;
	error = check_readable(plain, length);
	if (error != 0)
		return error;

	/* Pads to whole blocks as PKCS#7 does. */
	cipher_length = (length / VAULT_BLOCK_SIZE + 1U) * VAULT_BLOCK_SIZE;
	memset(plain + length, (int)(cipher_length - length), cipher_length - length);

	/* Takes room for the whole file. */
	name_length = strlen(user->login);
	total = VAULT_OVERHEAD(name_length) + cipher_length;
	made = malloc(total);
	if (made == NULL)
		return ENOMEM;

	/* Writes the head, the uid, the name and the ciphertext's length. */
	memcpy(made, vault_head, VAULT_HEAD_SIZE);
	offset = VAULT_HEAD_SIZE;
	put32(made + offset, (uint32_t)user->uid);
	offset += VAULT_WORD_SIZE;
	put32(made + offset, (uint32_t)name_length);
	offset += VAULT_WORD_SIZE;
	memcpy(made + offset, user->login, name_length);
	offset += name_length;
	put32(made + offset, (uint32_t)cipher_length);
	offset += VAULT_WORD_SIZE;

	/* Takes a new IV for every write. */
	iv = made + offset;
	error = pk_crypto_random(iv, VAULT_IV_SIZE);
	if (error != 0) {
		error = EIO;
		goto done;
	}
	offset += VAULT_IV_SIZE;

	/* Encrypts the records. */
	error = derive_keys(key, user->uid, user->login, encrypt, mac_key);
	if (error != 0)
		goto done;
	error = pk_crypto_aes256_cbc(1, encrypt, iv, plain, cipher_length, made + offset);
	if (error != 0) {
		error = EIO;
		goto done;
	}
	offset += cipher_length;

	/* Seals everything written so far with the MAC. */
	error = pk_crypto_hmac_sha256(mac_key, sizeof(mac_key), made, offset, made + offset);
	if (error != 0)
		error = EIO;

done:
	/* Wipes the keys. */
	pk_crypto_wipe(encrypt, sizeof(encrypt));
	pk_crypto_wipe(mac_key, sizeof(mac_key));

	/* Reports why the file could not be made. */
	if (error != 0) {
		free(made);
		return error;
	}

	/* Succeeded: the caller owns the content. */
	*bytes = made;
	*size = total;
	return 0;
}
