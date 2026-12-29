/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for userland/desktop/dispsink/identity.c backed by
 * libkeiland's settings-cache.c, settings-app.c, and settings-keys.c.
 *
 * Verifies persistence of the 16-byte peer identifier across calls in an
 * isolated HOME, regeneration and persistence when dispsink.conf holds a
 * malformed value (31 digits, non-hex 'g', empty, 33 digits, uppercase),
 * fallback to an ephemeral identifier when HOME is unwritable or unset,
 * EIO propagation without a fixed fallback when RAND_bytes fails, and
 * EINVAL for a NULL output pointer.
 *
 *     dispsink-identity-host-test BASE_DIR
 */

#include "userland/desktop/dispsink/identity.h"
#include "userland/desktop/libkeiland/settings-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Marks parameters unused by the Wayland-free host settings adapter. */
#define UNUSED_PARAMETER(name) ((void)(name))

/*
 * Wayland-free host kl_settings instance using settings-cache.c and
 * settings-app.c while honoring HOME strictly without falling back to the
 * host account database.
 */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/* Counts checks executed and failures recorded by this test binary. */
static unsigned test_checks;
static unsigned test_failures;

/* Forces wrapped RAND_bytes to fail when nonzero. */
static int test_fail_rand;

extern int __real_RAND_bytes(unsigned char *buf, int num);
int __wrap_RAND_bytes(unsigned char *buf, int num);

static void check(const char *label, int condition);
static void format_hex(const uint8_t id[NETDISP_DEVICE_ID_LEN], char out[33]);
static int write_file(const char *path, const char *content);
static int read_file(const char *path, char *buf, size_t cap);
static void make_conf_path(const char *home, char *path, size_t cap);
static void make_conf_dirs(const char *home);
static void test_stable_persistence(const char *base_dir);
static void test_corrupt_value(const char *base_dir, const char *tag, const char *raw_value);
static void test_unwritable_home(const char *base_dir);
static void test_missing_home(void);
static void test_rand_failure_and_null(const char *base_dir);

/*
 * Intercepts RAND_bytes so the error path can be exercised deterministically.
 */
int
__wrap_RAND_bytes(
	unsigned char *buf,
	int num)
{
	int status;

	/* Simulates RNG failure when requested by the test. */
	if (test_fail_rand != 0)
		return 0;

	/* Delegates to the real libcrypto random byte generator. */
	status = __real_RAND_bytes(buf, num);

	/* Reports the real generator's status. */
	return status;
}

/*
 * Opens the Wayland-free host settings store for app under HOME.
 */
struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	struct kl_settings *settings;
	const char *home;
	int error;

	UNUSED_PARAMETER(display);

	/* Allocates the host settings record. */
	settings = calloc(1U, sizeof(*settings));
	if (settings == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Initializes the cache and loads app.conf only when HOME is absolute. */
	settings_cache_init(&settings->cache);
	settings->next_request = 1U;
	home = getenv("HOME");
	if (app != NULL && home != NULL && home[0] == '/') {
		error = settings_app_open(&settings->app, app, home);
		if (error == 0)
			settings_app_load(&settings->app, &settings->cache);
	}

	settings_cache_settle(&settings->cache);

	/* Succeeded: host settings store is open. */
	return settings;
}

/*
 * Closes the Wayland-free host settings store.
 */
void
kl_settings_close(
	struct kl_settings *settings)
{
	/* Frees the record when non-NULL. */
	free(settings);
}

/*
 * Reads a key from the Wayland-free host settings store.
 */
int
kl_settings_get(
	const struct kl_settings *settings,
	const char *key,
	char *value,
	size_t size,
	unsigned *flags)
{
	const struct kl_settings_key *found;
	int error;

	/* Rejects keys absent from the desktop settings table. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;

	/* Rejects application keys when no application file was opened. */
	if (found->resolver == KL_SETTINGS_RESOLVER_APP && !settings->app.used)
		return ENOTSUP;

	/* Reads the cached value. */
	error = settings_cache_get(&settings->cache, key, value, size, flags);
	if (error != 0)
		return error;

	/* Succeeded: copied the cached value. */
	return 0;
}

