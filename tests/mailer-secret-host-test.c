/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for Mail's password storage, migration, unread-password guards
 * and sync refusal.  Built in three modes by tests/mailer-secret-host-test.sh:
 *
 * - TEST_MODE_FAKE: linked with Mail's secret.c, account.c and store.c, a
 *   scriptable fake kl_secret_* implementation, and a wrapped read() to
 *   inject mid-read EIO on the legacy file.
 * - TEST_MODE_DAEMON: linked with Mail's secret.c, account.c, store.c and
 *   libkeiland's real kl_secret_* against tests/accountd-fake.
 * - TEST_MODE_SYNC: linked with Mail's sync.c and stub IMAP/SMTP functions
 *   to verify accounts marked password_unread never connect.
 *
 * Passwords are never printed in test output or error messages.
 */

#include "userland/desktop/mailer/mailer.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Failure counter across checks in one run. */
static int test_failures;

static void test_check(int condition, const char *message);

/* Records one assertion outcome without revealing any secret values. */
static void
test_check(
	int condition,
	const char *message)
{
	/* Counts and reports only failed assertions so logs stay brief. */
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", message);
		test_failures++;
	}
}

#if defined(TEST_MODE_FAKE) || defined(TEST_MODE_DAEMON) || defined(TEST_MODE_MAIN)

/* Maximum length of a whole legacy file read for byte-for-byte comparison. */
#define TEST_FILE_MAX		32768U

#if defined(TEST_MODE_FAKE) || defined(TEST_MODE_DAEMON)
static int write_raw_file(const char *path, const void *bytes, size_t length, mode_t mode);
static int path_exists(const char *path);
#endif
#if defined(TEST_MODE_FAKE)
static int read_raw_file(const char *path, unsigned char *buffer, size_t capacity, size_t *length);
#endif
static void make_account(struct ml_account_config *account, const char *name, const char *address, const char *password);
static int write_conf_only(const char *folder, const struct ml_account_config *accounts, size_t count);

#if defined(TEST_MODE_FAKE) || defined(TEST_MODE_DAEMON)
/* Writes raw bytes to a file with the given mode. */
static int
write_raw_file(
	const char *path,
	const void *bytes,
	size_t length,
	mode_t mode)
{
	size_t done;
	ssize_t put;
	int fd;
	int error;

	/* Creates or truncates the file with explicit permissions. */
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	if (fd < 0)
		return errno;
	(void)fchmod(fd, mode);

	/* Writes every byte. */
	done = 0;
	error = 0;
	while (done < length) {
		put = write(fd, (const unsigned char *)bytes + done, length - done);
		if (put < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}

		done += (size_t)put;
	}

	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

#if defined(TEST_MODE_FAKE)

/* Reads a file completely into buffer (at most capacity bytes). */
static int
read_raw_file(
	const char *path,
	unsigned char *buffer,
	size_t capacity,
	size_t *length)
{
	ssize_t got;
	size_t total;
	int fd;
	int error;

	/* Opens the file for reading. */
	*length = 0;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return errno;

	/* Reads until EOF or buffer full. */
	total = 0;
	error = 0;
	for (;;) {
		if (total == capacity) {
			error = EFBIG;
			break;
		}

		got = read(fd, buffer + total, capacity - total);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}

		if (got == 0)
			break;
		total += (size_t)got;
	}

	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: reports the exact byte count. */
	*length = total;
	return 0;
}

#endif /* TEST_MODE_FAKE */

/* Tells whether a path exists on disk. */
static int
path_exists(
	const char *path)
{
	struct stat info;
	int status;

	/* Queries the path without following links. */
	status = lstat(path, &info);
	if (status == 0)
		return 1;

	/* Absent or inaccessible. */
	return 0;
}

#endif /* TEST_MODE_FAKE || TEST_MODE_DAEMON */

/* Builds a minimal valid account configuration. */
static void
make_account(
	struct ml_account_config *account,
	const char *name,
	const char *address,
	const char *password)
{
	/* Clears every field, including password_unread. */
	memset(account, 0, sizeof(*account));
	(void)snprintf(account->name, sizeof(account->name), "%s", name);
	(void)snprintf(account->address, sizeof(account->address), "%s", address);
	(void)snprintf(account->user, sizeof(account->user), "%s", address);
	if (password != NULL)
		(void)snprintf(account->password, sizeof(account->password), "%s", password);
	(void)snprintf(account->imap.host, sizeof(account->imap.host), "imap.example.test");
	account->imap.port = 993U;
	account->imap.secure = 1;
	(void)snprintf(account->smtp.host, sizeof(account->smtp.host), "smtp.example.test");
	account->smtp.port = 465U;
	account->smtp.secure = 1;
}

/* Writes mailer.conf only (without touching passwords). */
static int
write_conf_only(
	const char *folder,
	const struct ml_account_config *accounts,
	size_t count)
{
	char path[ML_PATH_MAX + 32U];
	FILE *file;
	size_t index;

	/* Writes the exact format ml_accounts_load reads. */
	(void)snprintf(path, sizeof(path), "%s/mailer.conf", folder);
	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	for (index = 0; index < count; index++) {
		(void)fprintf(file, "account\nname=%s\naddress=%s\nuser=%s\nimap=%s:%u\nsmtp=%s:%u\n",
			      accounts[index].name,
			      accounts[index].address,
			      accounts[index].user,
			      accounts[index].imap.host,
			      accounts[index].imap.port,
			      accounts[index].smtp.host,
			      accounts[index].smtp.port);
	}

	if (fclose(file) != 0)
		return EIO;

	/* Succeeded. */
	return 0;
}

/* Minimal ml_server_parse stand-in for account.c without linking conn.c/tls.c. */
int
ml_server_parse(
	const char *text,
	unsigned fallback_port,
	struct ml_server *server)
{
	const char *colon;
	unsigned long port;
	size_t length;
	char *end;

	/* Parses "host" or "host:port" identically to conn.c. */
	memset(server, 0, sizeof(*server));
	colon = strchr(text, ':');
	length = strlen(text);
	if (colon != NULL)
		length = (size_t)(colon - text);
	if (length == 0U || length >= sizeof(server->host))
		return EINVAL;
	memcpy(server->host, text, length);
	server->host[length] = '\0';
	port = fallback_port;
	if (colon != NULL) {
		errno = 0;
		port = strtoul(colon + 1, &end, 10);
		if (errno != 0 || *end != '\0' || end == colon + 1)
			return EINVAL;
	}

	if (port == 0UL || port > 65535UL)
		return EINVAL;
	server->port = (unsigned)port;
	if (port == 993UL || port == 465UL)
		server->secure = 1;

	/* Succeeded. */
	return 0;
}

#endif /* TEST_MODE_FAKE || TEST_MODE_DAEMON || TEST_MODE_MAIN */

#if defined(TEST_MODE_FAKE) || defined(TEST_MODE_MAIN)

/* Capacity of the fake secret store and per-call return scripts. */
#define FAKE_SECRETS_MAX	64U
#define FAKE_SCRIPT_MAX		64U

/* One secret held by the in-memory fake daemon. */
struct fake_secret {
	char label[KL_SECRET_LABEL_MAX];
	unsigned char bytes[ML_TEXT_MAX + 64U];
	size_t size;
	int used;
};

/* Scripted return value for one kl_secret_* call (-1 uses the in-memory store). */
struct fake_script {
	int errors[FAKE_SCRIPT_MAX];
	size_t count;
	size_t cursor;
	int sticky_error;
};

/* In-memory fake daemon store and call counters. */
static struct fake_secret fake_store[FAKE_SECRETS_MAX];
static struct fake_script fake_load_script;
static struct fake_script fake_save_script;
static struct fake_script fake_erase_script;
static unsigned fake_load_calls;
static unsigned fake_save_calls;
static unsigned fake_erase_calls;

/* The labels kl_secret_erase was asked for, to count the erases of one address. */
static char fake_erased[FAKE_SECRETS_MAX][KL_SECRET_LABEL_MAX];
static size_t fake_erased_count;

/* Optional raw bytes returned directly by kl_secret_load for validation checks. */
static int fake_raw_active;
static unsigned char fake_raw_bytes[ML_TEXT_MAX + 64U];
static size_t fake_raw_size;

#if defined(TEST_MODE_FAKE)

/* Mid-read EIO injection state for __wrap_read(). */
static int read_fault_active;
static size_t read_fault_first_chunk;
static unsigned read_fault_calls;
static unsigned read_wrap_total;

/*
 * Pipe descriptor used by a forked child to report a completed kl_secret_save
 * back to its parent and then kill itself before legacy cleanup runs (-1 when
 * inactive).
 */
static int fake_save_kill_fd = -1;

extern ssize_t __real_read(int fd, void *buffer, size_t count);
ssize_t __wrap_read(int fd, void *buffer, size_t count);

/*
 * The calls of unlink() and fsync() counted, so that a forked child can be
 * stopped right after one of them (removal_stop_after, 0 for never), and the
 * fsync() calls alone.
 */
static int removal_stop_after;
static int removal_calls;
static unsigned removal_syncs;

extern int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
extern int __real_fsync(int fd);
int __wrap_fsync(int fd);

#endif /* TEST_MODE_FAKE */

static void fake_reset(void);
static int fake_next_error(struct fake_script *script);
static void fake_put(const char *label, const void *bytes, size_t size);
static int fake_has(const char *label, const char *expected);

#if defined(TEST_MODE_FAKE)
static void scenario_migrate_1(const char *dir);
static void scenario_migrate_3(const char *dir);
static void scenario_migrate_save_fail(const char *dir);
static void scenario_enotsup(const char *dir);
static void scenario_no_plaintext_on_error(const char *dir);
static void scenario_validate_loaded(const char *dir);
static void scenario_unread_rename_save(const char *dir);
static void scenario_legacy_mode0_rename_save(const char *dir);
static void scenario_legacy_midread_eio(const char *dir);
static void scenario_unread_trust_pin(const char *dir);
static void scenario_short_circuit_16(const char *dir);
static void scenario_unread_remove_one(const char *dir);
static void scenario_forget(const char *dir);
static void scenario_forget_legacy_unwritable(const char *dir);
static void scenario_save_legacy_unwritable(const char *dir);
static void scenario_address_255(const char *dir);
static void scenario_interrupted_move(const char *dir);
static void scenario_retry_unwritable_legacy(const char *dir);
static void scenario_save_continue_on_error(const char *dir);
static void scenario_two_windows_empty_save(const char *dir);
static void scenario_removal_stopped(const char *dir);
static void scenario_tidy(const char *dir);
static void removal_count(void);
static void removal_files(const char *folder, const char *legacy_line, int legacy);

/* Stops the process once it has made the counted call asked for. */
static void
removal_count(void)
{
	removal_calls++;
	if (removal_stop_after != 0 && removal_calls == removal_stop_after)
		_exit(77);
}

/* Wraps unlink() to count it. */
int
__wrap_unlink(
	const char *path)
{
	int result;

	result = __real_unlink(path);
	removal_count();
	return result;
}

/* Wraps fsync() to count it. */
int
__wrap_fsync(
	int fd)
{
	int result;

	result = __real_fsync(fd);
	removal_syncs++;
	removal_count();
	return result;
}

/* Wraps read() so mid-read EIO on the legacy password file can be tested deterministically. */
ssize_t
__wrap_read(
	int fd,
	void *buffer,
	size_t count)
{
	size_t limit;

	/* Tracks every read call made while the test runs. */
	read_wrap_total++;
	if (!read_fault_active)
		return __real_read(fd, buffer, count);

	/* First read delivers a partial prefix; the next fails with EIO. */
	read_fault_calls++;
	if (read_fault_calls == 1U && read_fault_first_chunk != 0U) {
		limit = count;
		if (limit > read_fault_first_chunk)
			limit = read_fault_first_chunk;
		return __real_read(fd, buffer, limit);
	}

	errno = EIO;
	return -1;
}

#endif /* TEST_MODE_FAKE */

/* Clears the fake secret store, scripts, counters and read fault. */
static void
fake_reset(void)
{
	/* Resets every static test state variable. */
	explicit_bzero(fake_store, sizeof(fake_store));
	memset(&fake_load_script, 0, sizeof(fake_load_script));
	memset(&fake_save_script, 0, sizeof(fake_save_script));
	memset(&fake_erase_script, 0, sizeof(fake_erase_script));
	fake_load_script.sticky_error = -1;
	fake_save_script.sticky_error = -1;
	fake_erase_script.sticky_error = -1;
	fake_load_calls = 0;
	fake_save_calls = 0;
	fake_erase_calls = 0;
	explicit_bzero(fake_erased, sizeof(fake_erased));
	fake_erased_count = 0;
	fake_raw_active = 0;
	explicit_bzero(fake_raw_bytes, sizeof(fake_raw_bytes));
	fake_raw_size = 0;
#if defined(TEST_MODE_FAKE)
	read_fault_active = 0;
	read_fault_first_chunk = 0;
	read_fault_calls = 0;
	read_wrap_total = 0;
	fake_save_kill_fd = -1;
	removal_stop_after = 0;
	removal_calls = 0;
	removal_syncs = 0;
#endif
}

/* Returns the scripted error for the next call, or -1 to run the in-memory store. */
static int
fake_next_error(
	struct fake_script *script)
{
	int value;

	/* Consumes one queued return value first if scripted. */
	if (script->cursor < script->count) {
		value = script->errors[script->cursor];
		script->cursor++;
		return value;
	}

	/* Falls back to the sticky error (or -1 for normal store behavior). */
	return script->sticky_error;
}

/* Preloads a secret directly into the in-memory fake store. */
static void
fake_put(
	const char *label,
	const void *bytes,
	size_t size)
{
	size_t index;

	/* Replaces an existing entry with the same label. */
	for (index = 0; index < FAKE_SECRETS_MAX; index++) {
		if (fake_store[index].used && strcmp(fake_store[index].label, label) == 0) {
			memcpy(fake_store[index].bytes, bytes, size);
			fake_store[index].size = size;
			return;
		}
	}

	/* Allocates a free slot. */
	for (index = 0; index < FAKE_SECRETS_MAX; index++) {
		if (!fake_store[index].used) {
			fake_store[index].used = 1;
			(void)snprintf(fake_store[index].label, sizeof(fake_store[index].label), "%s", label);
			memcpy(fake_store[index].bytes, bytes, size);
			fake_store[index].size = size;
			return;
		}
	}
}

/* Checks whether the in-memory fake store holds expected bytes under label. */
static int
fake_has(
	const char *label,
	const char *expected)
{
	size_t index;
	size_t length;

	/* Compares label and exact byte contents. */
	length = strlen(expected);
	for (index = 0; index < FAKE_SECRETS_MAX; index++) {
		if (!fake_store[index].used)
			continue;
		if (strcmp(fake_store[index].label, label) != 0)
			continue;
		if (fake_store[index].size == length &&
		    memcmp(fake_store[index].bytes, expected, length) == 0)
			return 1;
		return 0;
	}

	/* Not present. */
	return 0;
}

/* Fake kl_secret_save controlled by fake_save_script and backed by fake_store. */
int
kl_secret_save(
	const char *label,
	const void *secret,
	size_t size)
{
	size_t label_len;
	int scripted;

	/* Counts every call for assertions. */
	fake_save_calls++;
	if (label == NULL || secret == NULL || size == 0U || size > KL_SECRET_SIZE_MAX)
		return EINVAL;

	scripted = fake_next_error(&fake_save_script);
	if (scripted >= 0)
		return scripted;

	if (size > sizeof(fake_store[0].bytes))
		return ENOSPC;
	fake_put(label, secret, size);

#if defined(TEST_MODE_FAKE)
	/* Simulates a crash right after the daemon persisted the secret. */
	if (fake_save_kill_fd >= 0) {
		label_len = strlen(label);
		(void)write(fake_save_kill_fd, &label_len, sizeof(label_len));
		(void)write(fake_save_kill_fd, label, label_len);
		(void)write(fake_save_kill_fd, &size, sizeof(size));
		(void)write(fake_save_kill_fd, secret, size);
		(void)close(fake_save_kill_fd);
		(void)kill(getpid(), SIGKILL);
		_exit(125);
	}
#else
	(void)label_len;
#endif

	/* Succeeded. */
	return 0;
}

/* Fake kl_secret_load controlled by fake_load_script and backed by fake_store. */
int
kl_secret_load(
	const char *label,
	void *secret,
	size_t *size)
{
	size_t index;
	size_t room;
	int scripted;

	/* Counts every call for assertions. */
	fake_load_calls++;
	if (label == NULL || secret == NULL || size == NULL)
		return EINVAL;

	scripted = fake_next_error(&fake_load_script);
	if (scripted >= 0)
		return scripted;

	/* Optional raw payload for boundary and invalid-character tests. */
	if (fake_raw_active) {
		room = *size;
		*size = fake_raw_size;
		if (fake_raw_size > room)
			return ERANGE;
		if (fake_raw_size != 0U)
			memcpy(secret, fake_raw_bytes, fake_raw_size);
		return 0;
	}

	/* Looks up the label in the in-memory store. */
	for (index = 0; index < FAKE_SECRETS_MAX; index++) {
		if (!fake_store[index].used)
			continue;
		if (strcmp(fake_store[index].label, label) != 0)
			continue;
		room = *size;
		*size = fake_store[index].size;
		if (fake_store[index].size > room)
			return ERANGE;
		memcpy(secret, fake_store[index].bytes, fake_store[index].size);
		return 0;
	}

	/* Absent in daemon. */
	return ENOENT;
}

/* Fake kl_secret_erase controlled by fake_erase_script and backed by fake_store. */
int
kl_secret_erase(
	const char *label)
{
	size_t index;
	int scripted;

	/* Counts every call for assertions. */
	fake_erase_calls++;
	if (label == NULL)
		return EINVAL;
	if (fake_erased_count < FAKE_SECRETS_MAX) {
		(void)snprintf(fake_erased[fake_erased_count], sizeof(fake_erased[0]), "%s", label);
		fake_erased_count++;
	}

	scripted = fake_next_error(&fake_erase_script);
	if (scripted >= 0)
		return scripted;

	/* Removes the entry if present. */
	for (index = 0; index < FAKE_SECRETS_MAX; index++) {
		if (!fake_store[index].used)
			continue;
		if (strcmp(fake_store[index].label, label) != 0)
			continue;
		explicit_bzero(&fake_store[index], sizeof(fake_store[index]));
		return 0;
	}

	/* Absent in daemon. */
	return ENOENT;
}

#endif /* TEST_MODE_FAKE || TEST_MODE_MAIN */

#if defined(TEST_MODE_FAKE)

/* Migrates a single password and deletes the now-empty legacy file. */
static void
scenario_migrate_1(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	const char *content;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "one@example.test\tsample-token-1\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "migrate-1 write legacy");

	error = ml_secret_load(dir, "one@example.test", password, sizeof(password));
	test_check(error == 0, "migrate-1 load rc");
	test_check(strcmp(password, "sample-token-1") == 0, "migrate-1 password match");
	test_check(fake_has("mail one@example.test", "sample-token-1"), "migrate-1 saved to daemon");
	test_check(!path_exists(legacy), "migrate-1 legacy file removed");

	/* Subsequent load comes directly from the daemon without touching legacy. */
	read_wrap_total = 0;
	error = ml_secret_load(dir, "one@example.test", password, sizeof(password));
	test_check(error == 0, "migrate-1 reload rc");
	test_check(strcmp(password, "sample-token-1") == 0, "migrate-1 reload value");
	test_check(read_wrap_total == 0U, "migrate-1 reload did not read disk");
	explicit_bzero(password, sizeof(password));
}

