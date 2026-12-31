/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's view of the system's files (tpm.h): the account, its line of
 * /etc/passkey and the file.
 *
 * The file is read whole into this file's own memory, so that every question
 * of one request looks at the same text.  A change is written once, the whole
 * file through account_file_write(), so that a lost power leaves the old text
 * or the new one.
 */

#include "tpm.h"

#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"
#include "userland/base/passkey/passkey.h"

#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The first user ID of a person, whose account may sign in, as /usr/sbin/passkey has it. */
#define STORE_UID_FIRST		1000

/* The shadow field that stands for no password: such an account signs in with a key or a PIN. */
#define STORE_SHADOW_NONE	"*passkey"

/* The room for the copy of /etc/passkey; a file that fills it is too large. */
#define STORE_FILE_MAX		65536U

/*
 * The room for what the mark hashes: every line of the copy with its NUL
 * where its line end was, one more NUL for a last line without an end, and
 * one for a kind that has no line.
 */
#define STORE_MARK_MAX		(STORE_FILE_MAX + 2U)

/* The room for the file's text while a change is made to it. */
#define STORE_OUTPUT_MAX	(STORE_FILE_MAX + PASSKEY_REQUEST_MAX)

/* What account_file_write() leaves beside the file when it is cut off: this and six characters more. */
#define STORE_LEFT_PREFIX	".account."
#define STORE_LEFT_SUFFIX	6U

/*
 * The text of /etc/passkey as tpm_store_load() last read it, and its length.
 * A length of 0 is a file that is empty, missing, refused or wiped.  The
 * program is one thread, and nothing else writes these.
 */
static char store_text[STORE_FILE_MAX];
static size_t store_length;

/*
 * The lines that tpm_store_mark() is hashing.  It holds them only while that
 * function runs, which wipes it before it returns.
 */
static char store_work[STORE_MARK_MAX];

/*
 * The texts of a change, without the lines of one kind and then without both.
 * They hold them only while tpm_store_replace() runs, which wipes them before
 * it returns.
 */
static char store_first[STORE_OUTPUT_MAX];
static char store_second[STORE_OUTPUT_MAX];

static int store_usable(const struct spwd *shadow, uid_t uid);
static unsigned store_count(const char *name, uid_t uid, const char *kind);
static int store_gather(const char *name, uid_t uid, const char *kind, size_t *used);
static const char *store_field(const char *line, size_t length, unsigned index, size_t *size);

/*
 * Looks an account up.
 *
 * An account without a shadow line, or with one that cannot be read, is
 * found and may not sign in.
 */
int
tpm_account_find(
	const char *name,
	struct tpm_account *account)
{
	struct passwd person;
	struct passwd *person_found;
	struct spwd shadow;
	struct spwd *shadow_found;
	struct pk_crypto_part part;
	char buffer[LOGIN_VERIFY_BUFFER];
	const char *field;
	int error;

	/* The account of the name. */
	person_found = NULL;
	error = getpwnam_r(name, &person, buffer, sizeof(buffer), &person_found);
	if (error != 0 || person_found == NULL) {
		pk_crypto_wipe(buffer, sizeof(buffer));
		return ENOENT;
	}

	/* Its user ID; it may not sign in until its shadow line says so. */
	memset(account, 0, sizeof(*account));
	account->uid = person.pw_uid;

	/* Its shadow line, whose field is empty when there is none. */
	shadow_found = NULL;
	error = getspnam_r(name, &shadow, buffer, sizeof(buffer), &shadow_found);
	if (error != 0)
		shadow_found = NULL;
	field = "";
	if (shadow_found != NULL)
		field = shadow.sp_pwdp;

	/* The digest of the field's characters, by which a change is seen. */
	part.data = (const uint8_t *)field;
	part.size = strlen(field);
	error = pk_crypto_sha256(&part, 1U, account->shadow);

