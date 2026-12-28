/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the account daemon's storage: the machine key, the users'
 * encrypted files and the accounts and secrets in them.
 *
 * The test makes and opens files with its own code, written from the file's
 * definition, so that the module is held to the form and not to itself.  It
 * takes the place of syslog to see what is logged.  It works in new
 * directories under the one given and removes nothing.
 *
 *   accountd-vault-host-test DIRECTORY SCENARIO
 */

#include "userland/base/libpasskey/crypto.h"
#include "userland/desktop/accountd/key.h"
#include "userland/desktop/accountd/protocol.h"
#include "userland/desktop/accountd/records.h"
#include "userland/desktop/accountd/vault.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

/* The user the test stores for. */
#define USER_ID		1000
#define USER_NAME	"alice"
#define USER_FILE	"1000"
#define USER_BAD	"1000.bad"

/* The room of a plaintext or a file the test puts together. */
#define ROOM		(2U * 1024U * 1024U)

/* Counts a failed expectation with its line and text. */
#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)

/* A run of bytes being put together. */
struct buffer {
	unsigned char *bytes;
	size_t length;
};

/* The fields of one account record the test writes; a NULL string is left out. */
struct craft {
	const char *id;
	uint32_t service;
	uint32_t uses;
	const char *subject;
	const char *address;
	const char *name;
	const char *user;
	const char *secret;
	const char *scopes;
	const char *claims;
};

/* How many expectations failed; the exit status reports it. */
static unsigned failures;

/* How many lines were logged, and the last one. */
static unsigned logged;
static char logged_line[512];

/* The machine key of the scenarios, set by each from a fixed pattern. */
static unsigned char machine_key[32];

static void check(int good, int line, const char *text);
static int make_directory(const char *base, const char *name);
static void put_file(int directory, const char *name, const void *data, size_t size, mode_t mode);
static unsigned char *get_file(int directory, const char *name, size_t *size);
static int file_exists(int directory, const char *name);
static void append(struct buffer *buffer, const void *data, size_t size);
static void append16(struct buffer *buffer, uint16_t value);
static void append32(struct buffer *buffer, uint32_t value);
static void append_item(struct buffer *buffer, uint16_t tag, const void *data, size_t size);
static void append_number(struct buffer *buffer, uint16_t tag, uint32_t value);
static void append_text(struct buffer *buffer, uint16_t tag, const char *text);
static void append_record(struct buffer *buffer, uint16_t kind, const struct buffer *content);
static void append_account(struct buffer *plain, const struct craft *craft);
static void append_secret(struct buffer *plain, const char *label, const void *data, size_t size);
static void file_key(const char *what, uid_t uid, const char *login, const unsigned char *key, unsigned char *out);
static void make_file(struct buffer *file, uid_t uid, const char *login, const unsigned char *key, const unsigned char *padded, size_t size);
static void make_padded_file(struct buffer *file, const struct buffer *plain);
static size_t open_file(const unsigned char *file, size_t size, const char *login, unsigned char *plain);
static const unsigned char *search(const unsigned char *bytes, size_t size, const void *needle, size_t length);
static char *filled(size_t length, char byte);
static void expect_damaged(int directory, const void *bytes, size_t size, const char *what);
static void expect_damaged_plain(int directory, const struct buffer *plain, const char *what);
static void fill_account(struct ac_account *account, unsigned number);
static void key_scenario(const char *base);
static void round_scenario(const char *base);
static void calls_scenario(const char *base);
static void refuse_scenario(const char *base);
static void flip_scenario(const char *base);
static void other_scenario(const char *base);
static void limit_scenario(const char *base);
static void unknown_scenario(const char *base);
static void foreign_scenario(const char *base);
static void disk_scenario(const char *base);
static void size_scenario(const char *base);
static void unreadable_scenario(const char *base);
static void stale_scenario(const char *base);

/* Takes the place of the system's log, to see what the module says. */
void
syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;

	(void)priority;
	va_start(arguments, format);
	(void)vsnprintf(logged_line, sizeof(logged_line), format, arguments);
	va_end(arguments);
	logged++;
}

/* Runs one scenario. */
int
main(
	int argc,
	char **argv)
{
	static const struct {
		const char *name;
		void (*run)(const char *base);
	} scenarios[] = {
		{ "key", key_scenario },
		{ "round", round_scenario },
		{ "calls", calls_scenario },
		{ "refuse", refuse_scenario },
		{ "flip", flip_scenario },
		{ "other", other_scenario },
		{ "limit", limit_scenario },
		{ "unknown", unknown_scenario },
		{ "foreign", foreign_scenario },
		{ "disk", disk_scenario },
		{ "size", size_scenario },
		{ "unreadable", unreadable_scenario },
		{ "stale", stale_scenario }
	};
	char base[4096];
	char *made;
	size_t i;
	int differs;

	if (argc != 3)
		return 2;

	/* A new directory of this run, so that nothing has to be removed. */
	(void)snprintf(base, sizeof(base), "%s/%s-XXXXXX", argv[1], argv[2]);
	made = mkdtemp(base);
	if (made == NULL) {
		perror("mkdtemp");
		return 2;
	}
	for (i = 0; i < sizeof(machine_key); i++)
		machine_key[i] = (unsigned char)(i * 7U + 1U);

	/* The scenario of the name. */
	for (i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
		differs = strcmp(argv[2], scenarios[i].name);
		if (differs != 0)
			continue;
		scenarios[i].run(base);
		printf("%s: %u failures\n", argv[2], failures);
		if (failures != 0)
			return 1;
		return 0;
	}

	fprintf(stderr, "no scenario %s\n", argv[2]);
	return 2;
}

/* Counts and reports a failed expectation. */
static void
check(
	int good,
	int line,
	const char *text)
{
	if (good)
		return;
	failures++;
	if (failures <= 40U)
		printf("FAIL line %d: %s\n", line, text);
}

/* Makes a directory under the base and opens it. */
static int
make_directory(
	const char *base,
	const char *name)
{
	char path[4096];
	int directory;

	(void)snprintf(path, sizeof(path), "%s/%s", base, name);
	if (mkdir(path, 0700) != 0) {
		perror(path);
		exit(2);
	}
	directory = open(path, O_RDONLY | O_DIRECTORY);
	if (directory < 0) {
		perror(path);
		exit(2);
	}
	return directory;
}