/* Migrates three passwords one by one, removing the legacy file only on the third. */
static void
scenario_migrate_3(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	unsigned char raw[TEST_FILE_MAX];
	struct stat info;
	const char *content;
	size_t length;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "a@example.test\tp-one\nb@example.test\tp-two\nc@example.test\tp-three\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "migrate-3 write legacy");

	/* First account migrates; two remain on disk. */
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "p-one") == 0, "migrate-3 first");
	test_check(fake_has("mail a@example.test", "p-one"), "migrate-3 first in daemon");
	test_check(path_exists(legacy), "migrate-3 legacy still exists after 1");
	test_check(stat(legacy, &info) == 0 && (info.st_mode & 0777) == 0600, "migrate-3 mode 0600");
	test_check(read_raw_file(legacy, raw, sizeof(raw), &length) == 0, "migrate-3 read after 1");
	test_check(length == strlen("b@example.test\tp-two\nc@example.test\tp-three\n") &&
		   memcmp(raw, "b@example.test\tp-two\nc@example.test\tp-three\n", length) == 0,
		   "migrate-3 remaining 2 lines");

	/* Second account migrates; one remains on disk. */
	error = ml_secret_load(dir, "b@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "p-two") == 0, "migrate-3 second");
	test_check(fake_has("mail b@example.test", "p-two"), "migrate-3 second in daemon");
	test_check(path_exists(legacy), "migrate-3 legacy still exists after 2");
	test_check(read_raw_file(legacy, raw, sizeof(raw), &length) == 0, "migrate-3 read after 2");
	test_check(length == strlen("c@example.test\tp-three\n") &&
		   memcmp(raw, "c@example.test\tp-three\n", length) == 0,
		   "migrate-3 remaining 1 line");

	/* Third and last account migrates; legacy file is deleted. */
	error = ml_secret_load(dir, "c@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "p-three") == 0, "migrate-3 third");
	test_check(fake_has("mail c@example.test", "p-three"), "migrate-3 third in daemon");
	test_check(!path_exists(legacy), "migrate-3 legacy removed after last");
	explicit_bzero(password, sizeof(password));
	explicit_bzero(raw, sizeof(raw));
}

/* Failed kl_secret_save during migration still returns the password and leaves legacy untouched. */
static void
scenario_migrate_save_fail(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char fresh[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	unsigned char before[TEST_FILE_MAX];
	unsigned char after[TEST_FILE_MAX];
	const char *content;
	size_t before_len;
	size_t after_len;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	(void)snprintf(fresh, sizeof(fresh), "%s/mailer-accounts.new", dir);
	content = "a@example.test\tkeep-me-a\nb@example.test\tkeep-me-b\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "save-fail write legacy");
	test_check(read_raw_file(legacy, before, sizeof(before), &before_len) == 0, "save-fail snapshot");

	fake_save_script.sticky_error = EIO;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == 0, "save-fail load still succeeds");
	test_check(strcmp(password, "keep-me-a") == 0, "save-fail returns legacy value");
	test_check(read_raw_file(legacy, after, sizeof(after), &after_len) == 0, "save-fail read after");
	test_check(after_len == before_len && memcmp(before, after, before_len) == 0, "save-fail legacy byte-identical");
	test_check(!path_exists(fresh), "save-fail no temp file created");

	/* Also verify with ENOSPC and ETIMEDOUT. */
	fake_save_script.sticky_error = ENOSPC;
	error = ml_secret_load(dir, "b@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "keep-me-b") == 0, "save-fail ENOSPC load");
	test_check(read_raw_file(legacy, after, sizeof(after), &after_len) == 0, "save-fail ENOSPC read");
	test_check(after_len == before_len && memcmp(before, after, before_len) == 0, "save-fail ENOSPC legacy unchanged");
	explicit_bzero(password, sizeof(password));
	explicit_bzero(before, sizeof(before));
	explicit_bzero(after, sizeof(after));
}

/* ENOTSUP preserves the original legacy file behavior without migrating. */
static void
scenario_enotsup(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	struct stat info;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	fake_load_script.sticky_error = ENOTSUP;
	fake_save_script.sticky_error = ENOTSUP;
	fake_erase_script.sticky_error = ENOTSUP;

	test_check(ml_secret_load(dir, "a@example.test", password, sizeof(password)) == ENOENT, "enotsup empty load");
	test_check(ml_secret_save(dir, "a@example.test", "val-a") == 0, "enotsup save a");
	test_check(ml_secret_save(dir, "b@example.test", "val-b") == 0, "enotsup save b");
	test_check(stat(legacy, &info) == 0 && (info.st_mode & 0777) == 0600, "enotsup mode 0600");

	fake_save_calls = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "val-a") == 0, "enotsup load a");
	test_check(fake_save_calls == 0U, "enotsup load does not migrate");
	error = ml_secret_load(dir, "b@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "val-b") == 0, "enotsup load b");

	/* Overwrite, then forget one by one. */
	test_check(ml_secret_save(dir, "a@example.test", "val-a2") == 0, "enotsup overwrite a");
	test_check(ml_secret_load(dir, "a@example.test", password, sizeof(password)) == 0 &&
		   strcmp(password, "val-a2") == 0, "enotsup load a2");
	test_check(ml_secret_save(dir, "a@example.test", "") == 0, "enotsup forget a");
	test_check(ml_secret_load(dir, "a@example.test", password, sizeof(password)) == ENOENT, "enotsup a gone");
	test_check(ml_secret_load(dir, "b@example.test", password, sizeof(password)) == 0 &&
		   strcmp(password, "val-b") == 0, "enotsup b still present");
	test_check(ml_secret_save(dir, "b@example.test", "") == 0, "enotsup forget b");
	test_check(ml_secret_load(dir, "b@example.test", password, sizeof(password)) == ENOENT, "enotsup b gone");
	test_check(!path_exists(legacy), "enotsup legacy removed after last forget");
	explicit_bzero(password, sizeof(password));
}

/* ETIMEDOUT and EIO never write plain text and never read the legacy file. */
static void
scenario_no_plaintext_on_error(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	const char *content;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);

	fake_save_script.sticky_error = ETIMEDOUT;
	test_check(ml_secret_save(dir, "a@example.test", "never-plain") == ETIMEDOUT, "save ETIMEDOUT rc");
	test_check(!path_exists(legacy), "save ETIMEDOUT creates no legacy file");

	fake_save_script.sticky_error = EIO;
	test_check(ml_secret_save(dir, "a@example.test", "never-plain") == EIO, "save EIO rc");
	test_check(!path_exists(legacy), "save EIO creates no legacy file");

	fake_save_script.sticky_error = ENOSPC;
	test_check(ml_secret_save(dir, "a@example.test", "never-plain") == ENOSPC, "save ENOSPC rc");
	test_check(!path_exists(legacy), "save ENOSPC creates no legacy file");

	/* Even when a legacy file already exists, non-ENOENT daemon errors never read it. */
	content = "a@example.test\told-plain\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "write legacy for load guard");
	fake_load_script.sticky_error = ETIMEDOUT;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == ETIMEDOUT, "load ETIMEDOUT rc");
	test_check(password[0] == '\0', "load ETIMEDOUT empty password");
	test_check(read_wrap_total == 0U, "load ETIMEDOUT did not read legacy");

	fake_load_script.sticky_error = EIO;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EIO, "load EIO rc");
	test_check(password[0] == '\0', "load EIO empty password");
	test_check(read_wrap_total == 0U, "load EIO did not read legacy");
	explicit_bzero(password, sizeof(password));
}

/* Daemon values containing NUL, newline, CR or >255 bytes are rejected with EINVAL. */
static void
scenario_validate_loaded(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	const char *content;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "a@example.test\tfallback-must-not-be-used\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "validate write legacy");
	fake_raw_active = 1;

	/* Embedded NUL. */
	memcpy(fake_raw_bytes, "abc\0def", 7);
	fake_raw_size = 7;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EINVAL && password[0] == '\0' && read_wrap_total == 0U, "reject embedded NUL");

	/* Embedded LF. */
	memcpy(fake_raw_bytes, "abc\ndef", 7);
	fake_raw_size = 7;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EINVAL && password[0] == '\0' && read_wrap_total == 0U, "reject embedded LF");

	/* Embedded CR. */
	memcpy(fake_raw_bytes, "abc\rdef", 7);
	fake_raw_size = 7;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EINVAL && password[0] == '\0' && read_wrap_total == 0U, "reject embedded CR");

	/* Exact 255 bytes is accepted. */
	memset(fake_raw_bytes, 'x', 255);
	fake_raw_size = 255;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == 0 && strlen(password) == 255U, "accept 255-byte password");

	/* 256 bytes is rejected with EINVAL. */
	memset(fake_raw_bytes, 'y', 256);
	fake_raw_size = 256;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EINVAL && password[0] == '\0' && read_wrap_total == 0U, "reject 256-byte password");

	/* >256 bytes (ERANGE from kl_secret_load) is mapped to EINVAL. */
	memset(fake_raw_bytes, 'z', 300);
	fake_raw_size = 300;
	read_wrap_total = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EINVAL && password[0] == '\0' && read_wrap_total == 0U, "reject 300-byte password");

	/* 0 bytes is rejected with EINVAL. */
	fake_raw_size = 0;
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == EINVAL && password[0] == '\0', "reject empty daemon secret");
	explicit_bzero(password, sizeof(password));
}

/* Unreadable passwords -> rename and save -> readable again: every password survives. */
static void
scenario_unread_rename_save(
	const char *dir)
{
	struct ml_account_config accounts[3];
	struct ml_account_config loaded[3];
	size_t count;
	int error;

	fake_reset();
	make_account(&accounts[0], "Alice", "alice@example.test", "p-alice");
	make_account(&accounts[1], "Bob", "bob@example.test", "p-bob");
	make_account(&accounts[2], "Carol", "carol@example.test", "p-carol");
	test_check(ml_accounts_save(dir, accounts, 3U) == 0, "rename initial save");

	/* Daemon becomes unreachable. */
	fake_load_script.sticky_error = ETIMEDOUT;
	error = ml_accounts_load(dir, loaded, 3U, &count);
	test_check(error == ETIMEDOUT && count == 3U, "rename load timed out");
	test_check(loaded[0].password_unread == 1 && loaded[0].password[0] == '\0', "rename acct 0 unread");
	test_check(loaded[1].password_unread == 1 && loaded[1].password[0] == '\0', "rename acct 1 unread");
	test_check(loaded[2].password_unread == 1 && loaded[2].password[0] == '\0', "rename acct 2 unread");

	/* Rename account 0 and save while all three are marked unread. */
	(void)snprintf(loaded[0].name, sizeof(loaded[0].name), "Alice Renamed");
	fake_save_calls = 0;
	fake_erase_calls = 0;
	test_check(ml_accounts_save(dir, loaded, count) == 0, "rename save while unread");
	test_check(fake_save_calls == 0U && fake_erase_calls == 0U, "rename save skipped secret writes");

	/* Daemon recovers; all three passwords and the new name are present. */
	fake_load_script.sticky_error = -1;
	error = ml_accounts_load(dir, loaded, 3U, &count);
	test_check(error == 0 && count == 3U, "rename reload succeeded");
	test_check(strcmp(loaded[0].name, "Alice Renamed") == 0, "rename persisted");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "p-alice") == 0, "rename alice password kept");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "p-bob") == 0, "rename bob password kept");
	test_check(loaded[2].password_unread == 0 && strcmp(loaded[2].password, "p-carol") == 0, "rename carol password kept");
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
}

/* Daemon ENOENT + mode 0000 legacy file -> rename and save -> chmod 0600 -> passwords survive. */
static void
scenario_legacy_mode0_rename_save(
	const char *dir)
{
	struct ml_account_config accounts[2];
	struct ml_account_config loaded[2];
	char legacy[ML_PATH_MAX];
	const char *content;
	size_t count;
	int error;

	/* mode 0000 does not prevent root from reading; fail explicitly as unrun. */
	if (geteuid() == 0) {
		fprintf(stderr, "FAIL: legacy-mode0-rename-save cannot run as root (mode 0000 ineffective)\n");
		test_failures++;
		return;
	}

	fake_reset();
	make_account(&accounts[0], "A", "a@example.test", "");
	make_account(&accounts[1], "B", "b@example.test", "");
	test_check(write_conf_only(dir, accounts, 2U) == 0, "mode0 write conf");

	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "a@example.test\tlegacy-a\nb@example.test\tlegacy-b\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "mode0 write legacy");
	test_check(chmod(legacy, 0000) == 0, "mode0 chmod 0000");

	/* Load fails with EACCES and marks both accounts unread. */
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == EACCES && count == 2U, "mode0 load EACCES");
	test_check(loaded[0].password_unread == 1 && loaded[0].password[0] == '\0', "mode0 acct 0 unread");
	test_check(loaded[1].password_unread == 1 && loaded[1].password[0] == '\0', "mode0 acct 1 unread");

	/* Rename account 0 and save; legacy file must stay untouched. */
	(void)snprintf(loaded[0].name, sizeof(loaded[0].name), "A Updated");
	test_check(ml_accounts_save(dir, loaded, count) == 0, "mode0 save while unread");

	/* Restore legacy readability and reload: both passwords survive and migrate. */
	test_check(chmod(legacy, 0600) == 0, "mode0 chmod 0600");
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == 0 && count == 2U, "mode0 reload ok");
	test_check(strcmp(loaded[0].name, "A Updated") == 0, "mode0 rename kept");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "legacy-a") == 0, "mode0 a survived");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "legacy-b") == 0, "mode0 b survived");
	test_check(!path_exists(legacy), "mode0 legacy migrated and removed");
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
}

/* Mid-read EIO on legacy file marks accounts unread, preserves passwords across save, then recovers. */
static void
scenario_legacy_midread_eio(
	const char *dir)
{
	struct ml_account_config accounts[2];
	struct ml_account_config loaded[2];
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	const char *content;
	size_t count;
	int error;

	fake_reset();
	make_account(&accounts[0], "First", "first@example.test", "");
	make_account(&accounts[1], "Second", "second@example.test", "");
	test_check(write_conf_only(dir, accounts, 2U) == 0, "midread write conf");

	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "first@example.test\tmid-pass-1\nsecond@example.test\tmid-pass-2\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "midread write legacy");

	/* Even when line 1 has been read completely, a subsequent EIO must fail the load. */
	read_fault_active = 1;
	read_fault_first_chunk = strlen("first@example.test\tmid-pass-1\n");
	read_fault_calls = 0;
	error = ml_secret_load(dir, "first@example.test", password, sizeof(password));
	read_fault_active = 0;
	test_check(error == EIO && password[0] == '\0', "midread EIO after line 1 still returns EIO");
	test_check(path_exists(legacy), "midread EIO did not remove legacy");

	/* Same mid-read EIO during ml_accounts_load: marks all unread and stops after first EIO. */
	read_fault_active = 1;
	read_fault_first_chunk = 10U;
	read_fault_calls = 0;
	fake_load_calls = 0;
	error = ml_accounts_load(dir, loaded, 2U, &count);
	read_fault_active = 0;
	test_check(error == EIO && count == 2U, "midread accounts load EIO");
	test_check(fake_load_calls == 1U, "midread EIO stopped after first account");
	test_check(loaded[0].password_unread == 1 && loaded[0].password[0] == '\0', "midread acct 0 unread");
	test_check(loaded[1].password_unread == 1 && loaded[1].password[0] == '\0', "midread acct 1 unread");

	/* Rename and save while unread. */
	(void)snprintf(loaded[0].name, sizeof(loaded[0].name), "First Renamed");
	test_check(ml_accounts_save(dir, loaded, count) == 0, "midread save while unread");

	/* After the read fault clears, both passwords survive and migrate. */
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == 0 && count == 2U, "midread reload ok");
	test_check(strcmp(loaded[0].name, "First Renamed") == 0, "midread rename kept");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "mid-pass-1") == 0, "midread first kept");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "mid-pass-2") == 0, "midread second kept");
	test_check(!path_exists(legacy), "midread legacy migrated and removed");
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
}

/* Saving a trusted certificate fingerprint while passwords are unread preserves every password. */
static void
scenario_unread_trust_pin(
	const char *dir)
{
	struct ml_account_config accounts[2];
	struct ml_account_config loaded[2];
	struct ml_account_config pinned;
	const struct ml_account_config *stored;
	const char *fingerprint;
	size_t count;
	size_t index;
	int error;

	fake_reset();
	ml_store_release();
	make_account(&accounts[0], "One", "one@example.test", "pin-pw-1");
	make_account(&accounts[1], "Two", "two@example.test", "pin-pw-2");
	test_check(ml_accounts_save(dir, accounts, 2U) == 0, "pin initial save");

	/* Load while daemon fails, then add to store just as Mail's startup does. */
	fake_load_script.sticky_error = EIO;
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == EIO && count == 2U, "pin load failed with EIO");
	for (index = 0; index < count; index++)
		test_check(ml_store_add_account(&loaded[index]) == (int)index, "pin store add");

	/* Simulate trusting a certificate pin (ml_trust path) and saving accounts. */
	fingerprint = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	stored = ml_accounts(&count);
	pinned = stored[0];
	(void)snprintf(pinned.imap.pin, sizeof(pinned.imap.pin), "%s", fingerprint);
	test_check(ml_store_set_account(0, &pinned) == 0, "pin store set");
	explicit_bzero(&pinned, sizeof(pinned));

	fake_save_calls = 0;
	fake_erase_calls = 0;
	stored = ml_accounts(&count);
	test_check(ml_accounts_save(dir, stored, count) == 0, "pin save accounts");
	test_check(fake_save_calls == 0U && fake_erase_calls == 0U, "pin save skipped secrets");

	/* Reload after daemon recovers: pin and both passwords are intact. */
	fake_load_script.sticky_error = -1;
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == 0 && count == 2U, "pin reload ok");
	test_check(strcmp(loaded[0].imap.pin, fingerprint) == 0, "pin persisted");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "pin-pw-1") == 0, "pin pw 1 kept");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "pin-pw-2") == 0, "pin pw 2 kept");
	ml_store_release();
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
}

/* Sixteen accounts query the daemon only once when ETIMEDOUT or EIO occurs. */
static void
scenario_short_circuit_16(
	const char *dir)
{
	struct ml_account_config accounts[ML_ACCOUNTS_MAX];
	struct ml_account_config loaded[ML_ACCOUNTS_MAX];
	char name[32];
	char address[64];
	char password[32];
	size_t count;
	size_t index;
	int error;

	fake_reset();
	for (index = 0; index < ML_ACCOUNTS_MAX; index++) {
		(void)snprintf(name, sizeof(name), "User %zu", index);
		(void)snprintf(address, sizeof(address), "u%zu@example.test", index);
		(void)snprintf(password, sizeof(password), "pw-%zu", index);
		make_account(&accounts[index], name, address, password);
	}

	test_check(ml_accounts_save(dir, accounts, ML_ACCOUNTS_MAX) == 0, "16 initial save");

	/* ETIMEDOUT on first account -> 1 call total, all 16 marked unread. */
	fake_load_calls = 0;
	fake_load_script.sticky_error = ETIMEDOUT;
	error = ml_accounts_load(dir, loaded, ML_ACCOUNTS_MAX, &count);
	test_check(error == ETIMEDOUT && count == ML_ACCOUNTS_MAX, "16 ETIMEDOUT rc");
	test_check(fake_load_calls == 1U, "16 ETIMEDOUT only 1 daemon query");
	for (index = 0; index < ML_ACCOUNTS_MAX; index++)
		test_check(loaded[index].password_unread == 1 && loaded[index].password[0] == '\0', "16 ETIMEDOUT all marked");

	/* EIO on first account -> 1 call total, all 16 marked unread. */
	fake_load_calls = 0;
	fake_load_script.sticky_error = EIO;
	error = ml_accounts_passwords(dir, loaded, ML_ACCOUNTS_MAX);
	test_check(error == EIO, "16 EIO rc");
	test_check(fake_load_calls == 1U, "16 EIO only 1 daemon query");
	for (index = 0; index < ML_ACCOUNTS_MAX; index++)
		test_check(loaded[index].password_unread == 1 && loaded[index].password[0] == '\0', "16 EIO all marked");

	/* Two succeed then third gets EIO -> 3 calls total; first two keep passwords, rest marked unread. */
	fake_load_calls = 0;
	fake_load_script.sticky_error = -1;
	fake_load_script.cursor = 0;
	fake_load_script.count = 3;
	fake_load_script.errors[0] = -1;
	fake_load_script.errors[1] = -1;
	fake_load_script.errors[2] = EIO;
	error = ml_accounts_passwords(dir, loaded, ML_ACCOUNTS_MAX);
	test_check(error == EIO, "16 partial EIO rc");
	test_check(fake_load_calls == 3U, "16 partial EIO stopped at 3rd");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "pw-0") == 0, "16 partial 0 ok");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "pw-1") == 0, "16 partial 1 ok");
	for (index = 2; index < ML_ACCOUNTS_MAX; index++)
		test_check(loaded[index].password_unread == 1 && loaded[index].password[0] == '\0', "16 partial tail marked");

	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
	explicit_bzero(password, sizeof(password));
}