	/* Whether it may sign in. */
	if (error == 0 && shadow_found != NULL)
		account->usable = store_usable(&shadow, account->uid);

	/* The buffer held the hash of the password. */
	pk_crypto_wipe(buffer, sizeof(buffer));
	if (error != 0)
		return error;

	/* Succeeded: the account. */
	return 0;
}

/*
 * Reads /etc/passkey whole.
 */
int
tpm_store_load(
	void)
{
	struct stat status;
	size_t length;
	int error;

	/* The copy of an earlier load goes first, so that a load that fails leaves none. */
	tpm_store_wipe();

	/* A missing file is an empty one, and its mode is not looked at. */
	error = stat(PASSKEY_FILE, &status);
	if (error != 0 && errno == ENOENT)
		return 0;
	if (error != 0)
		return errno;

	/* The file is root's alone. */
	if (status.st_uid != 0)
		return EPERM;
	if ((status.st_mode & 077) != 0)
		return EPERM;

	/* Its text; a file too large leaves nothing of its beginning. */
	length = 0U;
	error = account_file_read(PASSKEY_FILE, store_text, sizeof(store_text), &length);
	if (error != 0) {
		tpm_store_wipe();
		return error;
	}

	/* Succeeded: the copy. */
	store_length = length;
	return 0;
}

/*
 * Gives the account's line of kind tpm.
 */
int
tpm_store_line(
	const char *name,
	uid_t uid,
	struct tpm_line *line)
{
	char text[TPM_LINE_MAX];
	unsigned pins;
	unsigned keys;
	int error;

	/* A PIN of kind pin was set later than the key, and is the PIN. */
	pins = store_count(name, uid, "pin");
	if (pins != 0U)
		return ENOENT;

	/* One line of kind tpm and no more. */
	keys = store_count(name, uid, "tpm");
	if (keys == 0U)
		return ENOENT;
	if (keys > 1U)
		return EINVAL;

	/* Its text, which fits when it can be a line at all. */
	error = passkey_record_find(store_text, store_length, name, uid, "tpm", 0U, text, sizeof(text));
	if (error != 0)
		return EINVAL;

	/* Its values. */
	error = tpm_line_read(text, line);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the line. */
	return 0;
}

/*
 * Compares a parent's digest with the lines of the other accounts.
 *
 * A line of kind tpm of another account counts as one that is there even when
 * it does not read, so that a chip that cannot be compared is not taken for
 * the same one.
 */
int
tpm_store_parent(
	const char *name,
	const uint8_t *parent)
{
	struct tpm_line line;
	char text[TPM_LINE_MAX];
	const char *start;
	const char *end;
	const char *field;
	size_t line_length;
	size_t name_length;
	size_t size;
	int found;
	int error;
	int same;

	/* Each line of the copy. */
	found = 0;
	name_length = strlen(name);
	start = store_text;
	while (start < store_text + store_length) {
		end = memchr(start, '\n', (size_t)(store_text + store_length - start));
		if (end == NULL)
			end = store_text + store_length;
		line_length = (size_t)(end - start);

		/* Only a line of kind tpm of an account, not a comment. */
		field = store_field(start, line_length, 2U, &size);
		if (start[0] == '#' || field == NULL || size != 3U || memcmp(field, "tpm", 3U) != 0) {
			start = end + 1;
			continue;
		}

		/* The account's own line is not another's. */
		field = store_field(start, line_length, 0U, &size);
		if (size == name_length && memcmp(field, name, size) == 0) {
			start = end + 1;
			continue;
		}

		/* It is there, whether or not it reads. */
		found = 1;
		if (line_length < sizeof(text)) {
			memcpy(text, start, line_length);
			text[line_length] = '\0';
			error = tpm_line_read(text, &line);
			if (error == 0) {
				same = memcmp(line.parent, parent, sizeof(line.parent));
				if (same == 0)
					return 0;
			}
		}

		/* The next line. */
		start = end + 1;
	}

	/* No other account has a line. */
	if (!found)
		return ENOENT;

	/* Others have, and none was made under this parent. */
	return EACCES;
}