/* Writes a file of the test's own content. */
static void
put_file(
	int directory,
	const char *name,
	const void *data,
	size_t size,
	mode_t mode)
{
	int file;
	ssize_t written;

	file = openat(directory, name, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (file < 0) {
		perror(name);
		exit(2);
	}
	written = 0;
	if (size != 0)
		written = write(file, data, size);
	if (written != (ssize_t)size || fchmod(file, mode) != 0 || close(file) != 0) {
		perror(name);
		exit(2);
	}
}

/* Reads a whole file; NULL with size 0 when there is none. */
static unsigned char *
get_file(
	int directory,
	const char *name,
	size_t *size)
{
	struct stat state;
	unsigned char *bytes;
	int file;

	*size = 0;
	file = openat(directory, name, O_RDONLY);
	if (file < 0)
		return NULL;
	if (fstat(file, &state) != 0)
		exit(2);
	bytes = malloc((size_t)state.st_size + 1U);
	if (bytes == NULL)
		exit(2);
	if (read(file, bytes, (size_t)state.st_size) != (ssize_t)state.st_size)
		exit(2);
	(void)close(file);
	*size = (size_t)state.st_size;
	return bytes;
}

/* Tells whether a name is in the directory. */
static int
file_exists(
	int directory,
	const char *name)
{
	struct stat state;

	return fstatat(directory, name, &state, AT_SYMLINK_NOFOLLOW) == 0;
}

/* Appends bytes. */
static void
append(
	struct buffer *buffer,
	const void *data,
	size_t size)
{
	if (buffer->bytes == NULL) {
		buffer->bytes = malloc(ROOM);
		if (buffer->bytes == NULL)
			exit(2);
	}
	if (size > ROOM - buffer->length)
		exit(2);
	if (size != 0)
		memcpy(buffer->bytes + buffer->length, data, size);
	buffer->length += size;
}

/* Appends a little endian 16-bit number. */
static void
append16(
	struct buffer *buffer,
	uint16_t value)
{
	unsigned char bytes[2];

	bytes[0] = (unsigned char)value;
	bytes[1] = (unsigned char)(value >> 8);
	append(buffer, bytes, 2U);
}

/* Appends a little endian 32-bit number. */
static void
append32(
	struct buffer *buffer,
	uint32_t value)
{
	append16(buffer, (uint16_t)value);
	append16(buffer, (uint16_t)(value >> 16));
}

/* Appends one item: tag, zero, length, bytes. */
static void
append_item(
	struct buffer *buffer,
	uint16_t tag,
	const void *data,
	size_t size)
{
	append16(buffer, tag);
	append16(buffer, 0);
	append32(buffer, (uint32_t)size);
	append(buffer, data, size);
}

/* Appends a 32-bit number as an item. */
static void
append_number(
	struct buffer *buffer,
	uint16_t tag,
	uint32_t value)
{
	unsigned char bytes[4];

	bytes[0] = (unsigned char)value;
	bytes[1] = (unsigned char)(value >> 8);
	bytes[2] = (unsigned char)(value >> 16);
	bytes[3] = (unsigned char)(value >> 24);
	append_item(buffer, tag, bytes, 4U);
}

/* Appends a string as an item; NULL appends nothing. */
static void
append_text(
	struct buffer *buffer,
	uint16_t tag,
	const char *text)
{
	if (text != NULL)
		append_item(buffer, tag, text, strlen(text));
}

/* Appends one record: kind, zero, length, content. */
static void
append_record(
	struct buffer *buffer,
	uint16_t kind,
	const struct buffer *content)
{
	append_item(buffer, kind, content->bytes, content->length);
}

/* Appends an account record. */
static void
append_account(
	struct buffer *plain,
	const struct craft *craft)
{
	struct buffer content = { NULL, 0 };

	append_text(&content, ACP_TAG_ID, craft->id);
	append_number(&content, ACP_TAG_SERVICE, craft->service);
	append_number(&content, ACP_TAG_USES, craft->uses);
	append_text(&content, ACP_TAG_SUBJECT, craft->subject);
	append_text(&content, ACP_TAG_ADDRESS, craft->address);
	append_text(&content, ACP_TAG_NAME, craft->name);
	append_text(&content, ACP_TAG_USER, craft->user);
	append_text(&content, ACP_TAG_SECRET, craft->secret);
	append_text(&content, ACP_TAG_SCOPES, craft->scopes);
	append_text(&content, ACP_TAG_CLAIMS, craft->claims);
	append_record(plain, 1U, &content);
	free(content.bytes);
}

/* Appends a named secret record. */
static void
append_secret(
	struct buffer *plain,
	const char *label,
	const void *data,
	size_t size)
{
	struct buffer content = { NULL, 0 };

	append_text(&content, ACP_TAG_LABEL, label);
	append_item(&content, ACP_TAG_SECRET, data, size);
	append_record(plain, 2U, &content);
	free(content.bytes);
}

/* Derives one of a user's file keys as the file's definition says. */
static void
file_key(
	const char *what,
	uid_t uid,
	const char *login,
	const unsigned char *key,
	unsigned char *out)
{
	char info[160];

	(void)snprintf(info, sizeof(info), "file %s %lu %s", what, (unsigned long)uid, login);
	if (pk_crypto_hkdf_sha256((const uint8_t *)"accountd 1", 10U, key, 32U, info, out, 32U) != 0)
		exit(2);
}

/* Makes a sealed file around a plaintext that already has its padding. */
static void
make_file(
	struct buffer *file,
	uid_t uid,
	const char *login,
	const unsigned char *key,
	const unsigned char *padded,
	size_t size)
{
	unsigned char encrypt[32];
	unsigned char mac_key[32];
	unsigned char mac[32];
	unsigned char iv[16];
	unsigned char *cipher;

	file_key("enc", uid, login, key, encrypt);
	file_key("mac", uid, login, key, mac_key);
	cipher = malloc(size + 16U);
	if (cipher == NULL || pk_crypto_random(iv, sizeof(iv)) != 0)
		exit(2);
	if (size % 16U == 0) {
		if (pk_crypto_aes256_cbc(1, encrypt, iv, padded, size, cipher) != 0)
			exit(2);
	} else {
		memcpy(cipher, padded, size);
	}
	append(file, "KLACCT1\n", 8U);
	append32(file, (uint32_t)uid);
	append32(file, (uint32_t)strlen(login));
	append(file, login, strlen(login));
	append32(file, (uint32_t)size);
	append(file, iv, sizeof(iv));
	append(file, cipher, size);
	if (pk_crypto_hmac_sha256(mac_key, 32U, file->bytes, file->length, mac) != 0)
		exit(2);
	append(file, mac, sizeof(mac));
	free(cipher);
}

/* Pads a plaintext as PKCS#7 does and seals it for the test's user. */
static void
make_padded_file(
	struct buffer *file,
	const struct buffer *plain)
{
	struct buffer padded = { NULL, 0 };
	unsigned char fill[16];
	size_t count;

	append(&padded, plain->bytes, plain->length);
	count = 16U - plain->length % 16U;
	memset(fill, (int)count, sizeof(fill));
	append(&padded, fill, count);
	make_file(file, USER_ID, USER_NAME, machine_key, padded.bytes, padded.length);
	free(padded.bytes);
}

/* Opens a file the module wrote and gives the plaintext's length, 0 when it does not check. */
static size_t
open_file(
	const unsigned char *file,
	size_t size,
	const char *login,
	unsigned char *plain)
{
	unsigned char encrypt[32];
	unsigned char mac_key[32];
	unsigned char mac[32];
	size_t name_length;
	size_t cipher_length;
	size_t offset;

	name_length = strlen(login);
	offset = 8U + 4U + 4U + name_length + 4U;
	if (size < offset + 16U + 16U + 32U)
		return 0;
	cipher_length = size - offset - 16U - 32U;
	file_key("enc", USER_ID, login, machine_key, encrypt);
	file_key("mac", USER_ID, login, machine_key, mac_key);
	if (memcmp(file, "KLACCT1\n", 8U) != 0 || memcmp(file + 16U, login, name_length) != 0)
		return 0;
	if (pk_crypto_hmac_sha256(mac_key, 32U, file, size - 32U, mac) != 0 || memcmp(mac, file + size - 32U, 32U) != 0)
		return 0;
	if (cipher_length % 16U != 0 ||
	    pk_crypto_aes256_cbc(0, encrypt, file + offset, file + offset + 16U, cipher_length, plain) != 0)
		return 0;
	return cipher_length - plain[cipher_length - 1U];
}

/* Finds bytes in bytes. */
static const unsigned char *
search(
	const unsigned char *bytes,
	size_t size,
	const void *needle,
	size_t length)
{
	size_t i;

	for (i = 0; i + length <= size; i++) {
		if (memcmp(bytes + i, needle, length) == 0)
			return bytes + i;
	}
	return NULL;
}

/* Makes a string of one byte repeated; the test does not free these early. */
static char *
filled(
	size_t length,
	char byte)
{
	static char strings[64][17000];
	static unsigned next;
	char *string;

	string = strings[next % 64U];
	next++;
	memset(string, byte, length);
	string[length] = '\0';
	return string;
}

/* Puts bytes as the user's file and expects the module to set it aside. */
static void
expect_damaged(
	int directory,
	const void *bytes,
	size_t size,
	const char *what)
{
	struct ac_user user;
	unsigned char *bad;
	size_t bad_size;
	unsigned before;
	int error;
	int good;

	put_file(directory, USER_FILE, bytes, size, 0600);
	before = logged;
	error = ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user);
	good = error == 0 && user.on_disk == 0 && user.account_count == 0 && user.secret_count == 0 &&
	    user.unknown_count == 0 && user.uid == USER_ID && strcmp(user.login, USER_NAME) == 0;
	good = good && !file_exists(directory, USER_FILE) && logged == before + 1U;
	bad = get_file(directory, USER_BAD, &bad_size);
	good = good && bad != NULL && bad_size == size && (size == 0 || memcmp(bad, bytes, size) == 0);
	good = good && strstr(logged_line, "1000") != NULL && strstr(logged_line, USER_NAME) == NULL;
	if (!good) {
		failures++;
		if (failures <= 40U)
			printf("FAIL damaged case: %s (error %d)\n", what, error);
	}
	free(bad);
	ac_user_free(&user);
}