/* Removing one account while passwords are unread forgets only that account. */
static void
scenario_unread_remove_one(
	const char *dir)
{
	struct ml_account_config accounts[3];
	struct ml_account_config loaded[3];
	const struct ml_account_config *stored;
	char removed_address[ML_TEXT_MAX];
	char check_pw[ML_TEXT_MAX];
	size_t count;
	size_t index;
	int error;

	fake_reset();
	ml_store_release();
	make_account(&accounts[0], "A", "a@example.test", "rm-pw-a");
	make_account(&accounts[1], "B", "b@example.test", "rm-pw-b");
	make_account(&accounts[2], "C", "c@example.test", "rm-pw-c");
	test_check(ml_accounts_save(dir, accounts, 3U) == 0, "remove initial save");

	/* Load while unread and populate store. */
	fake_load_script.sticky_error = ETIMEDOUT;
	error = ml_accounts_load(dir, loaded, 3U, &count);
	test_check(error == ETIMEDOUT && count == 3U, "remove unread load");
	for (index = 0; index < count; index++)
		test_check(ml_store_add_account(&loaded[index]) == (int)index, "remove store add");

	/* Remove account 1 (B) following ml_remove_account's exact sequence. */
	stored = ml_accounts(&count);
	(void)snprintf(removed_address, sizeof(removed_address), "%s", stored[1].address);
	test_check(ml_store_remove_account(1) == 0, "remove from store");
	stored = ml_accounts(&count);
	test_check(count == 2U, "store now has 2 accounts");
	test_check(ml_accounts_save(dir, stored, count) == 0, "remove save remaining");
	test_check(ml_secret_save(dir, removed_address, "") == 0, "remove forget target");

	/* Daemon recovers: A and C keep their passwords; B is gone. */
	fake_load_script.sticky_error = -1;
	error = ml_accounts_load(dir, loaded, 3U, &count);
	test_check(error == 0 && count == 2U, "remove reload 2 accounts");
	test_check(strcmp(loaded[0].address, "a@example.test") == 0 && strcmp(loaded[0].password, "rm-pw-a") == 0, "remove A kept");
	test_check(strcmp(loaded[1].address, "c@example.test") == 0 && strcmp(loaded[1].password, "rm-pw-c") == 0, "remove C kept");
	test_check(ml_secret_load(dir, "b@example.test", check_pw, sizeof(check_pw)) == ENOENT, "remove B forgotten");
	ml_store_release();
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
	explicit_bzero(check_pw, sizeof(check_pw));
}

/* Forgetting removes from both the legacy file and the daemon, tolerating ENOENT. */
static void
scenario_forget(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	const char *content;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "a@example.test\told-a\nb@example.test\told-b\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "forget write legacy");
	fake_put("mail a@example.test", "new-a", 5);
	fake_put("mail b@example.test", "new-b", 5);

	/* Forget a: gone from both stores; b still in both. */
	test_check(ml_secret_save(dir, "a@example.test", "") == 0, "forget a");
	test_check(ml_secret_load(dir, "a@example.test", password, sizeof(password)) == ENOENT, "forget a load ENOENT");
	test_check(!fake_has("mail a@example.test", "new-a"), "forget a gone from daemon");
	test_check(path_exists(legacy), "forget a keeps legacy for b");

	/* Forgetting an already absent address returns 0. */
	test_check(ml_secret_save(dir, "a@example.test", "") == 0, "forget a twice returns 0");

	/* Forget b: legacy file deleted and daemon entry gone. */
	test_check(ml_secret_save(dir, "b@example.test", "") == 0, "forget b");
	test_check(!path_exists(legacy), "forget b removes legacy file");
	test_check(ml_secret_load(dir, "b@example.test", password, sizeof(password)) == ENOENT, "forget b load ENOENT");
	explicit_bzero(password, sizeof(password));
}

/* When the legacy file cannot be rewritten or unlinked, forgetting returns errno and leaves the daemon untouched. */
static void
scenario_forget_legacy_unwritable(
	const char *dir)
{
	char legacy[ML_PATH_MAX + 32U];
	char subdir[ML_PATH_MAX];
	const char *content;
	int error;

	/* Permission checks require non-root. */
	if (geteuid() == 0) {
		fprintf(stderr, "FAIL: forget-legacy-unwritable cannot run as root\n");
		test_failures++;
		return;
	}

	fake_reset();
	(void)snprintf(subdir, sizeof(subdir), "%s/box", dir);
	test_check(mkdir(subdir, 0700) == 0, "unwritable mkdir");
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", subdir);
	content = "a@example.test\told-a\nb@example.test\told-b\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "unwritable write legacy");
	fake_put("mail a@example.test", "daemon-a", 8);

	/* Case A: unreadable legacy file (mode 0000). */
	test_check(chmod(legacy, 0000) == 0, "unwritable chmod file 0000");
	fake_erase_calls = 0;
	error = ml_secret_save(subdir, "a@example.test", "");
	test_check(error == EACCES, "forget unreadable legacy returns EACCES");
	test_check(fake_erase_calls == 0U, "forget unreadable legacy did not touch daemon");
	test_check(fake_has("mail a@example.test", "daemon-a"), "daemon secret still present after mode 0");
	test_check(chmod(legacy, 0600) == 0, "unwritable restore file 0600");

	/* Case B: readable legacy file with 2 lines inside unwritable directory (mode 0500). */
	test_check(chmod(subdir, 0500) == 0, "unwritable chmod dir 0500");
	fake_erase_calls = 0;
	error = ml_secret_save(subdir, "a@example.test", "");
	test_check(error == EACCES, "forget in ro dir (2 lines) returns EACCES");
	test_check(fake_erase_calls == 0U, "forget in ro dir (2 lines) did not touch daemon");
	test_check(fake_has("mail a@example.test", "daemon-a"), "daemon secret still present after ro dir 2");
	test_check(chmod(subdir, 0700) == 0, "unwritable restore dir 0700");

	/* Case C: last line in unwritable directory (unlink fails). */
	content = "a@example.test\told-a\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "unwritable write 1 line");
	test_check(chmod(subdir, 0500) == 0, "unwritable chmod dir 0500 again");
	fake_erase_calls = 0;
	error = ml_secret_save(subdir, "a@example.test", "");
	test_check(error == EACCES, "forget in ro dir (1 line) returns EACCES");
	test_check(fake_erase_calls == 0U, "forget in ro dir (1 line) did not touch daemon");
	test_check(fake_has("mail a@example.test", "daemon-a"), "daemon secret still present after ro dir 1");
	test_check(chmod(subdir, 0700) == 0, "unwritable restore dir 0700 end");
}

/* Saving a new password succeeds even if the legacy file cannot be modified, and loads return the new password. */
static void
scenario_save_legacy_unwritable(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	const char *content;
	int error;

	/* Permission checks require non-root. */
	if (geteuid() == 0) {
		fprintf(stderr, "FAIL: save-legacy-unwritable cannot run as root\n");
		test_failures++;
		return;
	}

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	content = "a@example.test\told-legacy-pw\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "save-unwritable write legacy");
	test_check(chmod(legacy, 0000) == 0, "save-unwritable chmod 0000");

	error = ml_secret_save(dir, "a@example.test", "fresh-daemon-pw");
	test_check(error == 0, "save with unreadable legacy returns 0");

	/* Even once legacy becomes readable again with the old value, load prefers the daemon. */
	test_check(chmod(legacy, 0600) == 0, "save-unwritable restore 0600");
	error = ml_secret_load(dir, "a@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "fresh-daemon-pw") == 0, "load returns newer daemon password");
	explicit_bzero(password, sizeof(password));
}

/* Handles a 255-byte address (and 255-byte password) through migration, save, load and forget. */
static void
scenario_address_255(
	const char *dir)
{
	struct ml_account_config accounts[1];
	struct ml_account_config loaded[1];
	char address[ML_TEXT_MAX];
	char password[ML_TEXT_MAX];
	char loaded_pw[ML_TEXT_MAX];
	char legacy[ML_PATH_MAX];
	char line[ML_TEXT_MAX * 2U + 4U];
	char label[KL_SECRET_LABEL_MAX];
	size_t count;
	int error;

	fake_reset();

	/* Exact 255-byte address: 243 'a' characters + "@example.com" (12). */
	memset(address, 'a', 243);
	memcpy(address + 243, "@example.com", 13);
	test_check(strlen(address) == 255U, "address is 255 bytes");

	/* Exact 255-byte password. */
	memset(password, 'p', 255);
	password[255] = '\0';
	test_check(strlen(password) == 255U, "password is 255 bytes");

	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	(void)snprintf(line, sizeof(line), "%s\t%s\n", address, password);
	test_check(write_raw_file(legacy, line, strlen(line), 0600) == 0, "255 write legacy");

	make_account(&accounts[0], "Long", address, "");
	test_check(write_conf_only(dir, accounts, 1U) == 0, "255 write conf");

	/* Load migrates the 255-byte address and 255-byte password. */
	error = ml_accounts_load(dir, loaded, 1U, &count);
	test_check(error == 0 && count == 1U, "255 load and migrate");
	test_check(strcmp(loaded[0].address, address) == 0, "255 address round-trip");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, password) == 0, "255 password round-trip");
	test_check(!path_exists(legacy), "255 legacy file removed");

	(void)snprintf(label, sizeof(label), "mail %s", address);
	test_check(fake_has(label, password), "255 stored under mail label");

	/* Overwrite and forget with the 255-byte address. */
	test_check(ml_secret_save(dir, address, "short-replacement") == 0, "255 overwrite");
	test_check(ml_secret_load(dir, address, loaded_pw, sizeof(loaded_pw)) == 0 &&
		   strcmp(loaded_pw, "short-replacement") == 0, "255 load overwritten");
	test_check(ml_secret_save(dir, address, "") == 0, "255 forget");
	test_check(ml_secret_load(dir, address, loaded_pw, sizeof(loaded_pw)) == ENOENT, "255 gone after forget");
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
	explicit_bzero(password, sizeof(password));
	explicit_bzero(loaded_pw, sizeof(loaded_pw));
	explicit_bzero(line, sizeof(line));
}