/*
 * Makes one hash of all that must not change while a key is being made.
 *
 * It is SHA-256 of the digest of the shadow field, then the account's lines of
 * kind pin, then its lines of kind tpm, each line with a NUL, and one NUL for a
 * kind without a line.
 */
int
tpm_store_mark(
	const char *name,
	const struct tpm_account *account,
	uint8_t *mark)
{
	struct pk_crypto_part parts[2];
	size_t used;
	int error;

	/* The lines of the two kinds, in the order of the file within each. */
	used = 0U;
	error = store_gather(name, account->uid, "pin", &used);
	if (error == 0)
		error = store_gather(name, account->uid, "tpm", &used);

	/* One hash of the shadow field's digest and of the lines. */
	if (error == 0) {
		parts[0].data = account->shadow;
		parts[0].size = sizeof(account->shadow);
		parts[1].data = (const uint8_t *)store_work;
		parts[1].size = used;
		error = pk_crypto_sha256(parts, 2U, mark);
	}

	/* The lines held the hash of the PIN. */
	pk_crypto_wipe(store_work, sizeof(store_work));
	if (error != 0)
		return error;

	/* Succeeded: the mark. */
	return 0;
}

/*
 * Writes /etc/passkey with the account's new line.
 *
 * The account's lines of kind tpm give way to the new line and its lines of
 * kind pin go, both in memory, and the file is then written once.  A file that
 * would grow past what can be read again is not written.
 */
int
tpm_store_replace(
	const char *name,
	const char *line)
{
	size_t first_size;
	size_t second_size;
	int version;
	int error;

	/* A later version's lines may mean something else. */
	version = passkey_record_version(store_text, store_length);
	if (version > PASSKEY_VERSION)
		return EROFS;

	/* The new line in the place of the account's lines of kind tpm, then none of kind pin. */
	second_size = 0U;
	error = passkey_record_replace(store_text, store_length, name, "tpm", line, store_first, sizeof(store_first),
	    &first_size);
	if (error == 0)
		error = passkey_record_replace(store_first, first_size, name, "pin", NULL, store_second,
		    sizeof(store_second), &second_size);

	/* A file as large as the room it is read into could not be read again. */
	if (error == 0 && second_size >= STORE_FILE_MAX)
		error = EFBIG;

	/* The one change of the file. */
	if (error == 0)
		error = account_file_write(PASSKEY_FILE, 0600, store_second, second_size);

	/* The texts had the hashes of PINs. */
	pk_crypto_wipe(store_first, sizeof(store_first));
	pk_crypto_wipe(store_second, sizeof(store_second));
	if (error != 0)
		return error;

	/* Succeeded: the file has the new line. */
	return 0;
}

/*
 * Removes what a cut-off change left beside the file.
 *
 * Only a plain file of root's with one link and the name a change gives its new
 * file goes; a failure is not told, since it changes nothing for the account.
 */
void
tpm_store_sweep(
	void)
{
	char directory_path[ACCOUNT_PATH_MAX];
	char path[ACCOUNT_PATH_MAX];
	const char *slash;
	struct dirent *entry;
	struct stat status;
	DIR *directory;
	size_t prefix;
	size_t length;
	int compared;
	int written;
	int error;

	/* The directory of the file, where account_file_write() makes its new one. */
	slash = strrchr(PASSKEY_FILE, '/');
	if (slash == NULL)
		return;
	written = snprintf(directory_path, sizeof(directory_path), "%.*s", (int)(slash - PASSKEY_FILE), PASSKEY_FILE);
	if (written < 0 || (size_t)written >= sizeof(directory_path))
		return;
	directory = opendir(directory_path);
	if (directory == NULL)
		return;

	/* Each name that is ".account." and six characters. */
	prefix = strlen(STORE_LEFT_PREFIX);
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		length = strlen(entry->d_name);
		compared = strncmp(entry->d_name, STORE_LEFT_PREFIX, prefix);
		if (compared != 0 || length != prefix + STORE_LEFT_SUFFIX)
			continue;

		/* A plain file, root's, with one link: a link or a directory of the name is somebody else's doing. */
		written = snprintf(path, sizeof(path), "%s/%s", directory_path, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		error = lstat(path, &status);
		if (error != 0)
			continue;
		if (!S_ISREG(status.st_mode) || status.st_uid != 0 || status.st_nlink != 1)
			continue;

		/* The old text may hold an old hash. */
		(void)unlink(path);
	}

	/* The directory is no longer needed. */
	(void)closedir(directory);
}