/* The same for a plaintext sealed with the right keys. */
static void
expect_damaged_plain(
	int directory,
	const struct buffer *plain,
	const char *what)
{
	struct buffer file = { NULL, 0 };

	make_padded_file(&file, plain);
	expect_damaged(directory, file.bytes, file.length, what);
	free(file.bytes);
}

/* Fills every field of an account from a number. */
static void
fill_account(
	struct ac_account *account,
	unsigned number)
{
	account->service = 1U + number % 4U;
	account->uses = number % 8U;
	account->state = number * 3U;
	(void)snprintf(account->subject, sizeof(account->subject), "tenant/object-%u", number);
	(void)snprintf(account->address, sizeof(account->address), "someone%u@example.test", number);
	(void)snprintf(account->name, sizeof(account->name), "Some One %u \xc3\xa9", number);
	(void)snprintf(account->user, sizeof(account->user), "user%u@example.test", number);
	(void)snprintf(account->secret, sizeof(account->secret), "the-refresh-token-%u", number);
	(void)snprintf(account->scopes, sizeof(account->scopes), "offline_access Mail.ReadWrite %u", number);
	(void)snprintf(account->claims, sizeof(account->claims), "{\"access_token\":{\"nbf\":%u}}", number);
	account->created = 1700000000 + (int64_t)number;
	account->used = 1800000000 + (int64_t)number;
}

/* The machine key: made once, read again, and never replaced. */
static void
key_scenario(
	const char *base)
{
	unsigned char key[32];
	unsigned char again[32];
	unsigned char content[41];
	unsigned char zero[32];
	unsigned char *bytes;
	struct stat state;
	size_t size;
	int directory;

	directory = make_directory(base, "new");
	CHECK(ac_key_open(directory, key) == 0);
	bytes = get_file(directory, "key", &size);
	CHECK(bytes != NULL && size == 40U);
	CHECK(bytes != NULL && memcmp(bytes, "KLACKEY1", 8U) == 0 && memcmp(bytes + 8, key, 32U) == 0);
	CHECK(fstatat(directory, "key", &state, 0) == 0 && (state.st_mode & 07777) == 0600);
	CHECK(!file_exists(directory, "key.new"));
	memset(zero, 0, sizeof(zero));
	CHECK(memcmp(key, zero, 32U) != 0);
	CHECK(ac_key_open(directory, again) == 0 && memcmp(key, again, 32U) == 0);
	free(bytes);

	/* Two keys made are not the same. */
	directory = make_directory(base, "second");
	CHECK(ac_key_open(directory, again) == 0 && memcmp(key, again, 32U) != 0);

	/* Files that are not a key stay as they are. */
	memset(content, 7, sizeof(content));
	memcpy(content, "KLACKEY1", 8U);
	directory = make_directory(base, "short");
	put_file(directory, "key", content, 39U, 0600);
	CHECK(ac_key_open(directory, key) == EINVAL);
	bytes = get_file(directory, "key", &size);
	CHECK(size == 39U && memcmp(bytes, content, 39U) == 0);
	free(bytes);
	directory = make_directory(base, "long");
	put_file(directory, "key", content, 41U, 0600);
	CHECK(ac_key_open(directory, key) == EINVAL);
	directory = make_directory(base, "empty");
	put_file(directory, "key", content, 0, 0600);
	CHECK(ac_key_open(directory, key) == EINVAL);
	directory = make_directory(base, "head");
	content[0] = 'X';
	put_file(directory, "key", content, 40U, 0600);
	CHECK(ac_key_open(directory, key) == EINVAL);
	bytes = get_file(directory, "key", &size);
	CHECK(size == 40U && memcmp(bytes, content, 40U) == 0);
	free(bytes);
	directory = make_directory(base, "zero");
	memset(content, 0, sizeof(content));
	memcpy(content, "KLACKEY1", 8U);
	put_file(directory, "key", content, 40U, 0600);
	CHECK(ac_key_open(directory, key) == EINVAL);

	/* A key that cannot be read is reported and kept. */
	memset(content, 7, sizeof(content));
	memcpy(content, "KLACKEY1", 8U);
	if (geteuid() != 0) {
		directory = make_directory(base, "closed");
		put_file(directory, "key", content, 40U, 0);
		CHECK(ac_key_open(directory, key) == EACCES);
		CHECK(fchmodat(directory, "key", 0600, 0) == 0);
		bytes = get_file(directory, "key", &size);
		CHECK(size == 40U && memcmp(bytes, content, 40U) == 0);
		free(bytes);
		CHECK(!file_exists(directory, "key.new"));
	} else {
		printf("key: not run as root: the unreadable key\n");
	}
	directory = make_directory(base, "folder");
	CHECK(mkdirat(directory, "key", 0700) == 0);
	CHECK(ac_key_open(directory, key) == EINVAL);
	CHECK(!file_exists(directory, "key.new"));

	/* A leftover of a failed making does not get in the way. */
	directory = make_directory(base, "leftover");
	put_file(directory, "key.new", content, 11U, 0644);
	CHECK(ac_key_open(directory, key) == 0);
	CHECK(fstatat(directory, "key", &state, 0) == 0 && (state.st_mode & 07777) == 0600 && state.st_size == 40);
}