/* Stops a child right after kl_secret_save succeeds; the next load removes legacy and .new. */
static void
scenario_interrupted_move(
	const char *dir)
{
	char legacy[ML_PATH_MAX];
	char fresh[ML_PATH_MAX];
	char password[ML_TEXT_MAX];
	char saved_label[KL_SECRET_LABEL_MAX];
	char saved_secret[ML_TEXT_MAX];
	unsigned char raw[TEST_FILE_MAX];
	const char *content;
	size_t label_len;
	size_t secret_len;
	size_t length;
	ssize_t got;
	pid_t pid;
	int fds[2];
	int status;
	int error;

	fake_reset();
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", dir);
	(void)snprintf(fresh, sizeof(fresh), "%s/mailer-accounts.new", dir);

	/* Single-line legacy file plus a leftover .new file from an earlier interrupted rewrite. */
	content = "one@example.test\tsample-crash-1\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "interrupted write legacy");
	test_check(write_raw_file(fresh, content, strlen(content), 0600) == 0, "interrupted write .new");

	/* Forks a child that dies with SIGKILL immediately after kl_secret_save succeeds. */
	test_check(pipe(fds) == 0, "interrupted pipe");
	pid = fork();
	test_check(pid >= 0, "interrupted fork");
	if (pid == 0) {
		(void)close(fds[0]);
		fake_save_kill_fd = fds[1];
		(void)ml_secret_load(dir, "one@example.test", password, sizeof(password));
		_exit(124);
	}

	/* Receives the persisted secret from the child and mirrors it into the parent's fake daemon. */
	(void)close(fds[1]);
	label_len = 0;
	secret_len = 0;
	memset(saved_label, 0, sizeof(saved_label));
	memset(saved_secret, 0, sizeof(saved_secret));
	got = read(fds[0], &label_len, sizeof(label_len));
	test_check(got == (ssize_t)sizeof(label_len) && label_len < sizeof(saved_label), "interrupted read label len");
	if (label_len < sizeof(saved_label)) {
		got = read(fds[0], saved_label, label_len);
		test_check(got == (ssize_t)label_len, "interrupted read label");
		saved_label[label_len] = '\0';
	}

	got = read(fds[0], &secret_len, sizeof(secret_len));
	test_check(got == (ssize_t)sizeof(secret_len) && secret_len < sizeof(saved_secret), "interrupted read secret len");
	if (secret_len < sizeof(saved_secret)) {
		got = read(fds[0], saved_secret, secret_len);
		test_check(got == (ssize_t)secret_len, "interrupted read secret");
		saved_secret[secret_len] = '\0';
	}

	(void)close(fds[0]);
	status = 0;
	test_check(waitpid(pid, &status, 0) == pid, "interrupted waitpid");
	test_check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "interrupted child killed");
	fake_put(saved_label, saved_secret, secret_len);
	explicit_bzero(saved_secret, sizeof(saved_secret));

	/* Before the next load, both the legacy file and leftover .new are still on disk. */
	test_check(path_exists(legacy), "interrupted legacy remains before next load");
	test_check(path_exists(fresh), "interrupted .new remains before next load");

	/* The next load reads from the daemon and removes both the legacy file and .new. */
	error = ml_secret_load(dir, "one@example.test", password, sizeof(password));
	test_check(error == 0, "interrupted next load rc");
	test_check(strcmp(password, "sample-crash-1") == 0, "interrupted next load password");
	test_check(!path_exists(legacy), "interrupted legacy removed on next load");
	test_check(!path_exists(fresh), "interrupted .new removed on next load");

	/* Also checks a two-line legacy file where only the migrated entry should be removed. */
	fake_reset();
	content = "first@example.test\tsample-crash-a\nsecond@example.test\tsample-crash-b\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "interrupted2 write legacy");
	test_check(pipe(fds) == 0, "interrupted2 pipe");
	pid = fork();
	test_check(pid >= 0, "interrupted2 fork");
	if (pid == 0) {
		(void)close(fds[0]);
		fake_save_kill_fd = fds[1];
		(void)ml_secret_load(dir, "first@example.test", password, sizeof(password));
		_exit(124);
	}

	(void)close(fds[1]);
	label_len = 0;
	secret_len = 0;
	got = read(fds[0], &label_len, sizeof(label_len));
	test_check(got == (ssize_t)sizeof(label_len) && label_len < sizeof(saved_label), "interrupted2 read label len");
	if (label_len < sizeof(saved_label)) {
		got = read(fds[0], saved_label, label_len);
		test_check(got == (ssize_t)label_len, "interrupted2 read label");
		saved_label[label_len] = '\0';
	}

	got = read(fds[0], &secret_len, sizeof(secret_len));
	test_check(got == (ssize_t)sizeof(secret_len) && secret_len < sizeof(saved_secret), "interrupted2 read secret len");
	if (secret_len < sizeof(saved_secret)) {
		got = read(fds[0], saved_secret, secret_len);
		test_check(got == (ssize_t)secret_len, "interrupted2 read secret");
		saved_secret[secret_len] = '\0';
	}

	(void)close(fds[0]);
	status = 0;
	test_check(waitpid(pid, &status, 0) == pid, "interrupted2 waitpid");
	test_check(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL, "interrupted2 child killed");
	fake_put(saved_label, saved_secret, secret_len);
	explicit_bzero(saved_secret, sizeof(saved_secret));

	error = ml_secret_load(dir, "first@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "sample-crash-a") == 0, "interrupted2 reload first");
	test_check(path_exists(legacy), "interrupted2 legacy kept for second");
	test_check(read_raw_file(legacy, raw, sizeof(raw), &length) == 0, "interrupted2 read legacy");
	test_check(length == strlen("second@example.test\tsample-crash-b\n") &&
		   memcmp(raw, "second@example.test\tsample-crash-b\n", length) == 0,
		   "interrupted2 only second line remains");

	/* Loading the second entry removes the file. */
	error = ml_secret_load(dir, "second@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "sample-crash-b") == 0, "interrupted2 load second");
	test_check(!path_exists(legacy), "interrupted2 legacy removed after second");
	explicit_bzero(password, sizeof(password));
	explicit_bzero(raw, sizeof(raw));
}

/* When the legacy file cannot be rewritten at migration time, making it writable lets the next load clear it. */
static void
scenario_retry_unwritable_legacy(
	const char *dir)
{
	char subdir[ML_PATH_MAX];
	char legacy[ML_PATH_MAX + 32U];
	char fresh[ML_PATH_MAX + 32U];
	char password[ML_TEXT_MAX];
	unsigned char raw[TEST_FILE_MAX];
	const char *content;
	size_t length;
	int error;

	/* Directory permission checks require non-root. */
	if (geteuid() == 0) {
		fprintf(stderr, "FAIL: retry-unwritable-legacy cannot run as root\n");
		test_failures++;
		return;
	}

	fake_reset();
	(void)snprintf(subdir, sizeof(subdir), "%s/retrybox", dir);
	test_check(mkdir(subdir, 0700) == 0, "retry-unwritable mkdir");
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", subdir);
	(void)snprintf(fresh, sizeof(fresh), "%s/mailer-accounts.new", subdir);
	content = "a@example.test\tretry-pw-a\nb@example.test\tretry-pw-b\n";
	test_check(write_raw_file(legacy, content, strlen(content), 0600) == 0, "retry-unwritable write legacy");

	/* Makes the directory read-only so the legacy file cannot be rewritten during migration. */
	test_check(chmod(subdir, 0500) == 0, "retry-unwritable chmod dir 0500");
	error = ml_secret_load(subdir, "a@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "retry-pw-a") == 0, "retry-unwritable first load a");
	test_check(fake_has("mail a@example.test", "retry-pw-a"), "retry-unwritable a moved to daemon");
	test_check(read_raw_file(legacy, raw, sizeof(raw), &length) == 0, "retry-unwritable read while ro");
	test_check(length == strlen(content) && memcmp(raw, content, length) == 0, "retry-unwritable legacy still has a while ro");

	/* Makes the directory writable again; the next load removes a's line and keeps b. */
	test_check(chmod(subdir, 0700) == 0, "retry-unwritable chmod dir 0700");
	error = ml_secret_load(subdir, "a@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "retry-pw-a") == 0, "retry-unwritable second load a");
	test_check(path_exists(legacy), "retry-unwritable legacy remains for b");
	test_check(read_raw_file(legacy, raw, sizeof(raw), &length) == 0, "retry-unwritable read after rewrite");
	test_check(length == strlen("b@example.test\tretry-pw-b\n") &&
		   memcmp(raw, "b@example.test\tretry-pw-b\n", length) == 0,
		   "retry-unwritable only b remains");

	/* Leaves a stale .new, makes the directory read-only, migrates b, then restores write access. */
	test_check(write_raw_file(fresh, "b@example.test\tstale\n", 21U, 0600) == 0, "retry-unwritable write stale .new");
	test_check(chmod(subdir, 0500) == 0, "retry-unwritable chmod dir 0500 for b");
	error = ml_secret_load(subdir, "b@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "retry-pw-b") == 0, "retry-unwritable first load b");
	test_check(path_exists(legacy), "retry-unwritable legacy still present while ro");
	test_check(chmod(subdir, 0700) == 0, "retry-unwritable chmod dir 0700 for b");

	error = ml_secret_load(subdir, "b@example.test", password, sizeof(password));
	test_check(error == 0 && strcmp(password, "retry-pw-b") == 0, "retry-unwritable second load b");
	test_check(!path_exists(legacy), "retry-unwritable legacy removed after writable");
	test_check(!path_exists(fresh), "retry-unwritable .new removed after writable");
	explicit_bzero(password, sizeof(password));
	explicit_bzero(raw, sizeof(raw));
}

/* Saves remaining accounts after a per-account ENOSPC error, but stops on ETIMEDOUT or EIO. */
static void
scenario_save_continue_on_error(
	const char *dir)
{
	struct ml_account_config accounts[3];
	int error;

	fake_reset();
	make_account(&accounts[0], "One", "one@example.test", "save-pw-1");
	make_account(&accounts[1], "Two", "two@example.test", "save-pw-2");
	make_account(&accounts[2], "Three", "three@example.test", "save-pw-3");

	/* First account fails with ENOSPC; second and third must still be saved. */
	fake_save_calls = 0;
	fake_save_script.count = 3;
	fake_save_script.cursor = 0;
	fake_save_script.errors[0] = ENOSPC;
	fake_save_script.errors[1] = -1;
	fake_save_script.errors[2] = -1;
	error = ml_accounts_save(dir, accounts, 3U);
	test_check(error == ENOSPC, "continue ENOSPC returns error");
	test_check(fake_save_calls == 3U, "continue ENOSPC tried all 3 accounts");
	test_check(!fake_has("mail one@example.test", "save-pw-1"), "continue ENOSPC first not stored");
	test_check(fake_has("mail two@example.test", "save-pw-2"), "continue ENOSPC second stored");
	test_check(fake_has("mail three@example.test", "save-pw-3"), "continue ENOSPC third stored");

	/* Multiple non-transport failures return the last error while saving the remaining account. */
	fake_reset();
	fake_save_script.count = 3;
	fake_save_script.cursor = 0;
	fake_save_script.errors[0] = ENOSPC;
	fake_save_script.errors[1] = EACCES;
	fake_save_script.errors[2] = -1;
	error = ml_accounts_save(dir, accounts, 3U);
	test_check(error == EACCES, "continue returns last error");
	test_check(fake_save_calls == 3U, "continue multi-error tried all 3 accounts");
	test_check(fake_has("mail three@example.test", "save-pw-3"), "continue multi-error third stored");

	/* ETIMEDOUT stops immediately without waiting on later accounts. */
	fake_reset();
	fake_save_script.count = 3;
	fake_save_script.cursor = 0;
	fake_save_script.errors[0] = ETIMEDOUT;
	fake_save_script.errors[1] = -1;
	fake_save_script.errors[2] = -1;
	error = ml_accounts_save(dir, accounts, 3U);
	test_check(error == ETIMEDOUT, "stop ETIMEDOUT returns error");
	test_check(fake_save_calls == 1U, "stop ETIMEDOUT stops after first");

	/* EIO stops immediately without waiting on later accounts. */
	fake_reset();
	fake_save_script.count = 3;
	fake_save_script.cursor = 0;
	fake_save_script.errors[0] = EIO;
	fake_save_script.errors[1] = -1;
	fake_save_script.errors[2] = -1;
	error = ml_accounts_save(dir, accounts, 3U);
	test_check(error == EIO, "stop EIO returns error");
	test_check(fake_save_calls == 1U, "stop EIO stops after first");
	explicit_bzero(accounts, sizeof(accounts));
}

/* Two windows: saving from a window with an empty password must not erase another window's password. */
static void
scenario_two_windows_empty_save(
	const char *dir)
{
	struct ml_account_config initial[1];
	struct ml_account_config win_a[2];
	struct ml_account_config win_b[2];
	struct ml_account_config reloaded[2];
	const char *fingerprint;
	size_t count_a;
	size_t count_b;
	size_t count_r;
	int error;

	/* Case A: account daemon store. */
	fake_reset();
	make_account(&initial[0], "Shared", "shared@example.test", "");
	test_check(write_conf_only(dir, initial, 1U) == 0, "two-win write conf");

	/* Window A opens while the account has ENOENT (password_unread == 0, password empty). */
	error = ml_accounts_load(dir, win_a, 2U, &count_a);
	test_check(error == 0 && count_a == 1U, "two-win A load");
	test_check(win_a[0].password_unread == 0 && win_a[0].password[0] == '\0', "two-win A empty password");

	/* Window B opens, sets a password for the account, and saves it. */
	error = ml_accounts_load(dir, win_b, 2U, &count_b);
	test_check(error == 0 && count_b == 1U, "two-win B load");
	(void)snprintf(win_b[0].password, sizeof(win_b[0].password), "window-b-secret");
	test_check(ml_accounts_save(dir, win_b, count_b) == 0, "two-win B save");
	test_check(fake_has("mail shared@example.test", "window-b-secret"), "two-win B stored password");

	/* Window A trusts a certificate pin and adds a second account, then saves all accounts. */
	fingerprint = "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789";
	(void)snprintf(win_a[0].imap.pin, sizeof(win_a[0].imap.pin), "%s", fingerprint);
	make_account(&win_a[1], "Extra", "extra@example.test", "window-a-secret");
	fake_erase_calls = 0;
	test_check(ml_accounts_save(dir, win_a, 2U) == 0, "two-win A save");
	test_check(fake_erase_calls == 0U, "two-win A save did not erase empty account");

	/* Next startup must still have Window B's password as well as Window A's pin and new account. */
	error = ml_accounts_load(dir, reloaded, 2U, &count_r);
	test_check(error == 0 && count_r == 2U, "two-win reload");
	test_check(strcmp(reloaded[0].imap.pin, fingerprint) == 0, "two-win pin kept");
	test_check(strcmp(reloaded[0].password, "window-b-secret") == 0, "two-win B password survived A save");
	test_check(strcmp(reloaded[1].password, "window-a-secret") == 0, "two-win A new account password kept");

	/* Case B: legacy plain-text file (ENOTSUP). */
	fake_reset();
	fake_load_script.sticky_error = ENOTSUP;
	fake_save_script.sticky_error = ENOTSUP;
	fake_erase_script.sticky_error = ENOTSUP;
	test_check(write_conf_only(dir, initial, 1U) == 0, "two-win legacy write conf");

	error = ml_accounts_load(dir, win_a, 2U, &count_a);
	test_check(error == 0 && count_a == 1U && win_a[0].password[0] == '\0', "two-win legacy A load");

	error = ml_accounts_load(dir, win_b, 2U, &count_b);
	test_check(error == 0 && count_b == 1U, "two-win legacy B load");
	(void)snprintf(win_b[0].password, sizeof(win_b[0].password), "legacy-b-secret");
	test_check(ml_accounts_save(dir, win_b, count_b) == 0, "two-win legacy B save");

	(void)snprintf(win_a[0].imap.pin, sizeof(win_a[0].imap.pin), "%s", fingerprint);
	test_check(ml_accounts_save(dir, win_a, 1U) == 0, "two-win legacy A save");

	error = ml_accounts_load(dir, reloaded, 2U, &count_r);
	test_check(error == 0 && count_r == 1U, "two-win legacy reload");
	test_check(strcmp(reloaded[0].password, "legacy-b-secret") == 0, "two-win legacy B password survived A save");

	explicit_bzero(initial, sizeof(initial));
	explicit_bzero(win_a, sizeof(win_a));
	explicit_bzero(win_b, sizeof(win_b));
	explicit_bzero(reloaded, sizeof(reloaded));
}

/* Writes the folder's settings with one account, the .new file with its plain-text line, and the legacy file too when asked. */
static void
removal_files(
	const char *folder,
	const char *legacy_line,
	int legacy)
{
	struct ml_account_config account;
	char path[ML_PATH_MAX + 32U];

	make_account(&account, "One", "one@example.test", NULL);
	test_check(write_conf_only(folder, &account, 1U) == 0, "removal write conf");
	(void)snprintf(path, sizeof(path), "%s/mailer-accounts.new", folder);
	test_check(write_raw_file(path, legacy_line, strlen(legacy_line), 0600) == 0, "removal write .new");
	if (legacy) {
		(void)snprintf(path, sizeof(path), "%s/mailer-accounts", folder);
		test_check(write_raw_file(path, legacy_line, strlen(legacy_line), 0600) == 0, "removal write legacy");
	}
}

/*
 * The last line's move stopped after the first, second and third unlink or
 * fsync of the removal: the next load leaves neither plain-text file and
 * reads the password.  Not stopped, the removal syncs the folder once.
 */
static void
scenario_removal_stopped(
	const char *dir)
{
	const char *line = "one@example.test\tsample-stop\n";
	struct ml_account_config loaded[1];
	char folder[ML_PATH_MAX];
	char legacy[ML_PATH_MAX + 32U];
	char fresh[ML_PATH_MAX + 32U];
	char password[ML_TEXT_MAX];
	size_t count;
	pid_t pid;
	int status;
	int stop;
	int error;

	for (stop = 0; stop <= 3; stop++) {
		(void)snprintf(folder, sizeof(folder), "%s/stop-%d", dir, stop);
		(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", folder);
		(void)snprintf(fresh, sizeof(fresh), "%s/mailer-accounts.new", folder);
		test_check(mkdir(folder, 0700) == 0, "removal mkdir");
		fake_reset();
		removal_files(folder, line, 1);
		removal_calls = 0;

		/* Not stopped: one fsync, of the folder. */
		if (stop == 0) {
			removal_syncs = 0;
			error = ml_secret_load(folder, "one@example.test", password, sizeof(password));
			test_check(error == 0, "removal whole load");
			test_check(removal_syncs == 1U, "removal syncs the folder once");
			test_check(!path_exists(legacy) && !path_exists(fresh), "removal whole leaves no file");
			continue;
		}

		/* The child is stopped part way; the daemon kept what it saved. */
		pid = fork();
		test_check(pid >= 0, "removal fork");
		if (pid == 0) {
			removal_stop_after = stop;
			(void)ml_secret_load(folder, "one@example.test", password, sizeof(password));
			_exit(124);
		}

		status = 0;
		test_check(waitpid(pid, &status, 0) == pid, "removal waitpid");
		test_check(WIFEXITED(status) && WEXITSTATUS(status) == 77, "removal child stopped part way");
		fake_put("mail one@example.test", "sample-stop", 11U);
		count = 0U;
		error = ml_accounts_load(folder, loaded, 1U, &count);
		test_check(error == 0 && count == 1U, "removal reload");
		test_check(strcmp(loaded[0].password, "sample-stop") == 0, "removal reload password");
		test_check(!path_exists(legacy), "removal reload leaves no legacy file");
		test_check(!path_exists(fresh), "removal reload leaves no .new file");
	}

	explicit_bzero(loaded, sizeof(loaded));
	explicit_bzero(password, sizeof(password));
}

/* A .new file alone goes at a load; beside the legacy file, both stay while the daemon cannot be read. */
static void
scenario_tidy(
	const char *dir)
{
	const char *line = "one@example.test\tsample-tidy\n";
	struct ml_account_config loaded[1];
	char folder[ML_PATH_MAX];
	char legacy[ML_PATH_MAX + 32U];
	char fresh[ML_PATH_MAX + 32U];
	size_t count;
	int error;

	(void)snprintf(folder, sizeof(folder), "%s/alone", dir);
	(void)snprintf(fresh, sizeof(fresh), "%s/mailer-accounts.new", folder);
	test_check(mkdir(folder, 0700) == 0, "tidy mkdir alone");
	fake_reset();
	removal_files(folder, line, 0);
	count = 0U;
	error = ml_accounts_load(folder, loaded, 1U, &count);
	test_check(error == 0 && count == 1U, "tidy alone load");
	test_check(!path_exists(fresh), "tidy removes a .new alone");

	(void)snprintf(folder, sizeof(folder), "%s/both", dir);
	(void)snprintf(legacy, sizeof(legacy), "%s/mailer-accounts", folder);
	(void)snprintf(fresh, sizeof(fresh), "%s/mailer-accounts.new", folder);
	test_check(mkdir(folder, 0700) == 0, "tidy mkdir both");
	fake_reset();
	removal_files(folder, line, 1);
	fake_load_script.sticky_error = EIO;
	count = 0U;
	error = ml_accounts_load(folder, loaded, 1U, &count);
	test_check(error == EIO && count == 1U, "tidy both load");
	test_check(path_exists(legacy) && path_exists(fresh), "tidy keeps both files");
	explicit_bzero(loaded, sizeof(loaded));
}

/* Dispatches one scripted-fake scenario by name. */
int
main(
	int argc,
	char **argv)
{
	const char *dir;
	const char *name;

	/* Expects working directory and scenario name. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s DIR SCENARIO\n", argv[0]);
		return 2;
	}

	dir = argv[1];
	name = argv[2];
	if (strcmp(name, "migrate-1") == 0)
		scenario_migrate_1(dir);
	else if (strcmp(name, "migrate-3") == 0)
		scenario_migrate_3(dir);
	else if (strcmp(name, "migrate-save-fail") == 0)
		scenario_migrate_save_fail(dir);
	else if (strcmp(name, "enotsup") == 0)
		scenario_enotsup(dir);
	else if (strcmp(name, "no-plaintext-on-error") == 0)
		scenario_no_plaintext_on_error(dir);
	else if (strcmp(name, "validate-loaded") == 0)
		scenario_validate_loaded(dir);
	else if (strcmp(name, "unread-rename-save") == 0)
		scenario_unread_rename_save(dir);
	else if (strcmp(name, "legacy-mode0-rename-save") == 0)
		scenario_legacy_mode0_rename_save(dir);
	else if (strcmp(name, "legacy-midread-eio") == 0)
		scenario_legacy_midread_eio(dir);
	else if (strcmp(name, "unread-trust-pin") == 0)
		scenario_unread_trust_pin(dir);
	else if (strcmp(name, "short-circuit-16") == 0)
		scenario_short_circuit_16(dir);
	else if (strcmp(name, "unread-remove-one") == 0)
		scenario_unread_remove_one(dir);
	else if (strcmp(name, "forget") == 0)
		scenario_forget(dir);
	else if (strcmp(name, "forget-legacy-unwritable") == 0)
		scenario_forget_legacy_unwritable(dir);
	else if (strcmp(name, "save-legacy-unwritable") == 0)
		scenario_save_legacy_unwritable(dir);
	else if (strcmp(name, "address-255") == 0)
		scenario_address_255(dir);
	else if (strcmp(name, "interrupted-move") == 0)
		scenario_interrupted_move(dir);
	else if (strcmp(name, "retry-unwritable-legacy") == 0)
		scenario_retry_unwritable_legacy(dir);
	else if (strcmp(name, "save-continue-on-error") == 0)
		scenario_save_continue_on_error(dir);
	else if (strcmp(name, "two-windows-empty-save") == 0)
		scenario_two_windows_empty_save(dir);
	else if (strcmp(name, "removal-stopped") == 0)
		scenario_removal_stopped(dir);
	else if (strcmp(name, "tidy") == 0)
		scenario_tidy(dir);
	else {
		fprintf(stderr, "unknown scenario: %s\n", name);
		return 2;
	}

	/* Reports scenario result. */
	if (test_failures != 0) {
		printf("%s: FAIL (%d)\n", name, test_failures);
		return 1;
	}

	printf("%s: PASS\n", name);
	return 0;
}

#elif defined(TEST_MODE_DAEMON)

static void sleep_ms(unsigned ms);
static void fake_daemon_reload(pid_t pid, const char *control_path, const char *content);

/* Sleeps for ms milliseconds. */
static void
sleep_ms(
	unsigned ms)
{
	struct timespec delay;

	/* Uses nanosleep so signals are respected cleanly. */
	delay.tv_sec = (time_t)(ms / 1000U);
	delay.tv_nsec = (long)(ms % 1000U) * 1000000L;
	(void)nanosleep(&delay, NULL);
}

/* Rewrites accountd-fake's control file and signals SIGHUP. */
static void
fake_daemon_reload(
	pid_t pid,
	const char *control_path,
	const char *content)
{
	/* Updates the file before signalling the daemon. */
	test_check(write_raw_file(control_path, content, strlen(content), 0600) == 0, "daemon write control");
	test_check(kill(pid, SIGHUP) == 0, "daemon send SIGHUP");
	sleep_ms(100U);
}

/* End-to-end test against tests/accountd-fake over a local Unix socket. */
int
main(
	int argc,
	char **argv)
{
	struct ml_account_config accounts[2];
	struct ml_account_config loaded[2];
	char socket_path[128];
	char control_path[ML_PATH_MAX];
	char legacy_path[ML_PATH_MAX];
	char long_addr[ML_TEXT_MAX];
	char legacy_data[ML_TEXT_MAX * 4U];
	char check_pw[ML_TEXT_MAX];
	const char *dir;
	const char *fake_bin;
	size_t count;
	pid_t pid;
	int tries;
	int status;
	int error;

	/* Expects working directory and path to accountd-fake binary. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s DIR ACCOUNTD-FAKE\n", argv[0]);
		return 2;
	}

	dir = argv[1];
	fake_bin = argv[2];
	(void)snprintf(socket_path, sizeof(socket_path), "%s/s", dir);
	(void)snprintf(control_path, sizeof(control_path), "%s/f.conf", dir);
	(void)snprintf(legacy_path, sizeof(legacy_path), "%s/mailer-accounts", dir);

	/* Ensure the socket path fits KL_ACCOUNTD_SOCKET's 100-byte limit. */
	test_check(strlen(socket_path) <= 100U, "socket path <= 100 bytes");
	test_check(write_raw_file(control_path, "", 0, 0600) == 0, "daemon initial control");

	/* Starts accountd-fake in a child process. */
	pid = fork();
	if (pid < 0) {
		fprintf(stderr, "FAIL: fork accountd-fake\n");
		return 1;
	}

	if (pid == 0) {
		(void)execl(fake_bin, fake_bin, "-s", socket_path, "-f", control_path, (char *)NULL);
		_exit(127);
	}

	/* Waits until the socket appears. */
	for (tries = 0; tries < 100; tries++) {
		if (path_exists(socket_path))
			break;
		sleep_ms(50U);
	}

	test_check(path_exists(socket_path), "accountd-fake socket appeared");
	test_check(setenv("KL_ACCOUNTD_SOCKET", socket_path, 1) == 0, "set KL_ACCOUNTD_SOCKET");

	/* Prepares two legacy accounts (including a 255-byte address). */
	memset(long_addr, 'z', 243);
	memcpy(long_addr + 243, "@example.net", 13);
	make_account(&accounts[0], "One", "one@example.test", "");
	make_account(&accounts[1], "Long", long_addr, "");
	test_check(write_conf_only(dir, accounts, 2U) == 0, "daemon write mailer.conf");
	(void)snprintf(legacy_data, sizeof(legacy_data), "one@example.test\te2e-pw-one\n%s\te2e-pw-two\n", long_addr);
	test_check(write_raw_file(legacy_path, legacy_data, strlen(legacy_data), 0600) == 0, "daemon write legacy");

	/* First load migrates both passwords to accountd-fake and deletes mailer-accounts. */
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == 0 && count == 2U, "daemon migrate load");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "e2e-pw-one") == 0, "daemon acct 0 migrated");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "e2e-pw-two") == 0, "daemon acct 1 migrated");
	test_check(!path_exists(legacy_path), "daemon legacy file deleted");

	/* Second load reads directly from accountd-fake. */
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == 0 && count == 2U, "daemon second load");
	test_check(strcmp(loaded[0].password, "e2e-pw-one") == 0 && strcmp(loaded[1].password, "e2e-pw-two") == 0, "daemon second load values");

	/* Inject EIO from accountd-fake: unread flags set, rename+save preserves secrets, no plaintext written. */
	fake_daemon_reload(pid, control_path, "secret-errno 4\n");
	error = ml_accounts_load(dir, loaded, 2U, &count);
	test_check(error == EIO && count == 2U, "daemon EIO load");
	test_check(loaded[0].password_unread == 1 && loaded[0].password[0] == '\0', "daemon EIO acct 0 unread");
	test_check(loaded[1].password_unread == 1 && loaded[1].password[0] == '\0', "daemon EIO acct 1 unread");
	(void)snprintf(loaded[0].name, sizeof(loaded[0].name), "One Renamed");
	test_check(ml_accounts_save(dir, loaded, count) == 0, "daemon rename save while EIO");
	test_check(ml_secret_save(dir, "other@example.test", "must-not-write") == EIO, "daemon EIO save refused");
	test_check(!path_exists(legacy_path), "daemon EIO wrote no legacy file");

	/* Clear EIO: ml_accounts_passwords recovers both secrets intact. */
	fake_daemon_reload(pid, control_path, "");
	error = ml_accounts_passwords(dir, loaded, count);
	test_check(error == 0, "daemon passwords retry ok");
	test_check(loaded[0].password_unread == 0 && strcmp(loaded[0].password, "e2e-pw-one") == 0, "daemon acct 0 recovered");
	test_check(loaded[1].password_unread == 0 && strcmp(loaded[1].password, "e2e-pw-two") == 0, "daemon acct 1 recovered");

	/* Forget account 0; account 1 remains. */
	test_check(ml_secret_save(dir, "one@example.test", "") == 0, "daemon forget acct 0");
	test_check(ml_secret_load(dir, "one@example.test", check_pw, sizeof(check_pw)) == ENOENT, "daemon acct 0 gone");
	test_check(ml_secret_load(dir, long_addr, check_pw, sizeof(check_pw)) == 0 &&
		   strcmp(check_pw, "e2e-pw-two") == 0, "daemon acct 1 remains");

	/* Stops accountd-fake cleanly. */
	(void)kill(pid, SIGTERM);
	(void)waitpid(pid, &status, 0);
	explicit_bzero(accounts, sizeof(accounts));
	explicit_bzero(loaded, sizeof(loaded));
	explicit_bzero(legacy_data, sizeof(legacy_data));
	explicit_bzero(check_pw, sizeof(check_pw));

	if (test_failures != 0) {
		printf("daemon-e2e: FAIL (%d)\n", test_failures);
		return 1;
	}

	printf("daemon-e2e: PASS\n");
	return 0;
}

#elif defined(TEST_MODE_SYNC)

#include <keiland/keiland_thread.h>

/* Lock protecting the stub connection counters across threads. */
static struct kl_mutex stub_lock;
static unsigned stub_imap_open_calls;
static unsigned stub_smtp_send_calls;
static int stub_allow_connect;
static unsigned stub_locked_connected;
static unsigned stub_locked_bad_open;
static unsigned stub_smtp_delay_ms;

static int take_next_result(struct ml_sync *sync, struct ml_result *out);