/*
 * Wipes the file's text kept in memory.
 */
void
tpm_store_wipe(
	void)
{
	/* The text, which has the hashes of PINs, and its length. */
	pk_crypto_wipe(store_text, sizeof(store_text));
	store_length = 0U;
}

/* Tells whether an account with this shadow line may sign in: a person's, neither locked nor expired, with a password or with "*passkey". */
static int
store_usable(
	const struct spwd *shadow,
	uid_t uid)
{
	int passwordless;
	int expired;

	/* A person's account. */
	if (uid < STORE_UID_FIRST)
		return 0;

	/* Not past its day. */
	expired = login_expired(shadow);
	if (expired != 0)
		return 0;

	/* "*passkey" stands for no password, though it starts as a locked one. */
	passwordless = strcmp(shadow->sp_pwdp, STORE_SHADOW_NONE);
	if (passwordless == 0)
		return 1;

	/* Locked, or without a password at all. */
	if (shadow->sp_pwdp[0] == '!')
		return 0;
	if (shadow->sp_pwdp[0] == '*')
		return 0;
	if (shadow->sp_pwdp[0] == '\0')
		return 0;

	/* It has a password. */
	return 1;
}

/* Counts the account's lines of a kind in the copy, those too long to be read among them. */
static unsigned
store_count(
	const char *name,
	uid_t uid,
	const char *kind)
{
	char line[TPM_LINE_MAX];
	unsigned count;
	int error;

	/* Each line of the kind, until there is no further one. */
	for (count = 0U;; count++) {
		error = passkey_record_find(store_text, store_length, name, uid, kind, count, line, sizeof(line));
		if (error == ENOENT)
			break;
	}

	/* How many there are. */
	return count;
}

/* Puts the account's lines of a kind behind each other into store_work, each with its NUL, or one NUL when there is none. */
static int
store_gather(
	const char *name,
	uid_t uid,
	const char *kind,
	size_t *used)
{
	unsigned index;
	int error;

	/* Each line of the kind, into what is left of the room. */
	for (index = 0U;; index++) {
		error = passkey_record_find(store_text, store_length, name, uid, kind, index, store_work + *used,
		    sizeof(store_work) - *used);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		*used += strlen(store_work + *used) + 1U;
	}

	/* A kind without a line still takes its place. */
	if (index == 0U) {
		store_work[*used] = '\0';
		*used += 1U;
	}

	/* Succeeded: the lines of the kind. */
	return 0;
}

/* Gives the index-th field of a line (from 0: name, uid, kind) and its size, or NULL for a line with fewer. */
static const char *
store_field(
	const char *line,
	size_t length,
	unsigned index,
	size_t *size)
{
	const char *start;
	const char *end;
	unsigned colons;

	/* After the index-th colon. */
	start = line;
	for (colons = 0U; colons < index; colons++) {
		start = memchr(start, ':', (size_t)(line + length - start));
		if (start == NULL)
			return NULL;
		start++;
	}

	/* Up to the next colon or the end. */
	end = memchr(start, ':', (size_t)(line + length - start));
	if (end == NULL)
		end = line + length;
	*size = (size_t)(end - start);
	return start;
}