/* What is written comes back: nothing, one of each, and as many as allowed. */
static void
round_scenario(
	const char *base)
{
	static unsigned char data[8192];
	struct ac_user user;
	struct ac_user read_back;
	struct ac_account *account;
	struct ac_account *found;
	const struct ac_secret *secret;
	struct stat state;
	char label[64];
	char id[33];
	unsigned i;
	int directory;

	directory = make_directory(base, "users");
	for (i = 0; i < sizeof(data); i++)
		data[i] = (unsigned char)(i * 11U);

	/* A user with no file is empty and is made only when asked. */
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.on_disk == 0 && user.account_count == 0 && user.secret_count == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == ENOENT);
	CHECK(!file_exists(directory, USER_FILE));
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	CHECK(user.on_disk == 1);
	CHECK(fstatat(directory, USER_FILE, &state, 0) == 0 && (state.st_mode & 07777) == 0600);
	CHECK(!file_exists(directory, "1000.new"));
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &read_back) == 0);
	CHECK(read_back.on_disk == 1 && read_back.account_count == 0 && read_back.secret_count == 0);
	CHECK(ac_vault_same(directory, &read_back) == 0);
	ac_user_free(&read_back);

	/* One account and one secret, every field. */
	CHECK(ac_account_add(&user, &account) == 0);
	CHECK(strlen(account->id) == 32U && strspn(account->id, "0123456789abcdef") == 32U);
	fill_account(account, 1U);
	memcpy(id, account->id, sizeof(id));
	CHECK(ac_secret_put(&user, "imap:someone@example.test", data, 100U) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &read_back) == 0);
	CHECK(read_back.account_count == 1U && read_back.secret_count == 1U);
	found = ac_account_find(&read_back, id);
	CHECK(found != NULL);
	if (found != NULL) {
		account = ac_account_find(&user, id);
		CHECK(found->service == account->service && found->uses == account->uses && found->state == account->state);
		CHECK(strcmp(found->subject, account->subject) == 0 && strcmp(found->address, account->address) == 0);
		CHECK(strcmp(found->name, account->name) == 0 && strcmp(found->user, account->user) == 0);
		CHECK(strcmp(found->secret, account->secret) == 0 && strcmp(found->scopes, account->scopes) == 0);
		CHECK(strcmp(found->claims, account->claims) == 0);
		CHECK(found->created == account->created && found->used == account->used && found->version == 0);
	}
	secret = ac_secret_find(&read_back, "imap:someone@example.test");
	CHECK(secret != NULL && secret->size == 100U && memcmp(secret->data, data, 100U) == 0);
	ac_user_free(&read_back);
	CHECK(read_back.accounts == NULL && read_back.account_count == 0 && read_back.login[0] == '\0');

	/* As many accounts and secrets as a user may have. */
	for (i = 1U; i < AC_ACCOUNTS_MAX; i++) {
		CHECK(ac_account_add(&user, &account) == 0);
		fill_account(account, i + 1U);
	}
	CHECK(ac_account_add(&user, &account) == ENOSPC);
	for (i = 1U; i < AC_SECRETS_MAX; i++) {
		(void)snprintf(label, sizeof(label), "label-%u", i);
		CHECK(ac_secret_put(&user, label, data, 1000U) == 0);
	}
	CHECK(user.secret_count == AC_SECRETS_MAX);
	CHECK(ac_secret_put(&user, "one-more", data, 1U) == ENOSPC);
	CHECK(ac_secret_put(&user, "label-7", data + 1, 2000U) == 0 && user.secret_count == AC_SECRETS_MAX);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &read_back) == 0);
	CHECK(read_back.account_count == AC_ACCOUNTS_MAX && read_back.secret_count == AC_SECRETS_MAX);
	for (i = 0; i < AC_ACCOUNTS_MAX && i < read_back.account_count; i++) {
		CHECK(strcmp(read_back.accounts[i].id, user.accounts[i].id) == 0);
		CHECK(strcmp(read_back.accounts[i].secret, user.accounts[i].secret) == 0);
	}
	secret = ac_secret_find(&read_back, "label-7");
	CHECK(secret != NULL && secret->size == 2000U && memcmp(secret->data, data + 1, 2000U) == 0);
	secret = ac_secret_find(&read_back, "label-255");
	CHECK(secret != NULL && secret->size == 1000U && memcmp(secret->data, data, 1000U) == 0);
	ac_user_free(&read_back);

	/* A file past 1 MiB is not written, and the old one stays. */
	for (i = 1U; i < AC_SECRETS_MAX; i++) {
		(void)snprintf(label, sizeof(label), "label-%u", i);
		CHECK(ac_secret_put(&user, label, data, 8192U) == 0);
	}
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == ENOSPC);
	CHECK(ac_vault_same(directory, &user) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &read_back) == 0);
	secret = ac_secret_find(&read_back, "label-9");
	CHECK(secret != NULL && secret->size == 1000U);
	ac_user_free(&read_back);
	ac_user_free(&user);
}