/* Stub IMAP open that records forbidden attempts or accepts expected test credentials. */
int
ml_imap_open(
	struct ml_imap *imap,
	const struct ml_account_config *account)
{
	int allow;
	int is_locked;
	int right_pw;

	UNUSED_PARAMETER(imap);

	kl_mutex_lock(&stub_lock);

	stub_imap_open_calls++;
	allow = stub_allow_connect;
	is_locked = 0;
	if (strcmp(account->address, "locked@example.test") == 0)
		is_locked = 1;
	right_pw = 0;
	if (strcmp(account->password, "recovered-pw") == 0)
		right_pw = 1;
	if (allow && is_locked) {
		if (right_pw)
			stub_locked_connected++;
		else
			stub_locked_bad_open++;
	}

	kl_mutex_unlock(&stub_lock);

	if (!allow)
		return ECONNREFUSED;
	if (is_locked && !right_pw)
		return EACCES;
	return 0;
}

/* Stub IMAP functions required by sync.c. */
int
ml_imap_folders(
	struct ml_imap *imap,
	char names[ML_FOLDERS][ML_MAILBOX_MAX])
{
	int allow;

	UNUSED_PARAMETER(imap);
	kl_mutex_lock(&stub_lock);
	allow = stub_allow_connect;
	kl_mutex_unlock(&stub_lock);
	if (!allow)
		return EIO;
	memset(names, 0, sizeof(char) * ML_FOLDERS * ML_MAILBOX_MAX);
	(void)snprintf(names[ML_INBOX], ML_MAILBOX_MAX, "INBOX");
	(void)snprintf(names[ML_SENT], ML_MAILBOX_MAX, "Sent");
	return 0;
}

int
ml_imap_select(
	struct ml_imap *imap,
	const char *mailbox,
	uint32_t *exists)
{
	int allow;

	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(mailbox);
	kl_mutex_lock(&stub_lock);
	allow = stub_allow_connect;
	kl_mutex_unlock(&stub_lock);
	if (!allow)
		return EIO;
	*exists = 0;
	return 0;
}

int
ml_imap_fetch(
	struct ml_imap *imap,
	uint32_t first_uid,
	unsigned most,
	ml_imap_fetched_fn fetched,
	void *data)
{
	int allow;

	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(first_uid);
	UNUSED_PARAMETER(most);
	UNUSED_PARAMETER(fetched);
	UNUSED_PARAMETER(data);
	kl_mutex_lock(&stub_lock);
	allow = stub_allow_connect;
	kl_mutex_unlock(&stub_lock);
	if (!allow)
		return EIO;
	return 0;
}

int
ml_imap_flag(
	struct ml_imap *imap,
	uint32_t uid,
	const char *flag,
	int add)
{
	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(uid);
	UNUSED_PARAMETER(flag);
	UNUSED_PARAMETER(add);
	return EIO;
}

int
ml_imap_move(
	struct ml_imap *imap,
	uint32_t uid,
	const char *mailbox)
{
	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(uid);
	UNUSED_PARAMETER(mailbox);
	return EIO;
}

int
ml_imap_delete(
	struct ml_imap *imap,
	uint32_t uid)
{
	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(uid);
	return EIO;
}

int
ml_imap_append(
	struct ml_imap *imap,
	const char *mailbox,
	const char *raw,
	size_t length)
{
	int allow;

	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(mailbox);
	UNUSED_PARAMETER(raw);
	UNUSED_PARAMETER(length);
	kl_mutex_lock(&stub_lock);
	allow = stub_allow_connect;
	kl_mutex_unlock(&stub_lock);
	if (!allow)
		return EIO;
	return 0;
}

int
ml_imap_fetch_large(
	struct ml_imap *imap,
	uint32_t uid,
	struct ml_parsed *parsed)
{
	UNUSED_PARAMETER(imap);
	UNUSED_PARAMETER(uid);
	UNUSED_PARAMETER(parsed);
	return EIO;
}

int
ml_imap_idle_start(
	struct ml_imap *imap)
{
	int allow;

	UNUSED_PARAMETER(imap);
	kl_mutex_lock(&stub_lock);
	allow = stub_allow_connect;
	kl_mutex_unlock(&stub_lock);
	if (!allow)
		return EIO;
	return 0;
}

int
ml_imap_idle_take(
	struct ml_imap *imap,
	int *arrived)
{
	UNUSED_PARAMETER(imap);
	*arrived = 0;
	return EIO;
}

int
ml_imap_idle_stop(
	struct ml_imap *imap)
{
	UNUSED_PARAMETER(imap);
	return 0;
}

void
ml_imap_close(
	struct ml_imap *imap)
{
	UNUSED_PARAMETER(imap);
}

/* Stub SMTP send that records attempts and optionally succeeds with a short delay. */
int
ml_smtp_send(
	const struct ml_account_config *account,
	const char *const *receivers,
	size_t count,
	const char *raw,
	size_t length,
	char *error,
	size_t size)
{
	unsigned delay_ms;
	int allow;

	UNUSED_PARAMETER(account);
	UNUSED_PARAMETER(receivers);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(raw);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(size);

	kl_mutex_lock(&stub_lock);

	stub_smtp_send_calls++;
	allow = stub_allow_connect;
	delay_ms = stub_smtp_delay_ms;

	kl_mutex_unlock(&stub_lock);

	if (delay_ms != 0U)
		kl_thread_sleep(delay_ms);
	if (!allow)
		return ECONNREFUSED;
	return 0;
}

int
ml_conn_ready(
	const struct ml_conn *conn)
{
	UNUSED_PARAMETER(conn);
	return 0;
}

int
ml_mime_parse(
	const char *raw,
	size_t length,
	struct ml_parsed *parsed)
{
	UNUSED_PARAMETER(raw);
	UNUSED_PARAMETER(length);
	memset(parsed, 0, sizeof(*parsed));
	return EIO;
}

void
ml_mime_release(
	struct ml_parsed *parsed)
{
	UNUSED_PARAMETER(parsed);
}

int
ml_mime_address_list(
	const char *list,
	char (*addresses)[ML_TEXT_MAX],
	size_t capacity,
	size_t *count)
{
	UNUSED_PARAMETER(list);
	if (capacity == 0U)
		return EINVAL;
	(void)snprintf(addresses[0], sizeof(addresses[0]), "to@example.test");
	*count = 1U;
	return 0;
}

const char *
ml_tls_fingerprint(void)
{
	return "";
}

/* Waits for one result from sync, returning 1 when taken. */
static int
take_next_result(
	struct ml_sync *sync,
	struct ml_result *out)
{
	int waited;
	int taken;

	for (waited = 0; waited < 5000; waited += 20) {
		taken = ml_sync_take(sync, out);
		if (taken)
			return 1;
		kl_thread_sleep(20U);
	}

	return 0;
}

/* Verifies sync never connects or logs in when password_unread is set. */
int
main(void)
{
	struct ml_account_config accounts[2];
	struct ml_account_config account;
	struct ml_result result;
	struct ml_sync *sync;
	struct ml_job job;
	unsigned imap_calls;
	unsigned smtp_calls;
	unsigned locked_connected;
	unsigned locked_bad_open;
	int got_sent;
	int got_refreshed;
	int step;
	int taken;
	int error;

	/* Initializes the stub counter lock. */
	error = kl_mutex_init(&stub_lock);
	test_check(error == 0, "sync mutex init");

	/* Configures one account whose saved password could not be read. */
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.name, sizeof(account.name), "Locked");
	(void)snprintf(account.address, sizeof(account.address), "locked@example.test");
	(void)snprintf(account.user, sizeof(account.user), "locked@example.test");
	account.password[0] = '\0';
	account.password_unread = 1;
	(void)snprintf(account.imap.host, sizeof(account.imap.host), "imap.example.test");
	account.imap.port = 993U;
	account.imap.secure = 1;
	(void)snprintf(account.smtp.host, sizeof(account.smtp.host), "smtp.example.test");
	account.smtp.port = 465U;
	account.smtp.secure = 1;

	/* Startup refresh fails immediately without connecting and posts no REFRESHED. */
	error = ml_sync_start(&account, 1U, NULL, NULL, &sync);
	test_check(error == 0 && sync != NULL, "sync start");
	taken = take_next_result(sync, &result);
	test_check(taken == 1, "sync initial result arrived");
	test_check(result.kind == ML_RESULT_FAILED && result.account == 0, "sync initial result is FAILED");
	test_check(strcmp(result.text, "The saved passwords could not be read. Mail will try again.") == 0,
		   "sync initial text exact");
	ml_sync_release(&result);

	/* Explicit REFRESH refuses without connecting. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_REFRESH;
	job.account = 0;
	test_check(ml_sync_queue(sync, &job) == 0, "sync queue refresh");
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED, "sync refresh failed");
	test_check(strcmp(result.text, "The saved passwords could not be read. Mail will try again.") == 0,
		   "sync refresh text exact");
	ml_sync_release(&result);

	/* SEND refuses without calling SMTP or IMAP. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SEND;
	job.account = 0;
	(void)snprintf(job.receivers, sizeof(job.receivers), "to@example.test");
	job.raw = malloc(8U);
	if (job.raw != NULL) {
		memcpy(job.raw, "Subject", 7U);
		job.length = 7U;
	}

	test_check(ml_sync_queue(sync, &job) == 0, "sync queue send");
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED, "sync send failed");
	test_check(strcmp(result.text, "The saved passwords could not be read. Mail will try again.") == 0,
		   "sync send text exact");
	ml_sync_release(&result);

	/* SEEN refuses without calling IMAP. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SEEN;
	job.account = 0;
	job.folder = ML_INBOX;
	job.uid = 1U;
	test_check(ml_sync_queue(sync, &job) == 0, "sync queue seen");
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED, "sync seen failed");
	test_check(strcmp(result.text, "The saved passwords could not be read. Mail will try again.") == 0,
		   "sync seen text exact");
	ml_sync_release(&result);

	/* Stops the thread and checks no connection was ever attempted. */
	ml_sync_stop(sync);
	kl_mutex_lock(&stub_lock);

	imap_calls = stub_imap_open_calls;
	smtp_calls = stub_smtp_send_calls;
	stub_imap_open_calls = 0;
	stub_smtp_send_calls = 0;

	kl_mutex_unlock(&stub_lock);

	test_check(imap_calls == 0U, "sync never called ml_imap_open");
	test_check(smtp_calls == 0U, "sync never called ml_smtp_send");

	/* Configures an account with ENOENT (no saved password, password_unread == 0). */
	memset(&account, 0, sizeof(account));
	(void)snprintf(account.name, sizeof(account.name), "Missing");
	(void)snprintf(account.address, sizeof(account.address), "missing@example.test");
	(void)snprintf(account.user, sizeof(account.user), "missing@example.test");
	account.password[0] = '\0';
	account.password_unread = 0;
	(void)snprintf(account.imap.host, sizeof(account.imap.host), "imap.example.test");
	account.imap.port = 993U;
	account.imap.secure = 1;
	(void)snprintf(account.smtp.host, sizeof(account.smtp.host), "smtp.example.test");
	account.smtp.port = 465U;
	account.smtp.secure = 1;

	/* Startup refresh refuses without connecting and directs the user to Edit Account. */
	error = ml_sync_start(&account, 1U, NULL, NULL, &sync);
	test_check(error == 0 && sync != NULL, "sync missing start");
	taken = take_next_result(sync, &result);
	test_check(taken == 1, "sync missing initial result arrived");
	test_check(result.kind == ML_RESULT_FAILED && result.account == 0, "sync missing initial is FAILED");
	test_check(strcmp(result.text, "The account has no saved password. Enter it in Edit Account.") == 0,
		   "sync missing initial text exact");
	ml_sync_release(&result);

	/* Explicit REFRESH refuses without connecting. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_REFRESH;
	job.account = 0;
	test_check(ml_sync_queue(sync, &job) == 0, "sync missing queue refresh");
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED, "sync missing refresh failed");
	test_check(strcmp(result.text, "The account has no saved password. Enter it in Edit Account.") == 0,
		   "sync missing refresh text exact");
	ml_sync_release(&result);

	/* SEND refuses without calling SMTP or IMAP. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SEND;
	job.account = 0;
	(void)snprintf(job.receivers, sizeof(job.receivers), "to@example.test");
	job.raw = malloc(8U);
	if (job.raw != NULL) {
		memcpy(job.raw, "Subject", 7U);
		job.length = 7U;
	}

	test_check(ml_sync_queue(sync, &job) == 0, "sync missing queue send");
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED, "sync missing send failed");
	test_check(strcmp(result.text, "The account has no saved password. Enter it in Edit Account.") == 0,
		   "sync missing send text exact");
	ml_sync_release(&result);

	/* SEEN refuses without calling IMAP. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SEEN;
	job.account = 0;
	job.folder = ML_INBOX;
	job.uid = 1U;
	test_check(ml_sync_queue(sync, &job) == 0, "sync missing queue seen");
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED, "sync missing seen failed");
	test_check(strcmp(result.text, "The account has no saved password. Enter it in Edit Account.") == 0,
		   "sync missing seen text exact");
	ml_sync_release(&result);

	ml_sync_stop(sync);
	kl_mutex_lock(&stub_lock);

	imap_calls = stub_imap_open_calls;
	smtp_calls = stub_smtp_send_calls;
	stub_imap_open_calls = 0;
	stub_smtp_send_calls = 0;
	stub_allow_connect = 1;
	stub_locked_connected = 0;
	stub_locked_bad_open = 0;
	stub_smtp_delay_ms = 40U;

	kl_mutex_unlock(&stub_lock);

	test_check(imap_calls == 0U, "sync missing never called ml_imap_open");
	test_check(smtp_calls == 0U, "sync missing never called ml_smtp_send");

	/*
	 * Two accounts: account 0 is ready to send, account 1 starts with
	 * password_unread.  Delivering ML_JOB_PASSWORD for account 1 alongside
	 * a queued ML_JOB_SEND for account 0 must connect account 1 without
	 * losing ML_RESULT_SENT.
	 */
	memset(accounts, 0, sizeof(accounts));
	(void)snprintf(accounts[0].name, sizeof(accounts[0].name), "Ok");
	(void)snprintf(accounts[0].address, sizeof(accounts[0].address), "ok@example.test");
	(void)snprintf(accounts[0].user, sizeof(accounts[0].user), "ok@example.test");
	(void)snprintf(accounts[0].password, sizeof(accounts[0].password), "ok-pw");
	(void)snprintf(accounts[0].imap.host, sizeof(accounts[0].imap.host), "imap.example.test");
	accounts[0].imap.port = 993U;
	accounts[0].imap.secure = 1;
	(void)snprintf(accounts[0].smtp.host, sizeof(accounts[0].smtp.host), "smtp.example.test");
	accounts[0].smtp.port = 465U;
	accounts[0].smtp.secure = 1;

	(void)snprintf(accounts[1].name, sizeof(accounts[1].name), "Locked");
	(void)snprintf(accounts[1].address, sizeof(accounts[1].address), "locked@example.test");
	(void)snprintf(accounts[1].user, sizeof(accounts[1].user), "locked@example.test");
	accounts[1].password[0] = '\0';
	accounts[1].password_unread = 1;
	(void)snprintf(accounts[1].imap.host, sizeof(accounts[1].imap.host), "imap.example.test");
	accounts[1].imap.port = 993U;
	accounts[1].imap.secure = 1;
	(void)snprintf(accounts[1].smtp.host, sizeof(accounts[1].smtp.host), "smtp.example.test");
	accounts[1].smtp.port = 465U;
	accounts[1].smtp.secure = 1;

	error = ml_sync_start(accounts, 2U, NULL, NULL, &sync);
	test_check(error == 0 && sync != NULL, "sync job-password start");

	/* Startup produces REFRESHED for account 0 and FAILED for unread account 1. */
	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_REFRESHED && result.account == 0,
		   "sync job-password acct 0 startup refreshed");
	ml_sync_release(&result);

	taken = take_next_result(sync, &result);
	test_check(taken == 1 && result.kind == ML_RESULT_FAILED && result.account == 1,
		   "sync job-password acct 1 startup failed");
	ml_sync_release(&result);

	/* Queues a send on account 0 and a password recovery job for account 1 back-to-back. */
	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_SEND;
	job.account = 0;
	(void)snprintf(job.receivers, sizeof(job.receivers), "to@example.test");
	job.raw = malloc(8U);
	if (job.raw != NULL) {
		memcpy(job.raw, "Subject", 7U);
		job.length = 7U;
	}

	test_check(ml_sync_queue(sync, &job) == 0, "sync job-password queue send");

	memset(&job, 0, sizeof(job));
	job.kind = ML_JOB_PASSWORD;
	job.account = 1;
	job.config = accounts[1];
	job.config.password_unread = 0;
	(void)snprintf(job.config.password, sizeof(job.config.password), "recovered-pw");
	test_check(ml_sync_queue(sync, &job) == 0, "sync job-password queue password");
	explicit_bzero(&job, sizeof(job));

	/* Both ML_RESULT_SENT (account 0) and ML_RESULT_REFRESHED (account 1) must arrive. */
	got_sent = 0;
	got_refreshed = 0;
	for (step = 0; step < 4 && (!got_sent || !got_refreshed); step++) {
		taken = take_next_result(sync, &result);
		if (!taken)
			break;
		if (result.kind == ML_RESULT_SENT && result.account == 0)
			got_sent = 1;
		if (result.kind == ML_RESULT_REFRESHED && result.account == 1)
			got_refreshed = 1;
		ml_sync_release(&result);
	}

	test_check(got_sent == 1, "sync job-password kept queued send and delivered ML_RESULT_SENT");
	test_check(got_refreshed == 1, "sync job-password connected and refreshed recovered account");

	ml_sync_stop(sync);
	kl_mutex_lock(&stub_lock);

	locked_connected = stub_locked_connected;
	locked_bad_open = stub_locked_bad_open;
	smtp_calls = stub_smtp_send_calls;

	kl_mutex_unlock(&stub_lock);
	kl_mutex_destroy(&stub_lock);

	test_check(locked_connected >= 1U, "sync job-password opened recovered account with new password");
	test_check(locked_bad_open == 0U, "sync job-password never opened locked account with bad password");
	test_check(smtp_calls == 1U, "sync job-password sent message once");
	explicit_bzero(accounts, sizeof(accounts));

	if (test_failures != 0) {
		printf("sync-unread-guard: FAIL (%d)\n", test_failures);
		return 1;
	}

	printf("sync-unread-guard: PASS\n");
	return 0;
}

#elif defined(TEST_MODE_MAIN)

/* Stub clock and sync/UI call recorders used to drive main.c directly. */
#define MOCK_JOBS_MAX		32U
#define MOCK_RESULTS_MAX	32U

/* Stand-in opaque sync handle for main.c tests. */
struct ml_sync {
	int active;
};

/* Stand-in opaque app/window/ui/settings/system handles for main.c tests. */
struct kl_app {
	int dummy;
};

struct kl_window {
	int dummy;
};

struct kl_ui {
	int dummy;
};

struct kl_settings {
	int dummy;
};

struct kl_system {
	int dummy;
};

struct kl_file_chooser {
	int dummy;
};

static uint64_t mock_now_us;
static struct ml_sync mock_sync_handle;
static unsigned mock_sync_start_calls;
static unsigned mock_sync_stop_calls;
static struct ml_job mock_jobs[MOCK_JOBS_MAX];
static size_t mock_job_count;
static struct ml_result mock_results[MOCK_RESULTS_MAX];
static size_t mock_result_count;
static size_t mock_result_cursor;
static struct kl_app mock_app_handle;
static struct kl_window mock_window_handle;
static struct kl_ui mock_ui_handle;
static struct kl_theme mock_theme;
static void (*mock_dispatch_fn)(void);

/* The error ml_sync_queue gives once (0 none). */
static int mock_queue_error;

/* What was launched: how many times, the arguments joined with a space, the window it was from, and the error to give. */
static unsigned mock_launch_calls;
static char mock_launched[256];
static struct kl_window *mock_launch_from;
static int mock_launch_error;

/* The last action given to the view. */
static unsigned mock_view_action;

/* main.c's window state, included below. */
struct ml_window;

static void mock_main_reset(void);
static void mock_push_result(const struct ml_result *result);
static void scenario_main_signed_in_save_fail(const char *dir);
static void scenario_main_edited_save_fail(const char *dir);
static void scenario_main_remove_erase_fail(const char *dir);
static void scenario_main_missing_password_status(const char *dir);
static void scenario_main_unread_auto_retry(const char *dir);
static void scenario_main_refresh_uses_job_password(const char *dir);
static void scenario_main_retry_queue_fail(const char *dir);
static void scenario_main_remove_save_fail(const char *dir);
static void scenario_main_forget_after_save(const char *dir);
static void scenario_main_forget_address_used(const char *dir);
static void scenario_main_settings_save_fail(const char *dir);
static void scenario_main_status_selected(const char *dir);
static void scenario_main_status_first(const char *dir);
static void scenario_main_status_retry(const char *dir);
static void scenario_main_status_words(const char *dir);
static void scenario_main_status_form(const char *dir);
static void scenario_main_status_failed(const char *dir);
static void scenario_main_online_account(void);
static void main_lacking_start(struct ml_window *mailer, const char *dir, int empty, int selected);
static void main_refreshed(struct ml_window *mailer, int account);
static void main_failed(struct ml_window *mailer, int account, int smtp, const char *words);
static int main_status_is(const struct ml_window *mailer, const char *words);
static int main_status_updated(const struct ml_window *mailer);
static void main_lacking_add(const char *address, int unread);
static void main_blocked_edit(struct ml_window *mailer, const char *folder);
static void main_case_begin(struct ml_window *mailer, const char *dir, const char *name, char *folder, size_t size);
static void main_block_settings(const char *folder, int block);
static void main_add_saved(const char *folder, const char *name, const char *address, const char *password);
static unsigned main_erases_of(const char *label);
static int main_notice_is(const struct ml_window *mailer, const char *words);

