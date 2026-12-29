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

/* Optional Microsoft Graph URI prefix ignored when comparing scope names. */
#define AC_MS_GRAPH_PREFIX	"https://graph.microsoft.com/"

static int ascii_lower(int ch);
static void strip_graph_prefix(const char **text, size_t *length);
static int scope_token_equal(const char *left, size_t left_length, const char *right, size_t right_length);
static int scopes_have_token(const char *scopes, const char *token, size_t token_length);
static int scopes_cover_use(const char *scopes, const char *required);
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
 * Computes the bitmask of KL_ONLINE_USE_* uses whose required scopes are all
 * present in scopes for provider.
 *
 * Comparisons are ASCII case-insensitive and ignore an optional
 * "https://graph.microsoft.com/" prefix so short and fully qualified
 * Microsoft Graph scopes match equivalently.
 */
unsigned
ac_uses_of_scopes(
	const struct ac_provider *provider,
	const char *scopes)
{
	unsigned uses;
	int covered;

	/* Without a provider or scope list no use is covered. */
	if (provider == NULL || scopes == NULL || scopes[0] == '\0')
		return 0U;

	/* Checks each use independently against the provider's required scope set. */
	uses = 0U;
	covered = scopes_cover_use(scopes, provider->scope_mail);
	if (covered != 0)
		uses |= KL_ONLINE_USE_MAIL;
	covered = scopes_cover_use(scopes, provider->scope_calendar);
	if (covered != 0)
		uses |= KL_ONLINE_USE_CALENDAR;
	covered = scopes_cover_use(scopes, provider->scope_storage);
	if (covered != 0)
		uses |= KL_ONLINE_USE_STORAGE;

	/* Succeeded: the uses covered by scopes. */
	return uses;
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

/* Lowercases one ASCII letter without depending on locale. */
static int
ascii_lower(
	int ch)
{
	/* Maps 'A'..'Z' to 'a'..'z'. */
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');

	/* Leaves every other byte unchanged. */
	return ch;
}

/* Strips an optional case-insensitive Microsoft Graph URL prefix from a scope token. */
static void
strip_graph_prefix(
	const char **text,
	size_t *length)
{
	static const char prefix[] = AC_MS_GRAPH_PREFIX;
	size_t prefix_length;
	size_t index;
	int left_ch;
	int right_ch;

	/* Leaves tokens shorter than the prefix untouched. */
	prefix_length = sizeof(prefix) - 1U;
	if (*length <= prefix_length)
		return;

	/* Compares the leading bytes case-insensitively. */
	for (index = 0U; index < prefix_length; index++) {
		left_ch = ascii_lower((unsigned char)(*text)[index]);
		right_ch = ascii_lower((unsigned char)prefix[index]);
		if (left_ch != right_ch)
			return;
	}

	/* Advances past the prefix when matched. */
	*text += prefix_length;
	*length -= prefix_length;
}

/* Compares two scope tokens case-insensitively after stripping any Microsoft Graph prefix. */
static int
scope_token_equal(
	const char *left,
	size_t left_length,
	const char *right,
	size_t right_length)
{
	size_t index;
	int left_ch;
	int right_ch;

	/* Normalizes optional Microsoft Graph URL prefixes on both sides. */
	strip_graph_prefix(&left, &left_length);
	strip_graph_prefix(&right, &right_length);
	if (left_length != right_length)
		return 0;

	/* Compares every byte case-insensitively in ASCII. */
	for (index = 0U; index < left_length; index++) {
		left_ch = ascii_lower((unsigned char)left[index]);
		right_ch = ascii_lower((unsigned char)right[index]);
		if (left_ch != right_ch)
			return 0;
	}

	/* Succeeded: scope tokens match. */
	return 1;
}

/* Reports whether a space-delimited scope list contains token. */
static int
scopes_have_token(
	const char *scopes,
	const char *token,
	size_t token_length)
{
	const char *cursor;
	const char *end;
	int matched;

	/* Walks every space-delimited word in scopes. */
	cursor = scopes;
	while (*cursor != '\0') {
		while (*cursor == ' ')
			cursor++;
		if (*cursor == '\0')
			break;
		end = cursor;
		while (*end != '\0' && *end != ' ')
			end++;
		matched = scope_token_equal(cursor, (size_t)(end - cursor), token, token_length);
		if (matched != 0)
			return 1;
		cursor = end;
	}

	/* Token was not found. */
	return 0;
}

/* Reports whether every space-delimited scope in required is present in scopes. */
static int
scopes_cover_use(
	const char *scopes,
	const char *required)
{
	const char *cursor;
	const char *end;
	int found_any;
	int present;

	/* A use with no defined required scopes is not offered. */
	if (required == NULL || required[0] == '\0')
		return 0;

	/* Verifies that every required scope token appears in scopes. */
	found_any = 0;
	cursor = required;
	while (*cursor != '\0') {
		while (*cursor == ' ')
			cursor++;
		if (*cursor == '\0')
			break;
		end = cursor;
		while (*end != '\0' && *end != ' ')
			end++;
		found_any = 1;
		present = scopes_have_token(scopes, cursor, (size_t)(end - cursor));
		if (present == 0)
			return 0;
		cursor = end;
	}

	/* Reports whether at least one required scope was checked and all matched. */
	if (found_any == 0)
		return 0;

	/* Succeeded: every required scope is granted. */
	return 1;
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