/* The calls on accounts and secrets. */
static void
calls_scenario(
	const char *base)
{
	static unsigned char data[8193];
	struct ac_user user;
	struct ac_account *first;
	struct ac_account *second;
	struct ac_account *third;
	const struct ac_secret *secret;
	char first_id[33];
	char second_id[33];
	char third_id[33];

	(void)base;
	memset(&user, 0, sizeof(user));
	memset(data, 5, sizeof(data));
	CHECK(ac_account_find(&user, "none") == NULL);
	CHECK(ac_account_match(&user, 1U, "x") == NULL);
	CHECK(ac_account_add(&user, &first) == 0);
	CHECK(ac_account_add(&user, &second) == 0);
	CHECK(ac_account_add(&user, &third) == 0);
	CHECK(strcmp(first->id, second->id) != 0 && strcmp(second->id, third->id) != 0);
	fill_account(first, 1U);
	fill_account(second, 2U);
	fill_account(third, 3U);
	memcpy(first_id, first->id, 33U);
	memcpy(second_id, second->id, 33U);
	memcpy(third_id, third->id, 33U);
	CHECK(ac_account_match(&user, second->service, "tenant/object-2") == second);
	CHECK(ac_account_match(&user, first->service, "tenant/object-2") == NULL);
	ac_account_remove(&user, second);
	CHECK(user.account_count == 2U);
	CHECK(ac_account_find(&user, second_id) == NULL);
	CHECK(ac_account_find(&user, first_id) != NULL && ac_account_find(&user, third_id) != NULL);
	CHECK(search((const unsigned char *)user.accounts, AC_ACCOUNTS_MAX * sizeof(*user.accounts),
	    "the-refresh-token-2", 19U) == NULL);

	CHECK(ac_secret_remove(&user, "a") == ENOENT);
	CHECK(ac_secret_find(&user, "a") == NULL);
	CHECK(ac_secret_put(&user, "a", data, 0) == EINVAL);
	CHECK(ac_secret_put(&user, "a", data, 8193U) == EINVAL);
	CHECK(ac_secret_put(&user, "", data, 1U) == EINVAL);
	CHECK(ac_secret_put(&user, "a\n", data, 1U) == EINVAL);
	CHECK(ac_secret_put(&user, "a\xff", data, 1U) == EINVAL);
	CHECK(ac_secret_put(&user, filled(640U, 'l'), data, 1U) == EINVAL);
	CHECK(user.secret_count == 0);
	CHECK(ac_secret_put(&user, filled(639U, 'l'), data, 8192U) == 0);
	CHECK(ac_secret_put(&user, "a", "one", 3U) == 0);
	CHECK(ac_secret_put(&user, "b", "two", 3U) == 0);
	CHECK(ac_secret_put(&user, "a", "three", 5U) == 0);
	CHECK(user.secret_count == 3U);
	CHECK(ac_secret_remove(&user, "a") == 0);
	CHECK(ac_secret_remove(&user, "a") == ENOENT);
	secret = ac_secret_find(&user, "b");
	CHECK(user.secret_count == 2U && secret != NULL && memcmp(secret->data, "two", 3U) == 0);
	ac_user_free(&user);
	ac_user_free(&user);
}

/* A state that could not be read back is refused and nothing is written. */
static void
refuse_scenario(
	const char *base)
{
	struct ac_user user;
	struct ac_account *account;
	struct ac_account keep;
	unsigned char *before;
	unsigned char *after;
	size_t before_size;
	size_t after_size;
	unsigned step;
	int directory;

	directory = make_directory(base, "users");
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_account_add(&user, &account) == 0);
	fill_account(account, 1U);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	before = get_file(directory, USER_FILE, &before_size);
	keep = *account;
	for (step = 0; step < 8U; step++) {
		*account = keep;
		switch (step) {
		case 0:
			account->service = 0;
			break;
		case 1:
			account->service = 5U;
			break;
		case 2:
			account->uses = 8U;
			break;
		case 3:
			memset(account->name, 'n', sizeof(account->name));
			break;
		case 4:
			(void)strcpy(account->name, "\xc0\xaf");
			break;
		case 5:
			account->created = -1;
			break;
		case 6:
			account->id[0] = 'G';
			break;
		default:
			memset(account->secret, 's', sizeof(account->secret));
			break;
		}
		CHECK(ac_vault_write(directory, machine_key, &user, 0) == EINVAL);
		after = get_file(directory, USER_FILE, &after_size);
		CHECK(after_size == before_size && memcmp(before, after, before_size) == 0);
		free(after);
	}
	*account = keep;
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	user.login[0] = '\0';
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == EINVAL);
	free(before);
	ac_user_free(&user);
}

/* Every byte of a file of 4 KiB changed, one at a time. */
static void
flip_scenario(
	const char *base)
{
	static unsigned char data[3600];
	struct ac_user user;
	struct ac_account *account;
	unsigned char *file;
	size_t size;
	size_t i;
	int directory;

	directory = make_directory(base, "users");
	memset(data, 9, sizeof(data));
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_account_add(&user, &account) == 0);
	fill_account(account, 1U);
	CHECK(ac_secret_put(&user, "a", data, sizeof(data)) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	ac_user_free(&user);
	file = get_file(directory, USER_FILE, &size);
	CHECK(size >= 3900U && size <= 4500U);
	for (i = 0; i < size && failures == 0; i++) {
		file[i] ^= (unsigned char)(1U << (i % 8U));
		expect_damaged(directory, file, size, "a changed byte");
		file[i] ^= (unsigned char)(1U << (i % 8U));
	}

	/* Unchanged, it reads. */
	put_file(directory, USER_FILE, file, size, 0600);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.on_disk == 1 && user.account_count == 1U && user.secret_count == 1U);
	ac_user_free(&user);
	printf("flip: %lu bytes changed one at a time\n", (unsigned long)i);
	free(file);
}

/* A file opens for its own uid, name and key alone; .bad is overwritten. */
static void
other_scenario(
	const char *base)
{
	struct ac_user user;
	struct ac_account *account;
	unsigned char other_key[32];
	unsigned char *file;
	size_t size;
	int directory;

	directory = make_directory(base, "users");
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_account_add(&user, &account) == 0);
	fill_account(account, 1U);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	ac_user_free(&user);
	file = get_file(directory, USER_FILE, &size);

	put_file(directory, "1001", file, size, 0600);
	CHECK(ac_vault_read(directory, machine_key, 1001, USER_NAME, &user) == 0);
	CHECK(user.on_disk == 0 && user.account_count == 0 && !file_exists(directory, "1001") && file_exists(directory, "1001.bad"));
	ac_user_free(&user);

	CHECK(ac_vault_read(directory, machine_key, USER_ID, "alicf", &user) == 0);
	CHECK(user.on_disk == 0 && user.account_count == 0 && file_exists(directory, USER_BAD));
	ac_user_free(&user);

	memcpy(other_key, machine_key, sizeof(other_key));
	other_key[31] ^= 1U;
	put_file(directory, USER_BAD, "earlier", 7U, 0600);
	put_file(directory, USER_FILE, file, size, 0600);
	CHECK(ac_vault_read(directory, other_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.on_disk == 0 && user.account_count == 0);
	ac_user_free(&user);
	free(file);
	file = get_file(directory, USER_BAD, &size);
	CHECK(size > 7U);
	free(file);

	/* A name no user has is refused. */
	CHECK(ac_vault_read(directory, machine_key, USER_ID, "", &user) == EINVAL);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, filled(65U, 'n'), &user) == EINVAL);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, filled(64U, 'n'), &user) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	ac_user_free(&user);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, filled(64U, 'n'), &user) == 0 && user.on_disk == 1);
	ac_user_free(&user);
}