/*
 * Stub window title: the test shows none.
 */
void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(title);
}

/*
 * Stub language: no desktop tells one, so Mail is in English.
 */
const char *
kl_app_language(
	const struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	return "en";
}

/* Minimal libkeiland stubs needed to link and drive userland/desktop/mailer/main.c. */
int
kl_launch(
	struct kl_app *app,
	const struct kl_launch_options *options)
{
	size_t length;
	size_t index;

	/* Remembers the arguments, joined. */
	UNUSED_PARAMETER(app);
	mock_launch_calls++;
	mock_launch_from = options->from;
	mock_launched[0] = '\0';
	for (index = 0U; options->argv[index] != NULL; index++) {
		length = strlen(mock_launched);
		(void)snprintf(mock_launched + length, sizeof(mock_launched) - length, "%s%s", index == 0U ? "" : " ", options->argv[index]);
	}
	return mock_launch_error;
}

uint64_t
kl_clock_us(void)
{
	return mock_now_us;
}

int
kl_text_open(
	struct kl_text *text,
	const char *primary,
	const char *fallback)
{
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(primary);
	UNUSED_PARAMETER(fallback);
	return 0;
}

void
kl_text_close(
	struct kl_text *text)
{
	UNUSED_PARAMETER(text);
}

const struct kl_theme *
kl_theme_default(void)
{
	return &mock_theme;
}

struct kl_app *
kl_app_open(
	const struct kl_app_options *options)
{
	UNUSED_PARAMETER(options);
	return &mock_app_handle;
}

void
kl_app_close(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);
}

int
kl_app_dispatch(
	struct kl_app *app,
	int timeout_ms)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(timeout_ms);
	if (mock_dispatch_fn != NULL)
		mock_dispatch_fn();
	return 0;
}

int
kl_app_take(
	struct kl_app *app,
	struct kl_app_event *event)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(event);
	return 0;
}

int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(code);
	UNUSED_PARAMETER(data);
	return 0;
}

struct kl_window *
kl_app_window_create(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(options);
	return &mock_window_handle;
}

struct wl_display *
kl_app_display(
	const struct kl_app *app)
{
	UNUSED_PARAMETER(app);
	return NULL;
}

struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	UNUSED_PARAMETER(app);
	return NULL;
}

int
kl_app_notify(
	struct kl_app *app,
	const char *title,
	const char *body)
{
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(title);
	UNUSED_PARAMETER(body);
	return 0;
}

int
kl_window_follow_scale(
	struct kl_window *window)
{
	UNUSED_PARAMETER(window);
	return 0;
}

unsigned
kl_window_scale(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);
	return KL_SCALE_BASE;
}

int
kl_window_set_pacing(
	struct kl_window *window,
	unsigned flags,
	unsigned max_fps)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(flags);
	UNUSED_PARAMETER(max_fps);
	return 0;
}

int
kl_window_accept_drops(
	struct kl_window *window,
	unsigned types)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(types);
	return 0;
}

int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(entries);
	UNUSED_PARAMETER(count);
	return 0;
}

int
kl_window_set_cursor(
	struct kl_window *window,
	unsigned cursor)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(cursor);
	return 0;
}

int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	UNUSED_PARAMETER(window);
	*width = 640U;
	*height = 480U;
	return 0;
}

int
kl_window_see_through(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);
	return 0;
}

int
kl_window_frame_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(now_us);
	return 0;
}

int
kl_window_set_glass(
	struct kl_window *window,
	const struct kl_glass_panel *panels,
	size_t count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(panels);
	UNUSED_PARAMETER(count);
	return 0;
}

int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(pixels);
	UNUSED_PARAMETER(stride);
	UNUSED_PARAMETER(parts);
	UNUSED_PARAMETER(count);
	return 0;
}

struct xdg_toplevel *
kl_window_toplevel(
	const struct kl_window *window)
{
	UNUSED_PARAMETER(window);
	return NULL;
}

void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(actions);
	UNUSED_PARAMETER(preferred);
}

int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(type);
	return ENOENT;
}

void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(action);
}

struct kl_ui *
kl_ui_create(void)
{
	return &mock_ui_handle;
}

void
kl_ui_destroy(
	struct kl_ui *ui)
{
	UNUSED_PARAMETER(ui);
}

void
kl_ui_set_scale(
	struct kl_ui *ui,
	unsigned scale)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(scale);
}

int
kl_ui_pointer_motion(
	struct kl_ui *ui,
	double x,
	double y)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	return 0;
}

int
kl_ui_pointer_leave(
	struct kl_ui *ui)
{
	UNUSED_PARAMETER(ui);
	return 0;
}

int
kl_ui_pointer_button(
	struct kl_ui *ui,
	int pressed,
	uint64_t now_us)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(pressed);
	UNUSED_PARAMETER(now_us);
	return 0;
}

int
kl_ui_axis(
	struct kl_ui *ui,
	const struct kl_window_event *event)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(event);
	return 0;
}

int
kl_ui_touch_down(
	struct kl_ui *ui,
	int32_t id,
	uint64_t time_us,
	uint64_t now_us,
	double x,
	double y)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(time_us);
	UNUSED_PARAMETER(now_us);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	return 0;
}

int
kl_ui_touch_motion(
	struct kl_ui *ui,
	int32_t id,
	uint64_t time_us,
	uint64_t now_us,
	double x,
	double y)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(time_us);
	UNUSED_PARAMETER(now_us);
	UNUSED_PARAMETER(x);
	UNUSED_PARAMETER(y);
	return 0;
}

int
kl_ui_touch_up(
	struct kl_ui *ui,
	int32_t id,
	uint64_t time_us,
	uint64_t now_us)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(time_us);
	UNUSED_PARAMETER(now_us);
	return 0;
}

int
kl_ui_touch_cancel(
	struct kl_ui *ui,
	uint64_t now_us)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(now_us);
	return 0;
}

int
kl_ui_key(
	struct kl_ui *ui,
	uint32_t key,
	int pressed,
	unsigned modifiers)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(pressed);
	UNUSED_PARAMETER(modifiers);
	return 0;
}

int
kl_ui_text(
	struct kl_ui *ui,
	const struct kl_window_event *event)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(event);
	return 0;
}

int
kl_ui_take_frame(
	struct kl_ui *ui,
	struct kl_rect *parts,
	unsigned capacity,
	unsigned *count)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(parts);
	UNUSED_PARAMETER(capacity);
	*count = 0;
	return KL_FRAME_NONE;
}

void
kl_ui_begin(
	struct kl_ui *ui,
	uint64_t now_us)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(now_us);
}

int
kl_ui_end(
	struct kl_ui *ui,
	uint64_t now_us)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(now_us);
	return 0;
}

int
kl_ui_take(
	struct kl_ui *ui,
	struct kl_event *event)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(event);
	return 0;
}

void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(window);
}

int
kl_canvas_init(
	struct kl_canvas *canvas,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	memset(canvas, 0, sizeof(*canvas));
	canvas->pixels = pixels;
	canvas->stride = stride;
	canvas->width = width;
	canvas->height = height;
	canvas->scale = KL_SCALE_BASE;
	return 0;
}

void
kl_canvas_release(
	struct kl_canvas *canvas)
{
	UNUSED_PARAMETER(canvas);
}

void
kl_canvas_set_scale(
	struct kl_canvas *canvas,
	unsigned scale)
{
	canvas->scale = scale;
}

void
kl_canvas_logical(
	const struct kl_canvas *canvas,
	const struct kl_rect *pixels,
	struct kl_rect *units)
{
	UNUSED_PARAMETER(canvas);
	*units = *pixels;
}

void
kl_canvas_clip_push(
	struct kl_canvas *canvas,
	const struct kl_rect *rect)
{
	UNUSED_PARAMETER(canvas);
	UNUSED_PARAMETER(rect);
}

void
kl_canvas_clip_pop(
	struct kl_canvas *canvas)
{
	UNUSED_PARAMETER(canvas);
}

struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	UNUSED_PARAMETER(display);
	UNUSED_PARAMETER(app);
	return NULL;
}

void
kl_settings_close(
	struct kl_settings *settings)
{
	UNUSED_PARAMETER(settings);
}

int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(key);
	return fallback;
}

int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(value);
	UNUSED_PARAMETER(request);
	return 0;
}

int
kl_settings_watch(
	struct kl_settings *settings,
	const char *prefix,
	kl_settings_watch_fn fn,
	void *data,
	unsigned *watch)
{
	UNUSED_PARAMETER(settings);
	UNUSED_PARAMETER(prefix);
	UNUSED_PARAMETER(fn);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(watch);
	return 0;
}

int
kl_settings_dispatch(
	struct kl_settings *settings)
{
	UNUSED_PARAMETER(settings);
	return 0;
}

int
kl_system_mail_arrived(
	struct kl_system *system,
	const struct kl_mail_arrival *arrival,
	uint32_t *request)
{
	UNUSED_PARAMETER(system);
	UNUSED_PARAMETER(arrival);
	UNUSED_PARAMETER(request);
	return 0;
}

int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	UNUSED_PARAMETER(system);
	UNUSED_PARAMETER(changed);
	return 0;
}

struct kl_file_chooser *
kl_file_chooser_open(
	struct wl_display *display,
	struct xdg_toplevel *parent,
	const struct kl_file_chooser_options *options,
	const struct kl_file_chooser_listener *listener,
	void *data)
{
	UNUSED_PARAMETER(display);
	UNUSED_PARAMETER(parent);
	UNUSED_PARAMETER(options);
	UNUSED_PARAMETER(listener);
	UNUSED_PARAMETER(data);
	return NULL;
}

void
kl_file_chooser_destroy(
	struct kl_file_chooser *chooser)
{
	UNUSED_PARAMETER(chooser);
}

size_t
kl_file_chooser_count(
	const struct kl_file_chooser *chooser)
{
	UNUSED_PARAMETER(chooser);
	return 0;
}

const char *
kl_file_chooser_path(
	const struct kl_file_chooser *chooser,
	size_t index)
{
	UNUSED_PARAMETER(chooser);
	UNUSED_PARAMETER(index);
	return NULL;
}

/* Minimal ml_view_* stubs; ml_view_notice and ML_ACTION_CANCEL match view.c behavior. */
int
ml_view_init(
	struct ml_view *view)
{
	memset(view, 0, sizeof(*view));
	view->selected = -1;
	view->editing = -1;
	return 0;
}

void
ml_view_release(
	struct ml_view *view)
{
	UNUSED_PARAMETER(view);
}

void
ml_view_action(
	struct ml_view *view,
	unsigned action,
	uint64_t now_us)
{
	UNUSED_PARAMETER(now_us);
	mock_view_action = action;
	if (action == ML_ACTION_CANCEL) {
		view->composing = 0;
		view->adding = 0;
		view->editing = -1;
	}
}

void
ml_view_key(
	struct ml_view *view,
	uint32_t key,
	unsigned modifiers,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(modifiers);
	UNUSED_PARAMETER(now_us);
}

void
ml_view_draw(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(style);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	UNUSED_PARAMETER(now_us);
}

size_t
ml_view_panels(
	struct ml_view *view,
	int width,
	int height,
	struct kl_glass_panel *panels,
	size_t capacity)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	UNUSED_PARAMETER(panels);
	UNUSED_PARAMETER(capacity);
	return 0U;
}

int
ml_view_wait(
	const struct ml_view *view,
	uint64_t now_us)
{
	if (view->notice[0] == '\0' || now_us >= view->notice_until)
		return -1;
	return (int)((view->notice_until - now_us + 999U) / 1000U);
}

int
ml_view_take_request(
	struct ml_view *view,
	struct ml_request *request)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(request);
	return 0;
}

void
ml_view_notice(
	struct ml_view *view,
	const char *message,
	uint64_t now_us)
{
	(void)snprintf(view->notice, sizeof(view->notice), "%s", message);
	view->notice_until = now_us + 4000000ULL;
}

void
ml_view_place(
	struct ml_view *view,
	const char *id,
	const char *stream)
{
	(void)snprintf(view->online, sizeof(view->online), "%s", id);
	(void)snprintf(view->stream, sizeof(view->stream), "%s", stream);
}

/* Nothing is written as a draft here: the writing of an account by hand only closes. */
int
ml_view_writing_leave(
	struct ml_view *view)
{
	view->composing = 0;
	return 0;
}

int
ml_view_writing_due(
	struct ml_view *view,
	uint64_t now_us,
	int now)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(now_us);
	UNUSED_PARAMETER(now);
	return 0;
}

void
ml_view_writing_send_state(
	struct ml_view *view,
	const struct ml_feed_news *news,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(news);
	UNUSED_PARAMETER(now_us);
}

void
ml_view_write_draft(
	struct ml_view *view,
	const char *id,
	struct mb_draft *draft,
	struct ml_attachment *files)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(draft);
	UNUSED_PARAMETER(files);
}

int
ml_view_writing_restore(
	struct ml_view *view,
	struct ml_kept *kept,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(kept);
	UNUSED_PARAMETER(now_us);
	return 0;
}

void
ml_view_writing_failed(
	struct ml_view *view,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(now_us);
}

void
ml_view_writing_sent(
	struct ml_view *view)
{
	UNUSED_PARAMETER(view);
}

void
ml_view_writing_unsent(
	struct ml_view *view,
	uint64_t now_us,
	unsigned long serial,
	int stored,
	int local)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(now_us);
	UNUSED_PARAMETER(serial);
	UNUSED_PARAMETER(stored);
	UNUSED_PARAMETER(local);
}

struct ml_kept *
ml_view_take_kept(
	struct ml_view *view)
{
	UNUSED_PARAMETER(view);
	return NULL;
}

void
ml_view_return_kept(
	struct ml_view *view,
	struct ml_kept *kept)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(kept);
}

void
ml_kept_free(
	struct ml_kept *kept)
{
	UNUSED_PARAMETER(kept);
}

void
mb_draft_clear(
	struct mb_draft *draft)
{
	UNUSED_PARAMETER(draft);
}

int
ml_view_services_shown(
	const struct ml_view *view)
{
	UNUSED_PARAMETER(view);
	return 0;
}

int
ml_offers_open(
	struct kl_app *app,
	struct ml_offers_link **link)
{
	UNUSED_PARAMETER(app);
	*link = NULL;
	return EIO;
}

int
ml_offers_take(
	struct ml_offers_link *link,
	struct ml_offers *offers)
{
	UNUSED_PARAMETER(link);
	UNUSED_PARAMETER(offers);
	return 0;
}

void
ml_offers_close(
	struct ml_offers_link *link)
{
	UNUSED_PARAMETER(link);
}

void
ml_view_ask(
	struct ml_view *view,
	unsigned question,
	const char *title,
	const char *body)
{
	view->question = question;
	(void)snprintf(view->question_title, sizeof(view->question_title), "%s", title);
	(void)snprintf(view->question_body, sizeof(view->question_body), "%s", body);
}

void
ml_view_question(
	struct ml_view *view,
	struct kl_ui *ui,
	const struct kl_style *style,
	int width,
	int height,
	uint64_t now_us)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(style);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
	UNUSED_PARAMETER(now_us);
}

int
ml_view_attach(
	struct ml_view *view,
	const char *name,
	const char *type,
	const unsigned char *data,
	size_t length)
{
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(type);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(length);
	return 0;
}

void
ml_view_attach_clear(
	struct ml_view *view)
{
	view->attachment_count = 0;
	view->attachment_bytes = 0;
}

int
ml_compose_with(
	const struct ml_account_config *account,
	const char *to,
	const char *cc,
	const char *subject,
	const char *body,
	const char *reply_to_id,
	const struct ml_attachment *attachments,
	size_t count,
	time_t now,
	char **raw,
	size_t *length)
{
	UNUSED_PARAMETER(account);
	UNUSED_PARAMETER(to);
	UNUSED_PARAMETER(cc);
	UNUSED_PARAMETER(subject);
	UNUSED_PARAMETER(body);
	UNUSED_PARAMETER(reply_to_id);
	UNUSED_PARAMETER(attachments);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(now);
	*raw = NULL;
	*length = 0;
	return EINVAL;
}

/* Recording ml_sync_* stubs to observe jobs and restarts from main.c. */
int
ml_sync_start(
	const struct ml_account_config *accounts,
	size_t count,
	int (*ready)(void *context),
	void *context,
	struct ml_sync **made)
{
	UNUSED_PARAMETER(accounts);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(ready);
	UNUSED_PARAMETER(context);
	mock_sync_start_calls++;
	mock_sync_handle.active = 1;
	*made = &mock_sync_handle;
	return 0;
}

void
ml_sync_stop(
	struct ml_sync *sync)
{
	if (sync == NULL)
		return;
	mock_sync_stop_calls++;
	sync->active = 0;
}

int
ml_sync_queue(
	struct ml_sync *sync,
	const struct ml_job *job)
{
	int error;

	UNUSED_PARAMETER(sync);
	if (mock_queue_error != 0) {
		error = mock_queue_error;
		mock_queue_error = 0;
		return error;
	}

	if (mock_job_count < MOCK_JOBS_MAX) {
		mock_jobs[mock_job_count] = *job;
		mock_jobs[mock_job_count].raw = NULL;
		mock_jobs[mock_job_count].next = NULL;
		mock_job_count++;
	}

	return 0;
}

int
ml_sync_take(
	struct ml_sync *sync,
	struct ml_result *result)
{
	UNUSED_PARAMETER(sync);
	if (mock_result_cursor >= mock_result_count)
		return 0;
	*result = mock_results[mock_result_cursor];
	mock_result_cursor++;
	return 1;
}

void
ml_sync_release(
	struct ml_result *result)
{
	UNUSED_PARAMETER(result);
}

/* The window's resizable panes, which these scenarios do not use. */
void
pn_drawn(
	struct pn_panes *panes,
	uint64_t started_us,
	uint64_t ended_us,
	int whole)
{
	UNUSED_PARAMETER(panes);
	UNUSED_PARAMETER(started_us);
	UNUSED_PARAMETER(ended_us);
	UNUSED_PARAMETER(whole);
}

int
pn_wait(
	const struct pn_panes *panes,
	uint64_t now_us)
{
	UNUSED_PARAMETER(panes);
	UNUSED_PARAMETER(now_us);
	return -1;
}

unsigned
pn_cursor(
	const struct pn_panes *panes)
{
	UNUSED_PARAMETER(panes);
	return KL_CURSOR_ARROW;
}

unsigned
pn_tick(
	struct pn_panes *panes,
	struct kl_ui *ui,
	uint64_t now_us)
{
	UNUSED_PARAMETER(panes);
	UNUSED_PARAMETER(ui);
	UNUSED_PARAMETER(now_us);
	return 0U;
}

int
pn_take_report(
	struct pn_panes *panes,
	struct pn_report *report)
{
	UNUSED_PARAMETER(panes);
	UNUSED_PARAMETER(report);
	return 0;
}

void
pn_keep_load(
	struct pn_panes *panes,
	const char *app)
{
	UNUSED_PARAMETER(panes);
	UNUSED_PARAMETER(app);
}

int
pn_keep_save(
	struct pn_panes *panes,
	const char *app,
	uint64_t now_us,
	int all)
{
	UNUSED_PARAMETER(panes);
	UNUSED_PARAMETER(app);
	UNUSED_PARAMETER(now_us);
	UNUSED_PARAMETER(all);
	return 0;
}

#define main mailer_app_main
#include "userland/desktop/mailer/main.c"
#undef main

/* Resets main.c test mocks, store and fake secret daemon. */
static void
mock_main_reset(void)
{
	fake_reset();
	ml_store_release();
	mock_now_us = 1000000ULL;
	mock_sync_start_calls = 0;
	mock_sync_stop_calls = 0;
	explicit_bzero(mock_jobs, sizeof(mock_jobs));
	mock_job_count = 0;
	memset(mock_results, 0, sizeof(mock_results));
	mock_result_count = 0;
	mock_result_cursor = 0;
	mock_dispatch_fn = NULL;
	mock_queue_error = 0;
}

