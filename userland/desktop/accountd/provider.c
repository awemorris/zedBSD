/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading the local client identifiers from account-providers.conf
 * (provider.h, account-providers.conf(5)) and looking up providers in the
 * compiled-in table.
 *
 * Only ASCII letters, digits and "-._~" up to 256 bytes are accepted as
 * values; any other value is treated as absent and logged once without
 * printing the value itself.
 */

#include "provider.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#include <keiland/keiland_online_account.h>

/* Room for one configuration line: key, '=', value up to 256 bytes, and line ending. */
#define AC_CONF_LINE_MAX	512U

/*
 * The path of the providers' setting file for this process.  Set once in main
 * before the store and network processes are forked; NULL means the default
 * AC_PROVIDERS_CONF.
 */
static const char *providers_conf_path;

static int value_valid(const char *text, size_t length);
static int read_line(FILE *file, char *buffer, size_t size, int *truncated);
static void parse_entry(const char *path, const char *line, int truncated, const char *id_key, const char *secret_key, struct ac_client *client);

/*
 * Sets the path of the providers' setting file for the daemon and its workers.
 */
void
ac_providers_set_path(
	const char *path)
{
	/* Stores the override path, or keeps NULL for the default path. */
	providers_conf_path = path;
}

/*
 * Returns the path of the providers' setting file.
 */
const char *
ac_providers_path(
	void)
{
	/* Uses the command-line override when one was given. */
	if (providers_conf_path != NULL && providers_conf_path[0] != '\0')
		return providers_conf_path;

	/* Succeeded: the default system path. */
	return AC_PROVIDERS_CONF;
}

/*
 * Looks up a service in the compiled-in provider table.
 *
 * Returns the matching provider row, or NULL when the service is not in the
 * table.
 */
const struct ac_provider *
ac_provider_find(
	unsigned service)
{
	unsigned index;

	/* Walks the constant provider table. */
	for (index = 0; index < ac_provider_count; index++) {
		if (ac_providers[index].service == service)
			return &ac_providers[index];
	}

	/* Reports that the service is not in the table. */
	return NULL;
}

/*
 * Reads the client identifier and optional client secret for one service from
 * the setting file.
 *
 * Returns 0 when a valid client identifier is found, ENOENT when the file or
 * identifier is absent or empty (not set up), or another errno on I/O failure.
 */
int
ac_client_read(
	const char *path,
	unsigned service,
	struct ac_client *client)
{
	char line[AC_CONF_LINE_MAX];
	const char *effective_path;
	const char *id_key;
	const char *secret_key;
	FILE *file;
	int truncated;
	int status;
	int error;

	/* Refuses a missing output structure. */
	if (client == NULL)
		return EINVAL;

	/* Clears the output before inspecting the file. */
	memset(client, 0, sizeof(*client));

	/* Chooses the keys belonging to the service. */
	id_key = NULL;
	secret_key = NULL;
	if (service == KL_ONLINE_SERVICE_MICROSOFT_WORK ||
	    service == KL_ONLINE_SERVICE_MICROSOFT_PERSONAL) {
		id_key = "microsoft.client_id";
	} else if (service == KL_ONLINE_SERVICE_GOOGLE) {
		id_key = "google.client_id";
		secret_key = "google.client_secret";
	} else {
		return ENOENT;
	}

	/* Resolves the setting file path. */
	effective_path = path;
	if (effective_path == NULL || effective_path[0] == '\0')
		effective_path = ac_providers_path();

	/* Opens the setting file; a missing file means no service is configured. */
	file = fopen(effective_path, "r");
	if (file == NULL) {
		error = errno;
		if (error == ENOENT)
			return ENOENT;
		syslog(LOG_WARNING, "could not open %s: %s", effective_path, strerror(error));
		return error;
	}

	/* Reads every line and extracts the matching keys. */
	error = 0;
	for (;;) {
		status = read_line(file, line, sizeof(line), &truncated);
		if (status < 0) {
			error = EIO;
			break;
		}
		if (status == 0)
			break;
		parse_entry(effective_path, line, truncated, id_key, secret_key, client);
	}

	/* Wipes the line buffer and closes the file. */
	pk_crypto_wipe(line, sizeof(line));
	(void)fclose(file);

	/* Discards partial values on read failure. */
	if (error != 0) {
		pk_crypto_wipe(client, sizeof(*client));
		return error;
	}