/* Each limit at its value reads, and one past it is damage. */
static void
limit_scenario(
	const char *base)
{
	struct buffer plain = { NULL, 0 };
	struct buffer file = { NULL, 0 };
	struct buffer content = { NULL, 0 };
	struct craft good;
	struct craft craft;
	struct ac_user user;
	const struct ac_secret *secret;
	static unsigned char data[8193];
	unsigned char padded[64];
	char id[33];
	char label[32];
	unsigned step;
	unsigned i;
	int directory;

	directory = make_directory(base, "users");
	memset(data, 3, sizeof(data));
	memset(&good, 0, sizeof(good));
	good.id = "00112233445566778899aabbccddeeff";
	good.service = 4U;
	good.uses = 7U;

	/* Every field at its limit, 16 accounts and a secret at its limit. */
	craft = good;
	craft.subject = filled(255U, 'a');
	craft.address = filled(255U, 'b');
	craft.name = filled(128U, 'c');
	craft.user = filled(255U, 'd');
	craft.secret = filled(8192U, 'e');
	craft.scopes = filled(2047U, 'f');
	craft.claims = filled(4096U, 'g');
	append_account(&plain, &craft);
	for (i = 1U; i < 16U; i++) {
		(void)snprintf(id, sizeof(id), "%032x", i);
		craft = good;
		craft.id = id;
		append_account(&plain, &craft);
	}
	append_secret(&plain, filled(639U, 'l'), data, 8192U);
	make_padded_file(&file, &plain);
	put_file(directory, USER_FILE, file.bytes, file.length, 0600);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.on_disk == 1 && user.account_count == 16U && user.secret_count == 1U);
	if (user.account_count == 16U) {
		CHECK(strlen(user.accounts[0].subject) == 255U && strlen(user.accounts[0].address) == 255U);
		CHECK(strlen(user.accounts[0].name) == 128U && strlen(user.accounts[0].user) == 255U);
		CHECK(strlen(user.accounts[0].secret) == 8192U && strlen(user.accounts[0].scopes) == 2047U);
		CHECK(strlen(user.accounts[0].claims) == 4096U);
	}
	secret = ac_secret_find(&user, filled(639U, 'l'));
	CHECK(secret != NULL && secret->size == 8192U);
	ac_user_free(&user);

	/* One past each limit of a text field, and values no account has. */
	for (step = 0; step < 14U; step++) {
		plain.length = 0;
		craft = good;
		switch (step) {
		case 0:
			craft.subject = filled(256U, 'a');
			break;
		case 1:
			craft.address = filled(256U, 'a');
			break;
		case 2:
			craft.name = filled(129U, 'a');
			break;
		case 3:
			craft.user = filled(256U, 'a');
			break;
		case 4:
			craft.secret = filled(8193U, 'a');
			break;
		case 5:
			craft.scopes = filled(2048U, 'a');
			break;
		case 6:
			craft.claims = filled(4097U, 'a');
			break;
		case 7:
		case 8:
		case 9:
			continue;
		case 10:
			craft.id = "00112233445566778899aabbccddeef";
			break;
		case 11:
			craft.id = "00112233445566778899AABBCCDDEEFF";
			break;
		case 12:
			craft.id = NULL;
			break;
		default:
			craft.name = "a\tb";
			break;
		}
		append_account(&plain, &craft);
		(void)snprintf(label, sizeof(label), "account step %u", step);
		expect_damaged_plain(directory, &plain, label);
	}

	/* Too many, and twice the same. */
	plain.length = 0;
	for (i = 0; i < 17U; i++) {
		(void)snprintf(id, sizeof(id), "%032x", i);
		craft = good;
		craft.id = id;
		append_account(&plain, &craft);
	}
	expect_damaged_plain(directory, &plain, "17 accounts");
	plain.length = 0;
	append_account(&plain, &good);
	append_account(&plain, &good);
	expect_damaged_plain(directory, &plain, "the same id twice");
	plain.length = 0;
	for (i = 0; i < 256U; i++) {
		(void)snprintf(label, sizeof(label), "s%u", i);
		append_secret(&plain, label, data, 1U);
	}
	file.length = 0;
	make_padded_file(&file, &plain);
	put_file(directory, USER_FILE, file.bytes, file.length, 0600);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0 && user.secret_count == 256U);
	ac_user_free(&user);
	append_secret(&plain, "s256", data, 1U);
	expect_damaged_plain(directory, &plain, "257 secrets");
	plain.length = 0;
	append_secret(&plain, "a", data, 1U);
	append_secret(&plain, "a", data, 1U);
	expect_damaged_plain(directory, &plain, "the same label twice");
	plain.length = 0;
	append_secret(&plain, filled(640U, 'l'), data, 1U);
	expect_damaged_plain(directory, &plain, "a label of 640");
	plain.length = 0;
	append_secret(&plain, "", data, 1U);
	expect_damaged_plain(directory, &plain, "an empty label");
	plain.length = 0;
	append_secret(&plain, "a", data, 8193U);
	expect_damaged_plain(directory, &plain, "a secret of 8193");
	plain.length = 0;
	append_secret(&plain, "a", data, 0);
	expect_damaged_plain(directory, &plain, "an empty secret");

	/* Records and items out of form. */
	plain.length = 0;
	content.length = 0;
	append_text(&content, ACP_TAG_LABEL, "a");
	append_record(&plain, 2U, &content);
	expect_damaged_plain(directory, &plain, "a secret record without its secret");
	plain.length = 0;
	content.length = 0;
	append_text(&content, ACP_TAG_ID, good.id);
	append_record(&plain, 1U, &content);
	expect_damaged_plain(directory, &plain, "an account without a service");
	plain.length = 0;
	content.length = 0;
	append_text(&content, ACP_TAG_ID, good.id);
	append_number(&content, ACP_TAG_SERVICE, 1U);
	append_number(&content, ACP_TAG_SERVICE, 1U);
	append_record(&plain, 1U, &content);
	expect_damaged_plain(directory, &plain, "a tag twice");
	plain.length = 0;
	content.length = 0;
	append_text(&content, ACP_TAG_ID, good.id);
	append_number(&content, ACP_TAG_SERVICE, 1U);
	append_item(&content, ACP_TAG_SECRET, "a\0b", 3U);
	append_record(&plain, 1U, &content);
	expect_damaged_plain(directory, &plain, "a zero inside a secret");
	plain.length = 0;
	content.length = 0;
	append_text(&content, ACP_TAG_ID, good.id);
	append_number(&content, ACP_TAG_SERVICE, 1U);
	append_item(&content, ACP_TAG_CREATED, "\0\0\0\0\0\0\0\x80", 8U);
	append_record(&plain, 1U, &content);
	expect_damaged_plain(directory, &plain, "a time before the epoch");
	plain.length = 0;
	append_account(&plain, &good);
	plain.length--;
	expect_damaged_plain(directory, &plain, "a record cut short");
	plain.length = 0;
	append_account(&plain, &good);
	plain.bytes[2] = 1;
	expect_damaged_plain(directory, &plain, "a reserved field that is not zero");

	/* Padding and lengths, sealed with the right keys. */
	for (step = 0; step < 4U; step++) {
		file.length = 0;
		memset(padded, 16, sizeof(padded));
		switch (step) {
		case 0:
			padded[15] = 0;
			break;
		case 1:
			padded[15] = 17;
			break;
		case 2:
			padded[15] = 2;
			padded[14] = 3;
			break;
		default:
			break;
		}
		make_file(&file, USER_ID, USER_NAME, machine_key, padded, step == 3U ? 17U : 16U);
		expect_damaged(directory, file.bytes, file.length, step == 3U ? "17 bytes of ciphertext" : "bad padding");
	}
	file.length = 0;
	memset(padded, 16, sizeof(padded));
	make_file(&file, USER_ID, USER_NAME, machine_key, padded, 16U);
	put_file(directory, USER_FILE, file.bytes, file.length, 0600);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0 && user.on_disk == 1);
	ac_user_free(&user);

	/* Sizes no file has. */
	expect_damaged(directory, "", 0, "an empty file");
	expect_damaged(directory, "KLACCT1\n", 8U, "a head alone");
	file.length = 0;
	append(&file, "KLACCT1\n", 8U);
	memset(file.bytes + 8, 0, 1024U * 1024U);
	expect_damaged(directory, file.bytes, 1024U * 1024U + 1U, "a file past 1 MiB");

	free(plain.bytes);
	free(file.bytes);
	free(content.bytes);
}