/* Queues one result for ml_results() to consume. */
static void
mock_push_result(
	const struct ml_result *result)
{
	if (mock_result_count < MOCK_RESULTS_MAX) {
		mock_results[mock_result_count] = *result;
		mock_result_count++;
	}
}

/* Sign-in with failed password save informs the user through view.notice. */
static void
scenario_main_signed_in_save_fail(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_result result;

	mock_main_reset();
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	(void)snprintf(mailer.folder, sizeof(mailer.folder), "%s", dir);
	mailer.sync = &mock_sync_handle;
	make_account(&mailer.pending, "New", "new@example.test", "signin-pw");

	/* Injects ENOSPC on kl_secret_save while ML_RESULT_SIGNED_IN saves accounts. */
	fake_save_script.sticky_error = ENOSPC;
	memset(&result, 0, sizeof(result));
	result.kind = ML_RESULT_SIGNED_IN;
	result.account = 0;
	mock_push_result(&result);

	ml_results(&mailer);
	test_check(strcmp(mailer.view.notice,
			  "The password could not be saved. Mail will ask for it again after it is closed.") == 0,
		   "main signed-in save failure shows notice");
	explicit_bzero(&mailer.pending, sizeof(mailer.pending));
	ml_store_release();
}

/* Edit account with failed save warns the user and keeps the old address's saved password. */
static void
scenario_main_edited_save_fail(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config initial;

	mock_main_reset();
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	(void)snprintf(mailer.folder, sizeof(mailer.folder), "%s", dir);
	mailer.sync = &mock_sync_handle;

	/* Stores an existing account and saves its password in the fake daemon. */
	make_account(&initial, "Old", "old@example.test", "old-pw-val");
	test_check(ml_store_add_account(&initial) == 0, "main edited add initial");
	test_check(ml_accounts_save(dir, &initial, 1U) == 0, "main edited initial save");
	test_check(fake_has("mail old@example.test", "old-pw-val"), "main edited initial in daemon");

	/* Changes address and password, but kl_secret_save fails with ENOSPC. */
	make_account(&mailer.pending, "New", "new@example.test", "new-pw-val");
	fake_save_script.sticky_error = ENOSPC;
	fake_erase_calls = 0;
	ml_edited(&mailer, 0);
	test_check(strcmp(mailer.view.notice,
			  "The password could not be saved. Mail will ask for it again after it is closed.") == 0,
		   "main edited save failure shows warning notice");
	test_check(fake_erase_calls == 0U, "main edited save failure did not erase old address");
	test_check(fake_has("mail old@example.test", "old-pw-val"), "main edited save failure kept old password");

	/* Restores old address in store and retries with save succeeding: old password is erased. */
	test_check(ml_store_set_account(0, &initial) == 0, "main edited restore store");
	make_account(&mailer.pending, "New", "new@example.test", "new-pw-val");
	fake_save_script.sticky_error = -1;
	ml_edited(&mailer, 0);
	test_check(strcmp(mailer.view.notice, "The account is changed.") == 0, "main edited success shows changed notice");
	test_check(!fake_has("mail old@example.test", "old-pw-val"), "main edited success erased old password");
	test_check(fake_has("mail new@example.test", "new-pw-val"), "main edited success saved new password");
	explicit_bzero(&initial, sizeof(initial));
	explicit_bzero(&mailer.pending, sizeof(mailer.pending));
	ml_store_release();
}

/* Remove account warns the user when erasing the saved password fails. */
static void
scenario_main_remove_erase_fail(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config accounts[2];

	mock_main_reset();
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	(void)snprintf(mailer.folder, sizeof(mailer.folder), "%s", dir);
	mailer.sync = &mock_sync_handle;

	make_account(&accounts[0], "One", "one@example.test", "rm-pw-1");
	make_account(&accounts[1], "Two", "two@example.test", "rm-pw-2");
	test_check(ml_store_add_account(&accounts[0]) == 0, "main remove add 0");
	test_check(ml_store_add_account(&accounts[1]) == 1, "main remove add 1");
	test_check(ml_accounts_save(dir, accounts, 2U) == 0, "main remove initial save");

	/* Erase fails with EIO for account 0. */
	fake_erase_script.sticky_error = EIO;
	ml_remove_account(&mailer, 0);
	test_check(strcmp(mailer.view.notice,
			  "The account is removed, but its saved password could not be erased.") == 0,
		   "main remove erase failure shows warning notice");

	/* Erase succeeds for remaining account (now at index 0). */
	fake_erase_script.sticky_error = -1;
	ml_remove_account(&mailer, 0);
	test_check(strcmp(mailer.view.notice, "The account is removed.") == 0,
		   "main remove erase success shows normal notice");
	explicit_bzero(accounts, sizeof(accounts));
	ml_store_release();
}

/* Startup with an ENOENT account (empty password) sets the Edit Account status and preserves it. */
static void
scenario_main_missing_password_status(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config accounts[2];
	struct ml_result result;
	char cfg_dir[ML_PATH_MAX];

	mock_main_reset();
	test_check(setenv("HOME", dir, 1) == 0, "main missing set HOME");
	test_check(ml_config_folder(cfg_dir, sizeof(cfg_dir)) == 0, "main missing config folder");

	/* Account 0 has no saved password (ENOENT); account 1 has one in the fake daemon. */
	make_account(&accounts[0], "Empty", "empty@example.test", "");
	make_account(&accounts[1], "Ok", "ok@example.test", "ok-pw");
	test_check(write_conf_only(cfg_dir, accounts, 2U) == 0, "main missing write conf");
	fake_put("mail ok@example.test", "ok-pw", 5U);

	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	mailer.app = &mock_app_handle;
	ml_servers_start(&mailer);
	test_check(strcmp(mailer.view.status,
			  "empty@example.test: no saved password. Enter it in Edit Account.") == 0,
		   "main missing startup status directs to Edit Account");

	/* A REFRESHED result for the working account keeps the missing-password status visible. */
	memset(&result, 0, sizeof(result));
	result.kind = ML_RESULT_REFRESHED;
	result.account = 1;
	mock_push_result(&result);
	ml_results(&mailer);
	test_check(strcmp(mailer.view.status,
			  "empty@example.test: no saved password. Enter it in Edit Account.") == 0,
		   "main missing status kept after other account refreshes");

	explicit_bzero(accounts, sizeof(accounts));
	ml_store_release();
}

/* Shared state driven across ticks of ml_loop() in scenario_main_unread_auto_retry. */
static struct ml_window *auto_retry_mailer;
static unsigned auto_retry_step;
static unsigned auto_retry_loads_after_recovery;

/* Advances the mock clock through 29s, 30s, +299s, +300s (recovery) and +600s ticks of ml_loop(). */
static void
auto_retry_dispatch(void)
{
	const struct ml_account_config *stored;
	size_t count;

	if (auto_retry_step == 0U) {
		/* At +29s, the initial 30s retry delay has not elapsed yet. */
		mock_now_us = 1000000ULL + 29ULL * 1000000ULL;
	} else if (auto_retry_step == 1U) {
		test_check(fake_load_calls == 1U, "auto-retry did not retry at 29s");

		/* At +30s, the first automatic retry runs while the daemon still returns EIO. */
		mock_now_us = 1000000ULL + 30ULL * 1000000ULL;
	} else if (auto_retry_step == 2U) {
		test_check(fake_load_calls == 2U, "auto-retry retried once at 30s");
		test_check(strcmp(auto_retry_mailer->view.status,
				  "a@example.test and 1 more: the saved passwords could not be read. Mail will try again.") == 0,
			   "auto-retry status kept after failed 30s retry");

		/* At +30s + 299s, the 5-minute interval has not elapsed yet. */
		mock_now_us = 1000000ULL + 30ULL * 1000000ULL + 299ULL * 1000000ULL;
	} else if (auto_retry_step == 3U) {
		test_check(fake_load_calls == 2U, "auto-retry did not retry before 5 minutes");

		/* Daemon recovers before the 5-minute mark; next tick should recover both accounts. */
		fake_load_script.sticky_error = -1;
		mock_now_us = 1000000ULL + 30ULL * 1000000ULL + 300ULL * 1000000ULL;
	} else if (auto_retry_step == 4U) {
		stored = ml_accounts(&count);
		test_check(count == 2U, "auto-retry store still has 2 accounts");
		test_check(ml_any_password_unread() == 0, "auto-retry cleared password_unread");
		test_check(strcmp(stored[0].password, "auto-pw-a") == 0, "auto-retry loaded acct 0");
		test_check(strcmp(stored[1].password, "auto-pw-b") == 0, "auto-retry loaded acct 1");
		test_check(mock_sync_stop_calls == 0U, "auto-retry did not restart sync thread");
		test_check(mock_job_count == 2U, "auto-retry queued 2 ML_JOB_PASSWORD jobs");
		if (mock_job_count == 2U) {
			test_check(mock_jobs[0].kind == ML_JOB_PASSWORD && mock_jobs[0].account == 0,
				   "auto-retry job 0 is ML_JOB_PASSWORD for acct 0");
			test_check(mock_jobs[1].kind == ML_JOB_PASSWORD && mock_jobs[1].account == 1,
				   "auto-retry job 1 is ML_JOB_PASSWORD for acct 1");
		}

		test_check(strcmp(auto_retry_mailer->view.status, "Getting mail...") == 0,
			   "auto-retry updated status to Getting mail...");
		auto_retry_loads_after_recovery = fake_load_calls;

		/* Advancing another 10 minutes should not query the daemon again. */
		mock_now_us += 600ULL * 1000000ULL;
	} else {
		test_check(fake_load_calls == auto_retry_loads_after_recovery,
			   "auto-retry stopped retrying once all passwords recovered");
		auto_retry_mailer->view.quit = 1;
	}

	auto_retry_step++;
}

/* Exercises ml_loop() automatic retry at 30s and 5m without restarting the sync thread. */
static void
scenario_main_unread_auto_retry(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config accounts[2];
	char cfg_dir[ML_PATH_MAX];
	int status;

	mock_main_reset();
	test_check(setenv("HOME", dir, 1) == 0, "auto-retry set HOME");
	test_check(ml_config_folder(cfg_dir, sizeof(cfg_dir)) == 0, "auto-retry config folder");

	make_account(&accounts[0], "A", "a@example.test", "");
	make_account(&accounts[1], "B", "b@example.test", "");
	test_check(write_conf_only(cfg_dir, accounts, 2U) == 0, "auto-retry write conf");
	fake_put("mail a@example.test", "auto-pw-a", 9U);
	fake_put("mail b@example.test", "auto-pw-b", 9U);

	/* Startup fails with EIO, marking both accounts unread and showing the retry status. */
	fake_load_script.sticky_error = EIO;
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	mailer.app = &mock_app_handle;
	mailer.window = &mock_window_handle;
	mailer.ui = &mock_ui_handle;
	mailer.dialog_ui = &mock_ui_handle;
	mailer.scale = KL_SCALE_BASE;
	ml_servers_start(&mailer);

	test_check(fake_load_calls == 1U, "auto-retry startup short-circuited after 1 EIO");
	test_check(strcmp(mailer.view.status,
			  "a@example.test and 1 more: the saved passwords could not be read. Mail will try again.") == 0,
		   "auto-retry startup status exact");

	/* Drives ml_loop() across the 30s and 5m timer thresholds. */
	auto_retry_mailer = &mailer;
	auto_retry_step = 0;
	auto_retry_loads_after_recovery = 0;
	mock_dispatch_fn = auto_retry_dispatch;
	status = ml_loop(&mailer, 0U);
	test_check(status == 0, "auto-retry ml_loop exited cleanly");
	test_check(auto_retry_step == 6U, "auto-retry completed all loop steps");

	free(mailer.pixels);
	explicit_bzero(accounts, sizeof(accounts));
	ml_store_release();
}

/* Exercises Get Mail (ml_refresh_all) delivering ML_JOB_PASSWORD without restarting sync. */
static void
scenario_main_refresh_uses_job_password(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config accounts[2];
	char cfg_dir[ML_PATH_MAX];

	mock_main_reset();
	test_check(setenv("HOME", dir, 1) == 0, "refresh-pw set HOME");
	test_check(ml_config_folder(cfg_dir, sizeof(cfg_dir)) == 0, "refresh-pw config folder");

	make_account(&accounts[0], "Ok", "ok@example.test", "");
	make_account(&accounts[1], "Retry", "retry@example.test", "");
	test_check(write_conf_only(cfg_dir, accounts, 2U) == 0, "refresh-pw write conf");
	fake_put("mail ok@example.test", "ok-pw", 5U);
	fake_put("mail retry@example.test", "retry-pw", 8U);

	/* Account 0 loads on startup; account 1 hits EIO and is marked password_unread. */
	fake_load_script.count = 2;
	fake_load_script.cursor = 0;
	fake_load_script.errors[0] = -1;
	fake_load_script.errors[1] = EIO;
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	mailer.app = &mock_app_handle;
	ml_servers_start(&mailer);

	test_check(strcmp(mailer.view.status,
			  "retry@example.test: the saved password could not be read. Mail will try again.") == 0,
		   "refresh-pw startup status exact");
	test_check(mock_sync_start_calls == 1U && mock_sync_stop_calls == 0U, "refresh-pw started once");

	/* Daemon recovers; Get Mail sends ML_JOB_PASSWORD for acct 1 and ML_JOB_REFRESH for acct 0. */
	ml_refresh_all(&mailer);
	test_check(mock_sync_stop_calls == 0U && mock_sync_start_calls == 1U,
		   "refresh-pw did not restart sync thread");
	test_check(mock_job_count == 2U, "refresh-pw queued 2 jobs");
	if (mock_job_count == 2U) {
		test_check(mock_jobs[0].kind == ML_JOB_PASSWORD &&
			   mock_jobs[0].account == 1 &&
			   mock_jobs[0].config.password_unread == 0 &&
			   strcmp(mock_jobs[0].config.password, "retry-pw") == 0,
			   "refresh-pw queued ML_JOB_PASSWORD for acct 1");
		test_check(mock_jobs[1].kind == ML_JOB_REFRESH &&
			   mock_jobs[1].account == 0,
			   "refresh-pw queued ML_JOB_REFRESH for acct 0");
	}

	test_check(strcmp(mailer.view.status, "Getting mail...") == 0, "refresh-pw status updated");
	explicit_bzero(accounts, sizeof(accounts));
	ml_store_release();
}

/* The notices a failed save of the settings or of a password shows. */
#define SETTINGS_FAILED_WORDS	"The change could not be saved. Mail will go back to the settings before it when it is opened again."
#define PASSWORD_FAILED_WORDS	"The password could not be saved. Mail will ask for it again after it is closed."

/* A fresh mailer with an empty store, saving to a folder of its own under dir. */
static void
main_case_begin(
	struct ml_window *mailer,
	const char *dir,
	const char *name,
	char *folder,
	size_t size)
{
	mock_main_reset();
	(void)snprintf(folder, size, "%s/%s", dir, name);
	test_check(mkdir(folder, 0700) == 0, "main case mkdir");
	memset(mailer, 0, sizeof(*mailer));
	(void)ml_view_init(&mailer->view);
	(void)snprintf(mailer->folder, sizeof(mailer->folder), "%s", folder);
	mailer->sync = &mock_sync_handle;
}

/* Makes the settings file impossible to write (a folder stands where its new copy goes), or possible again. */
static void
main_block_settings(
	const char *folder,
	int block)
{
	char path[ML_PATH_MAX + 32U];
	char away[ML_PATH_MAX + 32U];
	static unsigned moved;

	(void)snprintf(path, sizeof(path), "%s/mailer.conf.new", folder);
	if (block) {
		test_check(mkdir(path, 0700) == 0, "block settings");
		return;
	}

	moved++;
	(void)snprintf(away, sizeof(away), "%s/mailer.conf.blocked-%u", folder, moved);
	test_check(rename(path, away) == 0, "unblock settings");
}

/* Adds an account to the store and saves the whole store. */
static void
main_add_saved(
	const char *folder,
	const char *name,
	const char *address,
	const char *password)
{
	const struct ml_account_config *stored;
	struct ml_account_config account;
	size_t count;
	int index;

	make_account(&account, name, address, password);
	index = ml_store_add_account(&account);
	test_check(index >= 0, "main case add account");
	stored = ml_accounts(&count);
	test_check(ml_accounts_save(folder, stored, count) == 0, "main case save");
	explicit_bzero(&account, sizeof(account));
}

/* How many times a label was asked to be erased. */
static unsigned
main_erases_of(
	const char *label)
{
	unsigned erases;
	size_t index;

	erases = 0U;
	for (index = 0; index < fake_erased_count; index++) {
		if (strcmp(fake_erased[index], label) == 0)
			erases++;
	}

	return erases;
}

/* Whether the notice is the words. */
static int
main_notice_is(
	const struct ml_window *mailer,
	const char *words)
{
	return strcmp(mailer->view.notice, words) == 0;
}

/* The queue refuses a recovered password once: the account stays unread and the next try hands it over. */
static void
scenario_main_retry_queue_fail(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config accounts[1];
	const struct ml_account_config *stored;
	char folder[ML_PATH_MAX];
	size_t count;
	int recovered;

	main_case_begin(&mailer, dir, "queue", folder, sizeof(folder));
	test_check(setenv("HOME", folder, 1) == 0, "queue set HOME");
	test_check(ml_config_folder(mailer.folder, sizeof(mailer.folder)) == 0, "queue config folder");
	make_account(&accounts[0], "A", "a@example.test", "");
	test_check(write_conf_only(mailer.folder, accounts, 1U) == 0, "queue write conf");
	fake_put("mail a@example.test", "queue-pw", 8U);
	fake_load_script.sticky_error = EIO;
	mailer.app = &mock_app_handle;
	ml_servers_start(&mailer);
	fake_load_script.sticky_error = -1;

	mock_queue_error = ENOMEM;
	recovered = ml_retry_passwords(&mailer, NULL);
	stored = ml_accounts(&count);
	test_check(recovered == 0, "queue refused recovers nothing");
	test_check(count == 1U && stored[0].password_unread == 1, "queue refused keeps the mark");
	test_check(mailer.password_retry_at != 0U, "queue refused schedules a retry");

	recovered = ml_retry_passwords(&mailer, NULL);
	stored = ml_accounts(&count);
	test_check(recovered == 1, "queue second try recovers");
	test_check(mock_job_count == 1U && mock_jobs[0].kind == ML_JOB_PASSWORD, "queue one password job");
	test_check(stored[0].password_unread == 0, "queue second try clears the mark");
	explicit_bzero(accounts, sizeof(accounts));
	ml_store_release();
}

/* Removing: nothing changes when the settings cannot be written; another account's password failing does not stop it. */
static void
scenario_main_remove_save_fail(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config loaded[2];
	char folder[ML_PATH_MAX];
	char words[ML_TEXT_MAX];
	size_t count;
	int error;

	main_case_begin(&mailer, dir, "settings", folder, sizeof(folder));
	main_add_saved(folder, "One", "one@example.test", "rm-1");
	main_add_saved(folder, "Two", "two@example.test", "rm-2");
	main_block_settings(folder, 1);
	ml_remove_account(&mailer, 0);
	(void)ml_accounts(&count);
	test_check(count == 2U, "blocked remove keeps both accounts");
	test_check(fake_erase_calls == 0U, "blocked remove erases nothing");
	test_check(mock_sync_stop_calls == 0U && mock_sync_start_calls == 0U, "blocked remove leaves the thread");
	(void)snprintf(words, sizeof(words), "The account could not be removed. (%s)", strerror(EISDIR));
	test_check(main_notice_is(&mailer, words), "blocked remove says why");
	error = ml_accounts_load(folder, loaded, 2U, &count);
	test_check(error == 0 && count == 2U, "blocked remove keeps the settings");

	main_case_begin(&mailer, dir, "password", folder, sizeof(folder));
	main_add_saved(folder, "One", "one@example.test", "rm-1");
	main_add_saved(folder, "Two", "two@example.test", "rm-2");
	fake_save_script.sticky_error = ENOSPC;
	ml_remove_account(&mailer, 0);
	(void)ml_accounts(&count);
	test_check(count == 1U, "remove with another password failing removes");
	test_check(main_notice_is(&mailer, "The account is removed."), "remove with password failing says removed");
	test_check(!fake_has("mail one@example.test", "rm-1"), "remove with password failing erases");

	main_case_begin(&mailer, dir, "whole", folder, sizeof(folder));
	main_add_saved(folder, "One", "one@example.test", "rm-1");
	main_add_saved(folder, "Two", "two@example.test", "rm-2");
	ml_remove_account(&mailer, 0);
	(void)ml_accounts(&count);
	test_check(count == 1U && main_notice_is(&mailer, "The account is removed."), "remove says removed");
	explicit_bzero(loaded, sizeof(loaded));
	ml_store_release();
}