/*
 * Writes a key into the Wayland-free host settings store.
 */
int
kl_settings_set(
	struct kl_settings *settings,
	const char *key,
	const char *value,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	uint32_t number;
	int error;

	/* Rejects keys absent from the desktop settings table. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;

	/* Validates the value against the key's schema. */
	error = kl_settings_key_check(found, value);
	if (error != 0)
		return error;

	/* Persists application keys to the configuration file. */
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		if (!settings->app.used)
			return ENOTSUP;

		error = settings_app_write(&settings->app, key, value);
		if (error != 0)
			return error;
	}

	/* Updates the in-memory cache and records the request number. */
	settings_cache_set(&settings->cache, key, value, 0U, 1U);
	number = settings->next_request;
	settings->next_request++;
	settings_cache_result(&settings->cache, number, 0);
	if (request != NULL)
		*request = number;

	/* Succeeded: value stored and persisted. */
	return 0;
}

/*
 * Runs all persistent identity host test cases under argv[1].
 */
int
main(
	int argc,
	char **argv)
{
	const char *base_dir;

	/* Requires an isolated absolute base directory from the test runner. */
	if (argc != 2 || argv[1][0] != '/') {
		fprintf(stderr, "usage: dispsink-identity-host-test BASE_DIR\n");
		return 2;
	}

	base_dir = argv[1];

	/* Runs every identity test case in its own isolated home directory. */
	test_stable_persistence(base_dir);
	test_corrupt_value(base_dir, "short31", "0123456789abcdef0123456789abcde");
	test_corrupt_value(base_dir, "nonhex", "0123456789abcdef0123456789abcdeg");
	test_corrupt_value(base_dir, "empty", "");
	test_corrupt_value(base_dir, "long33", "0123456789abcdef0123456789abcdef0");
	test_corrupt_value(base_dir, "upper", "0123456789ABCDEF0123456789ABCDEF");
	test_unwritable_home(base_dir);
	test_missing_home();
	test_rand_failure_and_null(base_dir);

	/* Reports summary counts and final PASS/FAIL line. */
	printf("dispsink-identity-host-test: %u checks, %u failures\n",
	       test_checks,
	       test_failures);
	if (test_failures != 0U) {
		printf("dispsink-identity-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("dispsink-identity-host-test: PASS\n");
	return 0;
}

/* Records one test assertion outcome. */
static void
check(
	const char *label,
	int condition)
{
	/* Counts every check and logs failures immediately. */
	test_checks++;
	if (!condition) {
		test_failures++;
		printf("FAIL: %s\n", label);
	}
}

/* Formats a 16-byte identifier into 32 lowercase hexadecimal digits. */
static void
format_hex(
	const uint8_t id[NETDISP_DEVICE_ID_LEN],
	char out[33])
{
	static const char digits[] = "0123456789abcdef";
	size_t i;

	/* Encodes each byte as two lowercase hex digits. */
	for (i = 0U; i < NETDISP_DEVICE_ID_LEN; i++) {
		out[i * 2U] = digits[(id[i] >> 4) & 0x0FU];
		out[i * 2U + 1U] = digits[id[i] & 0x0FU];
	}

	/* Terminates the formatted string. */
	out[32] = '\0';
}

/* Writes a text string to a file; returns 0 on success. */
static int
write_file(
	const char *path,
	const char *content)
{
	FILE *f;
	size_t len;
	size_t written;

	/* Opens the target file for writing. */
	f = fopen(path, "wb");
	if (f == NULL)
		return -1;

	/* Writes the entire string. */
	len = strlen(content);
	written = fwrite(content, 1U, len, f);
	if (fclose(f) != 0 || written != len)
		return -1;

	/* Succeeded: file written. */
	return 0;
}

/* Reads a file into buf as a NUL-terminated string; returns 0 on success. */
static int
read_file(
	const char *path,
	char *buf,
	size_t cap)
{
	FILE *f;
	size_t got;

	/* Opens the file for reading. */
	f = fopen(path, "rb");
	if (f == NULL)
		return -1;

	/* Reads up to cap - 1 bytes and terminates with NUL. */
	got = fread(buf, 1U, cap - 1U, f);
	buf[got] = '\0';
	(void)fclose(f);

	/* Succeeded: file contents copied. */
	return 0;
}

/* Formats ~/.config/keiland/dispsink.conf under home. */
static void
make_conf_path(
	const char *home,
	char *path,
	size_t cap)
{
	/* Builds the settings file path. */
	(void)snprintf(path, cap, "%s/.config/keiland/dispsink.conf", home);
}

/* Creates home, home/.config, and home/.config/keiland. */
static void
make_conf_dirs(
	const char *home)
{
	char dir[1024];

	/* Ensures the home and keiland config directory hierarchy exist. */
	(void)mkdir(home, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config", home);
	(void)mkdir(dir, 0700);
	(void)snprintf(dir, sizeof(dir), "%s/.config/keiland", home);
	(void)mkdir(dir, 0700);
}

/* Verifies that two calls in a fresh HOME produce and persist the same ID. */
static void
test_stable_persistence(
	const char *base_dir)
{
	char home[512];
	char conf_path[1024];
	char text[512];
	char expected_line[64];
	char hex1[33];
	uint8_t id1[NETDISP_DEVICE_ID_LEN];
	uint8_t id2[NETDISP_DEVICE_ID_LEN];
	int rc;

	/* Creates an empty temporary HOME directory. */
	(void)snprintf(home, sizeof(home), "%s/stable", base_dir);
	(void)mkdir(home, 0700);
	(void)setenv("HOME", home, 1);

	/* First call creates and saves a new identifier. */
	memset(id1, 0, sizeof(id1));
	rc = dispsink_identity(id1);
	check("stable: first call returns 0", rc == 0);

	/* Second call loads the exact same identifier from dispsink.conf. */
	memset(id2, 0, sizeof(id2));
	rc = dispsink_identity(id2);
	check("stable: second call returns 0", rc == 0);
	check("stable: two calls return identical bytes",
	      memcmp(id1, id2, NETDISP_DEVICE_ID_LEN) == 0);

	/* Confirms the saved file contains device_id=<32 lowercase hex digits>. */
	make_conf_path(home, conf_path, sizeof(conf_path));
	rc = read_file(conf_path, text, sizeof(text));
	check("stable: dispsink.conf exists and is readable", rc == 0);
	format_hex(id1, hex1);
	(void)snprintf(expected_line, sizeof(expected_line), "device_id=%s\n", hex1);
	check("stable: dispsink.conf holds exact device_id line",
	      rc == 0 && strcmp(text, expected_line) == 0);
}

/* Verifies that a corrupt stored device_id is replaced, persisted, and reused. */
static void
test_corrupt_value(
	const char *base_dir,
	const char *tag,
	const char *raw_value)
{
	char home[512];
	char conf_path[1024];
	char initial[512];
	char saved[512];
	char expected_line[64];
	char hex1[33];
	char label[128];
	uint8_t id1[NETDISP_DEVICE_ID_LEN];
	uint8_t id2[NETDISP_DEVICE_ID_LEN];
	int rc;

	/* Prepares an isolated HOME containing the corrupt dispsink.conf value. */
	(void)snprintf(home, sizeof(home), "%s/corrupt-%s", base_dir, tag);
	make_conf_dirs(home);
	make_conf_path(home, conf_path, sizeof(conf_path));
	(void)snprintf(initial, sizeof(initial), "device_id=%s\n", raw_value);
	rc = write_file(conf_path, initial);
	(void)snprintf(label, sizeof(label), "corrupt(%s): seed file written", tag);
	check(label, rc == 0);
	(void)setenv("HOME", home, 1);

	/* First call must regenerate and persist a valid 32-digit lowercase hex ID. */
	rc = dispsink_identity(id1);
	(void)snprintf(label, sizeof(label), "corrupt(%s): first call returns 0", tag);
	check(label, rc == 0);

	/* Confirms the saved file now contains the newly generated ID. */
	format_hex(id1, hex1);
	(void)snprintf(expected_line, sizeof(expected_line), "device_id=%s\n", hex1);
	rc = read_file(conf_path, saved, sizeof(saved));
	(void)snprintf(label, sizeof(label), "corrupt(%s): regenerated ID persisted", tag);
	check(label, rc == 0 && strcmp(saved, expected_line) == 0);

	/* Second call must return the same regenerated ID. */
	rc = dispsink_identity(id2);
	(void)snprintf(label, sizeof(label), "corrupt(%s): second call matches persisted ID", tag);
	check(label, rc == 0 && memcmp(id1, id2, NETDISP_DEVICE_ID_LEN) == 0);
}

/* Verifies that unwritable HOME directories still return 0 with an ephemeral ID. */
static void
test_unwritable_home(
	const char *base_dir)
{
	char ro_home[512];
	char blocker_home[512];
	char blocker_path[1024];
	uint8_t id1[NETDISP_DEVICE_ID_LEN];
	uint8_t id2[NETDISP_DEVICE_ID_LEN];
	int rc;

	/* Tests a read-only HOME directory (mode 0500). */
	(void)snprintf(ro_home, sizeof(ro_home), "%s/readonly", base_dir);
	(void)mkdir(ro_home, 0700);
	(void)chmod(ro_home, 0500);
	(void)setenv("HOME", ro_home, 1);

	rc = dispsink_identity(id1);
	check("unwritable(chmod 0500): returns 0", rc == 0);

	/* Restores directory permissions so later cleanup does not hit EACCES. */
	(void)chmod(ro_home, 0700);

	/* Tests a HOME where .config is a regular file so dispsink.conf cannot be created. */
	(void)snprintf(blocker_home, sizeof(blocker_home), "%s/blocked", base_dir);
	(void)mkdir(blocker_home, 0700);
	(void)snprintf(blocker_path, sizeof(blocker_path), "%s/.config", blocker_home);
	rc = write_file(blocker_path, "not-a-directory\n");
	check("unwritable(file .config): blocker created", rc == 0);
	(void)setenv("HOME", blocker_home, 1);

	rc = dispsink_identity(id1);
	check("unwritable(file .config): first call returns 0", rc == 0);
	rc = dispsink_identity(id2);
	check("unwritable(file .config): second call returns 0", rc == 0);
	check("unwritable(file .config): ephemeral IDs differ when not saved",
	      memcmp(id1, id2, NETDISP_DEVICE_ID_LEN) != 0);
}

/* Verifies that an unset HOME returns 0 with an ephemeral identifier. */
static void
test_missing_home(void)
{
	uint8_t id1[NETDISP_DEVICE_ID_LEN];
	uint8_t id2[NETDISP_DEVICE_ID_LEN];
	int rc;

	/* Clears HOME so no application settings file can be opened. */
	(void)unsetenv("HOME");

	rc = dispsink_identity(id1);
	check("missing-home: first call returns 0", rc == 0);
	rc = dispsink_identity(id2);
	check("missing-home: second call returns 0", rc == 0);
	check("missing-home: ephemeral IDs differ without persistence",
	      memcmp(id1, id2, NETDISP_DEVICE_ID_LEN) != 0);
}

/* Verifies EIO without a 0x42 fallback on RNG failure, and EINVAL on NULL output. */
static void
test_rand_failure_and_null(
	const char *base_dir)
{
	char home[512];
	uint8_t sentinel[NETDISP_DEVICE_ID_LEN];
	uint8_t id[NETDISP_DEVICE_ID_LEN];
	int rc;

	/* Checks NULL output pointer rejection. */
	rc = dispsink_identity(NULL);
	check("null-output: returns EINVAL", rc == EINVAL);

	/* Prepares a fresh HOME with no stored ID and forces RAND_bytes to fail. */
	(void)snprintf(home, sizeof(home), "%s/randfail", base_dir);
	(void)mkdir(home, 0700);
	(void)setenv("HOME", home, 1);
	memset(sentinel, 0xA5, sizeof(sentinel));
	memcpy(id, sentinel, sizeof(id));

	test_fail_rand = 1;
	rc = dispsink_identity(id);
	test_fail_rand = 0;

	check("rand-fail: returns EIO", rc == EIO);
	check("rand-fail: leaves output untouched (no 0x42 fallback)",
	      memcmp(id, sentinel, NETDISP_DEVICE_ID_LEN) == 0);
}