/* A record of a kind of a later version is written back as it came. */
static void
unknown_scenario(
	const char *base)
{
	struct buffer plain = { NULL, 0 };
	struct buffer file = { NULL, 0 };
	struct buffer later = { NULL, 0 };
	struct buffer record = { NULL, 0 };
	struct buffer content = { NULL, 0 };
	struct ac_user user;
	struct ac_account *account;
	unsigned char *written;
	unsigned char *opened;
	size_t size;
	size_t length;
	int directory;

	directory = make_directory(base, "users");
	append(&later, "kept for a later version", 24U);
	append_record(&record, 7U, &later);
	append(&plain, record.bytes, record.length);
	append_text(&content, ACP_TAG_ID, "00112233445566778899aabbccddeeff");
	append_number(&content, ACP_TAG_SERVICE, 2U);
	append_text(&content, 60U, "a tag of a later version");
	append_record(&plain, 1U, &content);
	later.length = 0;
	append_record(&plain, 9U, &later);
	make_padded_file(&file, &plain);
	put_file(directory, USER_FILE, file.bytes, file.length, 0600);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.account_count == 1U && user.unknown_count == 2U);
	CHECK(ac_account_add(&user, &account) == 0);
	fill_account(account, 1U);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	ac_user_free(&user);
	written = get_file(directory, USER_FILE, &size);
	opened = malloc(ROOM);
	length = open_file(written, size, USER_NAME, opened);
	CHECK(length != 0);
	CHECK(search(opened, length, record.bytes, record.length) != NULL);
	CHECK(search(opened, length, "\x09\0\0\0\0\0\0\0", 8U) != NULL);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.account_count == 2U && user.unknown_count == 2U);
	ac_user_free(&user);
	free(opened);
	free(written);
	free(plain.bytes);
	free(file.bytes);
	free(later.bytes);
	free(record.bytes);
	free(content.bytes);
}

/*
 * An account of a service or a use of a later version is not listed and is
 * written back as it came, beside as many accounts as are allowed; a broken
 * record of one is still damage.
 */
static void
foreign_scenario(
	const char *base)
{
	static const struct {
		const char *id;
		uint32_t service;
		uint32_t uses;
	} later[3] = {
		{ "a0000000000000000000000000000001", 5U, 1U },
		{ "a0000000000000000000000000000002", 0U, 1U },
		{ "a0000000000000000000000000000003", 2U, 8U },
	};
	struct buffer plain = { NULL, 0 };
	struct buffer file = { NULL, 0 };
	struct buffer record = { NULL, 0 };
	struct buffer content = { NULL, 0 };
	struct ac_user user;
	struct ac_account *account;
	struct craft craft;
	unsigned char *written;
	unsigned char *opened;
	size_t size;
	size_t length;
	size_t ends[3];
	size_t starts[3];
	unsigned i;
	int directory;

	directory = make_directory(base, "users");
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	for (i = 0; i < AC_ACCOUNTS_MAX; i++) {
		CHECK(ac_account_add(&user, &account) == 0);
		fill_account(account, i);
	}
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	ac_user_free(&user);
	written = get_file(directory, USER_FILE, &size);
	opened = malloc(ROOM);
	length = open_file(written, size, USER_NAME, opened);
	CHECK(length != 0);
	append(&plain, opened, length);
	free(written);

	/* Three accounts of a later version after the sixteen. */
	for (i = 0; i < 3U; i++) {
		memset(&craft, 0, sizeof(craft));
		craft.id = later[i].id;
		craft.service = later[i].service;
		craft.uses = later[i].uses;
		craft.secret = "a later secret";
		starts[i] = plain.length;
		append_account(&plain, &craft);
		ends[i] = plain.length;
	}
	append(&record, plain.bytes, plain.length);
	make_padded_file(&file, &plain);
	put_file(directory, USER_FILE, file.bytes, file.length, 0600);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.account_count == AC_ACCOUNTS_MAX && user.unknown_count == 3U);
	for (i = 0; i < 3U; i++)
		CHECK(ac_account_find(&user, later[i].id) == NULL);
	CHECK(ac_account_add(&user, &account) == ENOSPC);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	ac_user_free(&user);
	written = get_file(directory, USER_FILE, &size);
	length = open_file(written, size, USER_NAME, opened);
	CHECK(length != 0);
	for (i = 0; i < 3U; i++)
		CHECK(search(opened, length, record.bytes + starts[i], ends[i] - starts[i]) != NULL);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(user.account_count == AC_ACCOUNTS_MAX && user.unknown_count == 3U);
	ac_user_free(&user);
	free(written);
	free(opened);

	/* A later service's record with a tag twice, or without its id, is damage. */
	for (i = 0; i < 2U; i++) {
		plain.length = 0;
		content.length = 0;
		if (i == 0) {
			append_text(&content, ACP_TAG_ID, later[0].id);
			append_number(&content, ACP_TAG_SERVICE, 5U);
			append_number(&content, ACP_TAG_SERVICE, 5U);
		} else {
			append_number(&content, ACP_TAG_SERVICE, 5U);
		}
		append_record(&plain, 1U, &content);
		expect_damaged_plain(directory, &plain, i == 0 ? "a later service twice" : "a later service without an id");
	}

	free(plain.bytes);
	free(file.bytes);
	free(record.bytes);
	free(content.bytes);
}