/* Makes the account at 0 (a@) wait to be b@ with its settings blocked, then unblocks them. */
static void
main_blocked_edit(
	struct ml_window *mailer,
	const char *folder)
{
	main_add_saved(folder, "A", "a@example.test", "pw-a");
	make_account(&mailer->pending, "B", "b@example.test", "pw-b");
	main_block_settings(folder, 1);
	ml_edited(mailer, 0);
	main_block_settings(folder, 0);
}

/* A changed address whose save failed: its password stays, and goes at the next save that goes through. */
static void
scenario_main_forget_after_save(
	const char *dir)
{
	struct ml_window mailer;
	char folder[ML_PATH_MAX];

	main_case_begin(&mailer, dir, "after", folder, sizeof(folder));
	main_blocked_edit(&mailer, folder);
	test_check(main_notice_is(&mailer, SETTINGS_FAILED_WORDS), "blocked edit says the settings failed");
	test_check(fake_has("mail a@example.test", "pw-a"), "blocked edit keeps a's password");
	test_check(!fake_has("mail b@example.test", "pw-b"), "blocked edit saves no password");

	mailer.trust_account = 0;
	mailer.trust_smtp = 0;
	(void)snprintf(mailer.trust_fingerprint, sizeof(mailer.trust_fingerprint), "0011223344");
	ml_trust(&mailer, 1);
	test_check(main_erases_of("mail a@example.test") == 1U, "the next save erases a's password once");
	test_check(fake_has("mail b@example.test", "pw-b"), "the next save keeps b's password");
	ml_store_release();
}

/* An address another account has, or the account takes back, keeps its password. */
static void
scenario_main_forget_address_used(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config other;
	char folder[ML_PATH_MAX];

	main_case_begin(&mailer, dir, "other", folder, sizeof(folder));
	main_blocked_edit(&mailer, folder);
	make_account(&other, "C", "a@example.test", "pw-c");
	test_check(ml_store_add_account(&other) == 1, "add the other account");
	mailer.trust_account = 0;
	mailer.trust_smtp = 0;
	(void)snprintf(mailer.trust_fingerprint, sizeof(mailer.trust_fingerprint), "0011223344");
	ml_trust(&mailer, 1);
	test_check(main_erases_of("mail a@example.test") == 0U, "another account's address is not erased");

	main_case_begin(&mailer, dir, "back", folder, sizeof(folder));
	ml_store_release();
	main_blocked_edit(&mailer, folder);
	make_account(&mailer.pending, "A", "a@example.test", "pw-a2");
	ml_edited(&mailer, 0);
	test_check(main_erases_of("mail a@example.test") == 0U, "an address taken back is not erased");
	test_check(fake_has("mail a@example.test", "pw-a2"), "the address taken back has its password");
	explicit_bzero(&other, sizeof(other));
	ml_store_release();
}

/* What a failed save of the settings or a password says for a certificate and a new account. */
static void
scenario_main_settings_save_fail(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_result result;
	const struct ml_account_config *stored;
	char folder[ML_PATH_MAX];
	char name[32];
	char words[ML_TEXT_MAX];
	size_t count;
	int smtp;

	/* A certificate, the settings blocked. */
	for (smtp = 0; smtp < 2; smtp++) {
		(void)snprintf(name, sizeof(name), "conf-%d", smtp);
		main_case_begin(&mailer, dir, name, folder, sizeof(folder));
		main_add_saved(folder, "A", "a@example.test", "pw-a");
		main_block_settings(folder, 1);
		mailer.trust_account = 0;
		mailer.trust_smtp = smtp;
		(void)snprintf(mailer.trust_fingerprint, sizeof(mailer.trust_fingerprint), "aabbccdd");
		ml_trust(&mailer, 1);
		(void)snprintf(words, sizeof(words), "%s%s", smtp ? "Send the message again. " : "", SETTINGS_FAILED_WORDS);
		test_check(main_notice_is(&mailer, words), "certificate with blocked settings says so");
		stored = ml_accounts(&count);
		test_check(strcmp(smtp ? stored[0].smtp.pin : stored[0].imap.pin, "aabbccdd") == 0, "the store keeps the certificate");
		ml_store_release();

		/* The settings written, the password not. */
		(void)snprintf(name, sizeof(name), "secret-%d", smtp);
		main_case_begin(&mailer, dir, name, folder, sizeof(folder));
		main_add_saved(folder, "A", "a@example.test", "pw-a");
		fake_save_script.sticky_error = ENOSPC;
		mailer.trust_account = 0;
		mailer.trust_smtp = smtp;
		(void)snprintf(mailer.trust_fingerprint, sizeof(mailer.trust_fingerprint), "aabbccdd");
		ml_trust(&mailer, 1);
		(void)snprintf(words, sizeof(words), "%s%s", smtp ? "Send the message again. " : "", PASSWORD_FAILED_WORDS);
		test_check(main_notice_is(&mailer, words), "certificate with a failed password says so");
		ml_store_release();
	}

	/* A new account, the settings blocked. */
	main_case_begin(&mailer, dir, "new", folder, sizeof(folder));
	make_account(&mailer.pending, "New", "new@example.test", "signin-pw");
	main_block_settings(folder, 1);
	memset(&result, 0, sizeof(result));
	result.kind = ML_RESULT_SIGNED_IN;
	result.account = 0;
	mock_push_result(&result);
	ml_results(&mailer);
	test_check(main_notice_is(&mailer, SETTINGS_FAILED_WORDS), "new account with blocked settings says so");
	explicit_bzero(&mailer.pending, sizeof(mailer.pending));
	ml_store_release();
}

/* The password words of the account with none saved, in the scenarios below. */
#define EMPTY_WORDS	"empty@example.test: no saved password. Enter it in Edit Account."

/* What the sync thread says when it gets an account with no saved password. */
#define SYNC_MISSING_WORDS	"The account has no saved password. Enter it in Edit Account."

/*
 * Starts a mailer of two accounts, of which the given one has no saved
 * password and the other has one, with the given account selected.
 */
static void
main_lacking_start(
	struct ml_window *mailer,
	const char *dir,
	int empty,
	int selected)
{
	struct ml_account_config accounts[2];
	char cfg_dir[ML_PATH_MAX];

	mock_main_reset();
	test_check(setenv("HOME", dir, 1) == 0, "lacking set HOME");
	test_check(ml_config_folder(cfg_dir, sizeof(cfg_dir)) == 0, "lacking config folder");
	make_account(&accounts[empty], "Empty", "empty@example.test", "");
	make_account(&accounts[1 - empty], "Ok", "ok@example.test", "ok-pw");
	test_check(write_conf_only(cfg_dir, accounts, 2U) == 0, "lacking write conf");
	fake_put("mail ok@example.test", "ok-pw", 5U);

	memset(mailer, 0, sizeof(*mailer));
	(void)ml_view_init(&mailer->view);
	mailer->view.account = selected;
	mailer->app = &mock_app_handle;
	ml_servers_start(mailer);
	explicit_bzero(accounts, sizeof(accounts));
}

/* Delivers one account's refreshed result. */
static void
main_refreshed(
	struct ml_window *mailer,
	int account)
{
	struct ml_result result;

	memset(&result, 0, sizeof(result));
	result.kind = ML_RESULT_REFRESHED;
	result.account = account;
	mock_push_result(&result);
	ml_results(mailer);
}

/* Delivers one account's failure, of the SMTP server or of the IMAP one. */
static void
main_failed(
	struct ml_window *mailer,
	int account,
	int smtp,
	const char *words)
{
	struct ml_result result;

	memset(&result, 0, sizeof(result));
	result.kind = ML_RESULT_FAILED;
	result.account = account;
	result.smtp = smtp;
	result.error = ENOENT;
	(void)snprintf(result.text, sizeof(result.text), "%s", words);
	mock_push_result(&result);
	ml_results(mailer);
}

/* Whether the status line says exactly the words. */
static int
main_status_is(
	const struct ml_window *mailer,
	const char *words)
{
	return strcmp(mailer->view.status, words) == 0;
}

/* Whether the status line says "Updated HH:MM". */
static int
main_status_updated(
	const struct ml_window *mailer)
{
	int hour;
	int minute;
	int end;
	int read;

	end = 0;
	read = sscanf(mailer->view.status, "Updated %2d:%2d%n", &hour, &minute, &end);
	return read == 2 && end == 13 && mailer->view.status[13] == '\0';
}

/* The selected account's password words stay; another account's selection shows the time. */
static void
scenario_main_status_selected(
	const char *dir)
{
	struct ml_window mailer;

	main_lacking_start(&mailer, dir, 0, 0);
	main_refreshed(&mailer, 1);
	test_check(main_status_is(&mailer, EMPTY_WORDS), "selected lacking account keeps its words");

	mailer.view.account = 1;
	ml_status_show(&mailer);
	test_check(main_status_updated(&mailer), "another selection shows the time");
	mailer.view.account = 0;
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, EMPTY_WORDS), "selecting back shows the words");
	ml_store_release();
}

/* At the start the lacking account is named even when another is selected, until the work says more. */
static void
scenario_main_status_first(
	const char *dir)
{
	struct ml_window mailer;

	main_lacking_start(&mailer, dir, 0, 1);
	test_check(main_status_is(&mailer, EMPTY_WORDS), "the start names the lacking account");
	main_refreshed(&mailer, 1);
	test_check(main_status_updated(&mailer), "then the time is shown");
	ml_store_release();
}

/* Failed retries of an unread password do not take the time back off the line. */
static void
scenario_main_status_retry(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config accounts[2];
	char cfg_dir[ML_PATH_MAX];
	char time_words[ML_TEXT_MAX];
	int round;

	mock_main_reset();
	test_check(setenv("HOME", dir, 1) == 0, "status retry set HOME");
	test_check(ml_config_folder(cfg_dir, sizeof(cfg_dir)) == 0, "status retry config folder");
	make_account(&accounts[0], "Shut", "shut@example.test", "");
	make_account(&accounts[1], "Ok", "ok@example.test", "");
	test_check(write_conf_only(cfg_dir, accounts, 2U) == 0, "status retry write conf");
	fake_put("mail ok@example.test", "ok-pw", 5U);
	fake_load_script.count = 2;
	fake_load_script.errors[0] = EACCES;
	fake_load_script.errors[1] = -1;
	fake_load_script.sticky_error = EACCES;

	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	mailer.view.account = 1;
	mailer.app = &mock_app_handle;
	ml_servers_start(&mailer);
	test_check(main_status_is(&mailer, "shut@example.test: the saved password could not be read. Mail will try again."),
		   "status retry start names the account");
	main_refreshed(&mailer, 1);
	test_check(main_status_updated(&mailer), "status retry shows the time");
	(void)snprintf(time_words, sizeof(time_words), "%s", mailer.view.status);

	for (round = 0; round < 2; round++) {
		mock_now_us += ML_PASSWORD_RETRY_NEXT_US;
		(void)ml_retry_passwords(&mailer, NULL);
		ml_status_show(&mailer);
		test_check(main_status_is(&mailer, time_words), "a failed retry leaves the time");
		test_check(mailer.password_retry_at == mock_now_us + ML_PASSWORD_RETRY_NEXT_US, "a failed retry schedules the next");
	}

	explicit_bzero(accounts, sizeof(accounts));
	ml_store_release();
}

/* Adds an account to the store with no password, unread or confirmed absent. */
static void
main_lacking_add(
	const char *address,
	int unread)
{
	struct ml_account_config account;
	int index;

	make_account(&account, "Lacking", address, "");
	account.password_unread = unread;
	index = ml_store_add_account(&account);
	test_check(index >= 0, "lacking add");
}

/* The four forms of the words, a mix of both kinds, and an address of the longest length. */
static void
scenario_main_status_words(
	const char *dir)
{
	struct ml_window mailer;
	struct ml_account_config account;
	char address[ML_TEXT_MAX];
	char words[ML_TEXT_MAX];

	UNUSED_PARAMETER(dir);
	mock_main_reset();
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	make_account(&account, "Ok", "ok@example.test", "ok-pw");
	test_check(ml_store_add_account(&account) == 0, "words add ok");
	main_lacking_add("u1@example.test", 1);
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, "u1@example.test: the saved password could not be read. Mail will try again."),
		   "one unread");
	main_lacking_add("u2@example.test", 1);
	main_lacking_add("u3@example.test", 1);
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer,
		   "u1@example.test and 2 more: the saved passwords could not be read. Mail will try again."),
		   "three unread");
	ml_store_release();

	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	test_check(ml_store_add_account(&account) == 0, "words add ok again");
	main_lacking_add("m1@example.test", 0);
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, "m1@example.test: no saved password. Enter it in Edit Account."), "one missing");
	main_lacking_add("m2@example.test", 0);
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer,
		   "m1@example.test and 1 more: no saved passwords. Enter them in Edit Account."), "two missing");

	/* Both kinds: the unread ones alone are told, but a selected missing account is told first. */
	main_lacking_add("u1@example.test", 1);
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, "u1@example.test: the saved password could not be read. Mail will try again."),
		   "a mix tells the unread ones");
	mailer.view.account = 2;
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer,
		   "m2@example.test and 1 more: no saved passwords. Enter them in Edit Account."), "a selected missing account first");
	ml_store_release();

	/* The longest address is cut and the words end. */
	memset(&mailer, 0, sizeof(mailer));
	(void)ml_view_init(&mailer.view);
	memset(address, 'a', sizeof(address) - 1U);
	address[200] = '@';
	address[sizeof(address) - 1U] = '\0';
	main_lacking_add(address, 0);
	ml_status_show(&mailer);
	(void)snprintf(words, sizeof(words), "%.150s: no saved password. Enter it in Edit Account.", address);
	test_check(main_status_is(&mailer, words), "the longest address is cut");
	test_check(strlen(mailer.view.status) < sizeof(mailer.view.status), "the cut words end");
	explicit_bzero(&account, sizeof(account));
	ml_store_release();
}

/* The form keeps its own words; once it is closed the line says what the rules say. */
static void
scenario_main_status_form(
	const char *dir)
{
	struct ml_window mailer;

	main_lacking_start(&mailer, dir, 0, 0);
	mailer.view.adding = 1;
	mailer.view.status[0] = '\0';
	ml_status_set(&mailer, "Checking the account...");
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, "Checking the account..."), "the form keeps its words");

	mailer.view.adding = 0;
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, EMPTY_WORDS), "closed, the selected lacking account is told");
	mailer.view.account = 1;
	ml_status_show(&mailer);
	test_check(main_status_is(&mailer, "Checking the account..."), "closed, another shows the last words");
	ml_store_release();
}

/*
 * The thread's failure for the lacking account does not take the selected
 * account's time off the line, at the start and after Get Mail; a failure
 * of the SMTP server is still told.
 */
static void
scenario_main_status_failed(
	const char *dir)
{
	struct ml_window mailer;
	char time_words[ML_TEXT_MAX];

	main_lacking_start(&mailer, dir, 1, 0);
	main_refreshed(&mailer, 0);
	test_check(main_status_updated(&mailer), "failed: the start shows the time");
	(void)snprintf(time_words, sizeof(time_words), "%s", mailer.view.status);
	main_failed(&mailer, 1, 0, SYNC_MISSING_WORDS);
	test_check(main_status_is(&mailer, time_words), "failed: the lacking account leaves the time");

	ml_refresh_all(&mailer);
	main_refreshed(&mailer, 0);
	(void)snprintf(time_words, sizeof(time_words), "%s", mailer.view.status);
	main_failed(&mailer, 1, 0, SYNC_MISSING_WORDS);
	test_check(main_status_updated(&mailer) && main_status_is(&mailer, time_words), "failed: Get Mail keeps the time");

	ml_refresh_all(&mailer);
	main_failed(&mailer, 1, 0, SYNC_MISSING_WORDS);
	main_refreshed(&mailer, 0);
	test_check(main_status_updated(&mailer), "failed: the other order shows the time");

	main_failed(&mailer, 1, 1, "The message was not sent.");
	test_check(main_status_is(&mailer, "The message was not sent."), "failed: an SMTP failure is told");
	ml_store_release();
}

/*
 * The menu has Add Account alone, which is the view's (its page offers the
 * services).  The window's action for the online accounts, which the status
 * line asks, opens Settings on their page.
 */
static void
scenario_main_online_account(void)
{
	static struct ml_window mailer;
	const struct kl_menu_entry *online;
	const struct kl_menu_entry *manual;
	size_t index;

	mock_main_reset();
	memset(&mailer, 0, sizeof(mailer));
	mailer.app = &mock_app_handle;
	mailer.window = &mock_window_handle;

	/* One entry adds an account. */
	online = NULL;
	manual = NULL;
	for (index = 0U; index < sizeof(ml_menu) / sizeof(ml_menu[0]); index++) {
		if (strcmp(ml_menu[index].label, "Add Online Account") == 0)
			online = &ml_menu[index];
		if (strcmp(ml_menu[index].label, "Add Account") == 0)
			manual = &ml_menu[index];
	}
	test_check(online == NULL && manual != NULL, "online: the menu has Add Account alone");
	if (manual == NULL)
		return;

	/* The online accounts' action launches Settings from this window, and the view hears nothing. */
	ml_action(&mailer, ML_ACTION_ONLINE_ACCOUNT);
	test_check(mock_launch_calls == 1U && strcmp(mock_launched, "/usr/bin/settings cloud") == 0, "online: Settings opens on the accounts' page");
	test_check(mock_launch_from == &mock_window_handle, "online: the launch is from the window");
	test_check(mock_view_action == 0U && mailer.view.notice[0] == '\0', "online: the view hears nothing");

	/* A launch that fails is told. */
	mock_launch_error = ENOENT;
	ml_action(&mailer, ML_ACTION_ONLINE_ACCOUNT);
	test_check(main_notice_is(&mailer, "Settings could not be opened."), "online: a failure is told");

	/* The other one goes to the view as before. */
	ml_action(&mailer, manual->action);
	test_check(mock_view_action == ML_ACTION_ADD_ACCOUNT && mock_launch_calls == 2U, "online: Add Account stays the view's");
	ml_store_release();
}

/* Dispatches one main.c scenario by name. */
int
main(
	int argc,
	char **argv)
{
	const char *dir;
	const char *name;

	/* Expects working directory and scenario name. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s DIR SCENARIO\n", argv[0]);
		return 2;
	}

	dir = argv[1];
	name = argv[2];
	if (strcmp(name, "main-signed-in-save-fail") == 0)
		scenario_main_signed_in_save_fail(dir);
	else if (strcmp(name, "main-edited-save-fail") == 0)
		scenario_main_edited_save_fail(dir);
	else if (strcmp(name, "main-remove-erase-fail") == 0)
		scenario_main_remove_erase_fail(dir);
	else if (strcmp(name, "main-missing-password-status") == 0)
		scenario_main_missing_password_status(dir);
	else if (strcmp(name, "main-unread-auto-retry") == 0)
		scenario_main_unread_auto_retry(dir);
	else if (strcmp(name, "main-refresh-uses-job-password") == 0)
		scenario_main_refresh_uses_job_password(dir);
	else if (strcmp(name, "main-retry-queue-fail") == 0)
		scenario_main_retry_queue_fail(dir);
	else if (strcmp(name, "main-remove-save-fail") == 0)
		scenario_main_remove_save_fail(dir);
	else if (strcmp(name, "main-forget-after-save") == 0)
		scenario_main_forget_after_save(dir);
	else if (strcmp(name, "main-forget-address-used") == 0)
		scenario_main_forget_address_used(dir);
	else if (strcmp(name, "main-settings-save-fail") == 0)
		scenario_main_settings_save_fail(dir);
	else if (strcmp(name, "main-status-selected") == 0)
		scenario_main_status_selected(dir);
	else if (strcmp(name, "main-status-first") == 0)
		scenario_main_status_first(dir);
	else if (strcmp(name, "main-status-retry") == 0)
		scenario_main_status_retry(dir);
	else if (strcmp(name, "main-status-words") == 0)
		scenario_main_status_words(dir);
	else if (strcmp(name, "main-status-form") == 0)
		scenario_main_status_form(dir);
	else if (strcmp(name, "main-status-failed") == 0)
		scenario_main_status_failed(dir);
	else if (strcmp(name, "main-online-account") == 0)
		scenario_main_online_account();
	else {
		fprintf(stderr, "unknown main scenario: %s\n", name);
		return 2;
	}

	if (test_failures != 0) {
		printf("%s: FAIL (%d)\n", name, test_failures);
		return 1;
	}

	printf("%s: PASS\n", name);
	return 0;
}

#endif /* TEST_MODE_* */