	/* Reports that the service has no configured client identifier. */
	if (client->id[0] == '\0') {
		pk_crypto_wipe(client, sizeof(*client));
		return ENOENT;
	}

	/* Succeeded: the client settings are ready. */
	return 0;
}

/* Checks that a setting value is within 256 bytes and uses only ASCII letters, digits and "-._~". */
static int
value_valid(
	const char *text,
	size_t length)
{
	size_t index;
	unsigned char byte;

	/* Rejects values longer than the configured limit. */
	if (length > AC_CLIENT_VALUE_MAX)
		return 0;

	/* Accepts only unreserved ASCII characters. */
	for (index = 0; index < length; index++) {
		byte = (unsigned char)text[index];
		if (byte >= 'A' && byte <= 'Z')
			continue;
		if (byte >= 'a' && byte <= 'z')
			continue;
		if (byte >= '0' && byte <= '9')
			continue;
		if (byte == '-' || byte == '.' || byte == '_' || byte == '~')
			continue;
		return 0;
	}

	/* Succeeded: every byte is allowed. */
	return 1;
}

/* Reads one complete physical line into buffer, discarding overflow past size - 1; 1 read, 0 EOF, -1 error. */
static int
read_line(
	FILE *file,
	char *buffer,
	size_t size,
	int *truncated)
{
	size_t length;
	int ch;
	int failed;

	/* Reads until newline or EOF while keeping track of truncation. */
	length = 0;
	*truncated = 0;
	for (;;) {
		ch = fgetc(file);
		if (ch == EOF) {
			/* Distinguishes a read error from the ordinary end of the file. */
			failed = ferror(file);
			if (failed != 0)
				return -1;
			if (length == 0)
				return 0;
			break;
		}
		if (ch == '\n')
			break;
		if (ch == '\0') {
			/* Embedded NUL marks the line invalid so it is never accepted. */
			*truncated = 1;
			continue;
		}
		if (length + 1U < size) {
			buffer[length] = (char)ch;
			length++;
		} else {
			*truncated = 1;
		}
	}

	/* Strips a trailing carriage return when present. */
	if (*truncated == 0 && length > 0 && buffer[length - 1U] == '\r')
		length--;
	buffer[length] = '\0';

	/* Succeeded: one line was read. */
	return 1;
}

/* Applies one line from the setting file to client when its key matches id_key or secret_key. */
static void
parse_entry(
	const char *path,
	const char *line,
	int truncated,
	const char *id_key,
	const char *secret_key,
	struct ac_client *client)
{
	const char *equals;
	const char *value;
	size_t key_length;
	size_t id_key_length;
	size_t secret_key_length;
	size_t value_length;
	char *target;
	const char *matched_key;
	int differs;
	int valid;

	/* Skips blank lines and comments. */
	if (line[0] == '\0' || line[0] == '#')
		return;

	/* Finds the separator between key and value. */
	equals = strchr(line, '=');
	if (equals == NULL)
		return;
	key_length = (size_t)(equals - line);
	value = equals + 1;

	/* Identifies whether the key belongs to the requested service. */
	target = NULL;
	matched_key = NULL;
	id_key_length = strlen(id_key);
	if (key_length == id_key_length) {
		differs = memcmp(line, id_key, key_length);
		if (differs == 0) {
			target = client->id;
			matched_key = id_key;
		}
	}
	if (target == NULL && secret_key != NULL) {
		secret_key_length = strlen(secret_key);
		if (key_length == secret_key_length) {
			differs = memcmp(line, secret_key, key_length);
			if (differs == 0) {
				target = client->secret;
				matched_key = secret_key;
			}
		}
	}
	if (target == NULL)
		return;

	/* Clears any earlier value for the key. */
	pk_crypto_wipe(target, AC_CLIENT_VALUE_MAX + 1U);

	/* An empty value means unconfigured and is not an error. */
	value_length = strlen(value);
	if (truncated == 0 && value_length == 0)
		return;

	/* Rejects overlong or illegal values and logs only the file and key name. */
	valid = 0;
	if (truncated == 0)
		valid = value_valid(value, value_length);
	if (valid == 0) {
		syslog(LOG_WARNING, "%s: ignoring invalid %s", path, matched_key);
		return;
	}

	/* Stores the validated setting value. */
	memcpy(target, value, value_length + 1U);
}