/* Nothing of a user is in the clear on the disk, and each write differs. */
static void
disk_scenario(
	const char *base)
{
	static const char *const hidden[] = {
		"the-refresh-token-1", "someone1@example.test", "user1@example.test", "tenant/object-1",
		"Some One 1", "Mail.ReadWrite", "imap:hidden.example", "hunter2-password"
	};
	struct ac_user user;
	struct ac_account *account;
	unsigned char *first;
	unsigned char *second;
	size_t first_size;
	size_t second_size;
	size_t i;
	int directory;

	directory = make_directory(base, "users");
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_account_add(&user, &account) == 0);
	fill_account(account, 1U);
	CHECK(ac_secret_put(&user, "imap:hidden.example", "hunter2-password", 16U) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	first = get_file(directory, USER_FILE, &first_size);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	second = get_file(directory, USER_FILE, &second_size);
	for (i = 0; i < sizeof(hidden) / sizeof(hidden[0]); i++) {
		CHECK(search(first, first_size, hidden[i], strlen(hidden[i])) == NULL);
		CHECK(search(second, second_size, hidden[i], strlen(hidden[i])) == NULL);
	}

	/* The name is 5 bytes: the IV is at 25 and the ciphertext at 41. */
	CHECK(first_size == second_size && first_size > 41U + 48U);
	CHECK(memcmp(first + 25, second + 25, 16U) != 0);
	CHECK(memcmp(first + 41, second + 41, first_size - 41U - 32U) != 0);
	free(first);
	free(second);
	ac_user_free(&user);
}

/* A write that fails part way leaves the old file to be read. */
static void
size_scenario(
	const char *base)
{
	static unsigned char data[8192];
	struct ac_user user;
	struct ac_user read_back;
	struct rlimit old;
	struct rlimit small;
	const struct ac_secret *secret;
	int directory;
	int error;

	directory = make_directory(base, "users");
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_secret_put(&user, "a", "old", 3U) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	CHECK(ac_secret_put(&user, "a", data, sizeof(data)) == 0);
	CHECK(signal(SIGXFSZ, SIG_IGN) != SIG_ERR);
	CHECK(getrlimit(RLIMIT_FSIZE, &old) == 0);
	small = old;
	small.rlim_cur = 128;
	CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
	error = ac_vault_write(directory, machine_key, &user, 0);
	CHECK(setrlimit(RLIMIT_FSIZE, &old) == 0);
	CHECK(error == EFBIG);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &read_back) == 0);
	secret = ac_secret_find(&read_back, "a");
	CHECK(secret != NULL && secret->size == 3U && memcmp(secret->data, "old", 3U) == 0);
	ac_user_free(&read_back);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &read_back) == 0);
	secret = ac_secret_find(&read_back, "a");
	CHECK(secret != NULL && secret->size == sizeof(data));
	ac_user_free(&read_back);
	ac_user_free(&user);
}

/* A file that cannot be read is not set aside and not overwritten. */
static void
unreadable_scenario(
	const char *base)
{
	struct ac_user user;
	struct stat state;
	unsigned char *bytes;
	size_t size;
	unsigned before;
	int directory;

	before = logged;
	if (geteuid() != 0) {
		directory = make_directory(base, "closed");
		put_file(directory, USER_FILE, "whatever", 8U, 0);
		CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == EACCES);
		CHECK(user.on_disk == 0 && user.login[0] == '\0' && user.account_count == 0);
		CHECK(ac_vault_write(directory, machine_key, &user, 1) == EINVAL);
		CHECK(!file_exists(directory, USER_BAD));
		CHECK(fchmodat(directory, USER_FILE, 0600, 0) == 0);
		bytes = get_file(directory, USER_FILE, &size);
		CHECK(size == 8U && memcmp(bytes, "whatever", 8U) == 0);
		free(bytes);
	} else {
		printf("unreadable: not run as root: the file of mode 0\n");
	}

	directory = make_directory(base, "folder");
	CHECK(mkdirat(directory, USER_FILE, 0700) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == EINVAL);
	CHECK(fstatat(directory, USER_FILE, &state, 0) == 0 && S_ISDIR(state.st_mode));
	CHECK(!file_exists(directory, USER_BAD));

	directory = make_directory(base, "link");
	put_file(directory, "elsewhere", "whatever", 8U, 0600);
	CHECK(symlinkat("elsewhere", directory, USER_FILE) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == ELOOP);
	CHECK(!file_exists(directory, USER_BAD));
	CHECK(logged == before);

	/* A damaged file that cannot be moved stays, and the read fails. */
	directory = make_directory(base, "stuck");
	put_file(directory, USER_FILE, "whatever", 8U, 0600);
	CHECK(mkdirat(directory, USER_BAD, 0700) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == EISDIR);
	CHECK(user.login[0] == '\0');
	bytes = get_file(directory, USER_FILE, &size);
	CHECK(size == 8U);
	free(bytes);
}

/* A file removed, replaced or written under a state is not written over. */
static void
stale_scenario(
	const char *base)
{
	struct ac_user user;
	struct ac_user fresh;
	struct timespec times[2];
	unsigned char *bytes;
	size_t size;
	int directory;

	directory = make_directory(base, "users");
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &fresh) == 0);
	CHECK(ac_vault_same(directory, &fresh) == 0);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == 0);
	CHECK(ac_vault_same(directory, &user) == 0);
	CHECK(ac_vault_same(directory, &fresh) == ESTALE);

	/* Gone. */
	CHECK(renameat(directory, USER_FILE, directory, "gone") == 0);
	CHECK(ac_vault_same(directory, &user) == ESTALE);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == ESTALE);
	CHECK(ac_vault_write(directory, machine_key, &user, 1) == ESTALE);
	CHECK(!file_exists(directory, USER_FILE));

	/* Another file in its place. */
	bytes = get_file(directory, "gone", &size);
	put_file(directory, "other", bytes, size, 0600);
	CHECK(renameat(directory, "other", directory, USER_FILE) == 0);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == ESTALE);
	free(bytes);

	/* The same file written since. */
	ac_user_free(&user);
	CHECK(ac_vault_read(directory, machine_key, USER_ID, USER_NAME, &user) == 0);
	CHECK(ac_vault_same(directory, &user) == 0);
	times[0].tv_sec = 1000;
	times[0].tv_nsec = 0;
	times[1] = times[0];
	CHECK(utimensat(directory, USER_FILE, times, 0) == 0);
	CHECK(ac_vault_same(directory, &user) == ESTALE);
	CHECK(ac_vault_write(directory, machine_key, &user, 0) == ESTALE);
	ac_user_free(&user);
	ac_user_free(&fresh);
}
