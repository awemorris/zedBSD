/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Verification of Apple Account app-specific passwords over IMAP/TLS
 * (apple.h, RFC 3501).
 *
 * Up to four login combinations are tried on separate TLS connections, moving
 * to the next only when the server refuses credentials with NO or BAD:
 *   1. local-part before '@', original password
 *   2. full address, original password
 *   3. local-part before '@', password with ASCII spaces removed (if any)
 *   4. full address, password with ASCII spaces removed (if any)
 *
 * Any secret-bearing buffer (command line, stripped password, TLS read buffer)
 * is wiped with pk_crypto_wipe before release, and no password, address or
 * server reply text is logged.
 */

#include "apple.h"
#include "https.h"
#include "protocol.h"
#include "userland/base/libpasskey/crypto.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#include <keiland/keiland_online_account.h>

/* Size of the buffered TLS read window used while scanning IMAP lines. */
#define AC_IMAP_BUF_SIZE	4096U

/* Maximum best-effort drain lines and timeout (ms) after sending a2 LOGOUT. */
#define AC_IMAP_LOGOUT_LINES	16U
#define AC_IMAP_LOGOUT_MS	1000

/* Outcome of one IMAP TLS login attempt. */
enum ac_imap_outcome {
	AC_IMAP_OK,
	AC_IMAP_REFUSED,
	AC_IMAP_OFFLINE,
	AC_IMAP_SERVER
};

/*
 * One (username, password) pair tried during ac_apple_check_ex.
 */
struct ac_imap_attempt {
	const char *user;
	const char *password;
};

/*
 * Buffered TLS reader used to extract CRLF-delimited IMAP response lines
 * within a shared monotonic deadline.
 */
struct ac_imap_reader {
	struct ac_tls *tls;
	int64_t deadline;
	unsigned char buffer[AC_IMAP_BUF_SIZE];
	size_t offset;
	size_t available;
	int clean_eof;
};

static int ascii_lower(int ch);
static int validate_address(const char *address, size_t *at_pos);
static int validate_password(const char *password, size_t *out_length);
static int strip_spaces(const char *password, size_t length, char *out, size_t *out_length);
static size_t escaped_length(const char *text, size_t length);
static size_t write_escaped(char *dest, const char *text, size_t length);
static int build_login_command(const char *login_user, const char *login_password, char **out_command, size_t *out_length);
static int imap_refill(struct ac_imap_reader *reader);
static int imap_read_line(struct ac_imap_reader *reader, char *line, size_t room, size_t *out_length);
static int match_response(const char *line, size_t length, const char *prefix, const char *word);
static void send_logout(struct ac_imap_reader *reader);
static enum ac_imap_outcome try_one_login(const struct ac_endpoint *imap, const char *login_user, const char *login_password, int64_t deadline);

/*
 * Verifies an Apple app-specific password over IMAP TLS, writing the accepted
 * IMAP login name into user on success.
 *
 * Returns 0 on success or a non-zero errno value with failure populated.
 */
int
ac_apple_check(
	const struct ac_endpoint *imap,
	const char *address,
	const char *password,
	char *user,
	size_t size,
	struct ac_failure *failure)
{
	int error;

	/* Delegates to ac_apple_check_ex without capturing the accepted password copy. */
	error = ac_apple_check_ex(imap, address, password, user, size, NULL, 0U, failure);
	if (error != 0)
		return error;

	/* Succeeded: user holds the accepted IMAP login name. */
	return 0;
}

/*
 * Verifies an Apple app-specific password over IMAP TLS and copies both the
 * accepted login name and (when requested) the accepted password variant.
 *
 * Returns 0 on success or a non-zero errno value with failure populated.
 */
int
ac_apple_check_ex(
	const struct ac_endpoint *imap,
	const char *address,
	const char *password,
	char *user,
	size_t user_size,
	char *accepted_password,
	size_t password_size,
	struct ac_failure *failure)
{
	struct ac_imap_attempt attempts[4];
	char local_part[ACP_ADDRESS_MAX + 1U];
	char *stripped;
	size_t at_pos;
	size_t pass_length;
	size_t stripped_length;
	size_t user_length;
	size_t accepted_length;
	unsigned attempt_count;
	unsigned index;
	int64_t deadline;
	int valid_addr;
	int valid_pass;
	int has_stripped;
	enum ac_imap_outcome outcome;

	/* Clears outputs and refuses missing required arguments. */
	if (failure == NULL)
		return EINVAL;
	memset(failure, 0, sizeof(*failure));
	if (user != NULL && user_size > 0U)
		user[0] = '\0';
	if (accepted_password != NULL && password_size > 0U)
		accepted_password[0] = '\0';
	if (imap == NULL || imap->host == NULL || imap->port == 0U || user == NULL || user_size == 0U) {
		failure->result = KL_ONLINE_FAILED;
		return EINVAL;
	}

	/* Validates address and password locally so invalid bytes are never sent on the wire. */
	at_pos = 0U;
	pass_length = 0U;
	valid_addr = validate_address(address, &at_pos);
	valid_pass = validate_password(password, &pass_length);
	if (valid_addr == 0 || valid_pass == 0) {
		failure->result = KL_ONLINE_BAD_PASSWORD;
		return EINVAL;
	}

	/* Copies the local-part before '@' for the first-tried IMAP login name. */
	memcpy(local_part, address, at_pos);
	local_part[at_pos] = '\0';

	/* Allocates working storage for the space-stripped password off the stack. */
	stripped = calloc(1U, ACP_NAMED_SECRET_MAX + 1U);
	if (stripped == NULL) {
		pk_crypto_wipe(local_part, sizeof(local_part));
		failure->result = KL_ONLINE_FAILED;
		return ENOMEM;
	}
	stripped_length = 0U;
	has_stripped = strip_spaces(password, pass_length, stripped, &stripped_length);

	/* Builds the ordered list of up to four (user, password) attempts. */
	attempts[0].user = local_part;
	attempts[0].password = password;
	attempts[1].user = address;
	attempts[1].password = password;
	attempt_count = 2U;
	if (has_stripped != 0) {
		attempts[2].user = local_part;
		attempts[2].password = stripped;
		attempts[3].user = address;
		attempts[3].password = stripped;
		attempt_count = 4U;
	}

	/* Establishes the shared 30-second deadline across all attempts. */
	deadline = ac_clock_now_ms() + AC_APPLE_TOTAL_MS;

	/* Tries each candidate on a fresh TLS connection, stopping unless credentials were refused. */
	for (index = 0U; index < attempt_count; index++) {
		outcome = try_one_login(imap, attempts[index].user, attempts[index].password, deadline);
		if (outcome == AC_IMAP_OK) {
			user_length = strlen(attempts[index].user);
			accepted_length = strlen(attempts[index].password);
			if (user_length >= user_size ||
			    (accepted_password != NULL && accepted_length >= password_size)) {
				pk_crypto_wipe(stripped, ACP_NAMED_SECRET_MAX + 1U);
				free(stripped);
				pk_crypto_wipe(local_part, sizeof(local_part));
				failure->result = KL_ONLINE_FAILED;
				return ENOSPC;
			}
			memcpy(user, attempts[index].user, user_length + 1U);
			if (accepted_password != NULL)
				memcpy(accepted_password, attempts[index].password, accepted_length + 1U);
			pk_crypto_wipe(stripped, ACP_NAMED_SECRET_MAX + 1U);
			free(stripped);
			pk_crypto_wipe(local_part, sizeof(local_part));
			return 0;
		}
		if (outcome == AC_IMAP_OFFLINE) {
			syslog(LOG_WARNING, "Apple IMAP verification failed: could not reach server");
			pk_crypto_wipe(stripped, ACP_NAMED_SECRET_MAX + 1U);
			free(stripped);
			pk_crypto_wipe(local_part, sizeof(local_part));
			failure->result = KL_ONLINE_OFFLINE;
			return EHOSTUNREACH;
		}
		if (outcome == AC_IMAP_SERVER) {
			syslog(LOG_WARNING, "Apple IMAP verification failed: server protocol error or timeout");
			pk_crypto_wipe(stripped, ACP_NAMED_SECRET_MAX + 1U);
			free(stripped);
			pk_crypto_wipe(local_part, sizeof(local_part));
			failure->result = KL_ONLINE_SERVER;
			failure->retry_after = 60U;
			return EPROTO;
		}
	}

	/* All candidate combinations were refused by the server. */
	pk_crypto_wipe(stripped, ACP_NAMED_SECRET_MAX + 1U);
	free(stripped);
	pk_crypto_wipe(local_part, sizeof(local_part));
	failure->result = KL_ONLINE_BAD_PASSWORD;
	return EACCES;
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

/* Validates an email address as printable ASCII without spaces and with a single '@'. */
static int
validate_address(
	const char *address,
	size_t *at_pos)
{
	size_t length;
	size_t index;
	size_t found_at;
	int at_count;
	unsigned char byte;

	/* Rejects missing, empty or overlong addresses. */
	if (address == NULL)
		return 0;
	length = strnlen(address, ACP_ADDRESS_MAX + 1U);
	if (length == 0U || length > ACP_ADDRESS_MAX)
		return 0;

	/* Accepts printable non-space ASCII only and requires exactly one interior '@'. */
	at_count = 0;
	found_at = 0U;
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)address[index];
		if (byte <= 0x20U || byte >= 0x7fU)
			return 0;
		if (byte == '@') {
			found_at = index;
			at_count++;
		}
	}
	if (at_count != 1 || found_at == 0U || found_at + 1U >= length)
		return 0;

	/* Succeeded: address has non-empty local and domain parts. */
	*at_pos = found_at;
	return 1;
}

/* Validates that password is 1..8192 printable ASCII bytes (0x20..0x7e), rejecting controls and UTF-8. */
static int
validate_password(
	const char *password,
	size_t *out_length)
{
	size_t length;
	size_t index;
	unsigned char byte;

	/* Rejects missing, empty or overlong passwords. */
	if (password == NULL)
		return 0;
	length = strnlen(password, ACP_NAMED_SECRET_MAX + 1U);
	if (length == 0U || length > ACP_NAMED_SECRET_MAX)
		return 0;

	/* Rejects controls (CR, LF, NUL, TAB, DEL) and any non-ASCII byte. */
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)password[index];
		if (byte < 0x20U || byte > 0x7eU)
			return 0;
	}

	/* Succeeded: password is safe to quote and send over IMAP. */
	*out_length = length;
	return 1;
}

/* Copies password into out without ASCII space bytes; returns 1 if spaces were removed and out is non-empty. */
static int
strip_spaces(
	const char *password,
	size_t length,
	char *out,
	size_t *out_length)
{
	size_t index;
	size_t written;

	/* Keeps every byte except ASCII space (0x20); hyphens are preserved. */
	written = 0U;
	for (index = 0U; index < length; index++) {
		if (password[index] == ' ')
			continue;
		out[written] = password[index];
		written++;
	}
	out[written] = '\0';
	*out_length = written;

	/* Reports whether a distinct non-empty password was produced. */
	if (written == 0U || written == length)
		return 0;

	/* Succeeded: space-stripped password differs from original. */
	return 1;
}

/* Computes the byte length of text after escaping '"' and '\' for an IMAP quoted string. */
static size_t
escaped_length(
	const char *text,
	size_t length)
{
	size_t index;
	size_t total;

	/* Counts one extra backslash for every '"' or '\'. */
	total = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] == '"' || text[index] == '\\')
			total += 2U;
		else
			total += 1U;
	}

	/* Succeeded: escaped length. */
	return total;
}

/* Writes text with '"' and '\' escaped by '\' into dest and returns the bytes written. */
static size_t
write_escaped(
	char *dest,
	const char *text,
	size_t length)
{
	size_t index;
	size_t pos;

	/* Copies each character, preceding quotes and backslashes with '\'. */
	pos = 0U;
	for (index = 0U; index < length; index++) {
		if (text[index] == '"' || text[index] == '\\') {
			dest[pos] = '\\';
			pos++;
		}
		dest[pos] = text[index];
		pos++;
	}

	/* Succeeded: escaped byte count. */
	return pos;
}

/* Formats 'a1 LOGIN "<user>" "<password>"\r\n' in an allocated buffer that the caller wipes. */
static int
build_login_command(
	const char *login_user,
	const char *login_password,
	char **out_command,
	size_t *out_length)
{
	static const char prefix[] = "a1 LOGIN \"";
	static const char middle[] = "\" \"";
	static const char suffix[] = "\"\r\n";
	size_t user_len;
	size_t pass_len;
	size_t esc_user;
	size_t esc_pass;
	size_t total;
	size_t pos;
	char *buffer;

	/* Computes exact escaped output size before allocating. */
	user_len = strlen(login_user);
	pass_len = strlen(login_password);
	esc_user = escaped_length(login_user, user_len);
	esc_pass = escaped_length(login_password, pass_len);
	total = (sizeof(prefix) - 1U) + esc_user + (sizeof(middle) - 1U) + esc_pass + (sizeof(suffix) - 1U);

	/* Allocates the command buffer. */
	buffer = malloc(total + 1U);
	if (buffer == NULL)
		return ENOMEM;

	/* Assembles the quoted IMAP LOGIN command. */
	pos = 0U;
	memcpy(buffer + pos, prefix, sizeof(prefix) - 1U);
	pos += sizeof(prefix) - 1U;
	pos += write_escaped(buffer + pos, login_user, user_len);
	memcpy(buffer + pos, middle, sizeof(middle) - 1U);
	pos += sizeof(middle) - 1U;
	pos += write_escaped(buffer + pos, login_password, pass_len);
	memcpy(buffer + pos, suffix, sizeof(suffix) - 1U);
	pos += sizeof(suffix) - 1U;
	buffer[pos] = '\0';

	/* Succeeded: caller owns and must wipe the buffer. */
	*out_command = buffer;
	*out_length = pos;
	return 0;
}

/* Refills the buffered IMAP TLS reader when empty; 0 on data or clean EOF, else errno. */
static int
imap_refill(
	struct ac_imap_reader *reader)
{
	size_t got;
	int eof;
	int error;

	/* Keeps unread bytes in place. */
	if (reader->offset < reader->available)
		return 0;
	if (reader->clean_eof != 0)
		return 0;

	/* Wipes previous bytes before reading more from TLS. */
	pk_crypto_wipe(reader->buffer, sizeof(reader->buffer));
	reader->offset = 0U;
	reader->available = 0U;
	got = 0U;
	eof = 0;
	error = ac_tls_read(reader->tls, reader->buffer, sizeof(reader->buffer), reader->deadline, &got, &eof);
	if (error != 0)
		return error;
	reader->available = got;
	reader->clean_eof = eof;

	/* Succeeded: buffer updated. */
	return 0;
}

/* Reads one CRLF-terminated IMAP line up to AC_APPLE_LINE_MAX wire bytes (including CRLF). */
static int
imap_read_line(
	struct ac_imap_reader *reader,
	char *line,
	size_t room,
	size_t *out_length)
{
	size_t length;
	size_t max_content;
	unsigned char byte;
	int saw_cr;
	int error;

	/* Reserves two wire bytes for CRLF inside the 8 KiB line limit. */
	max_content = AC_APPLE_LINE_MAX - 2U;
	if (room > 0U && max_content > room - 1U)
		max_content = room - 1U;

	/* Reads bytes until CRLF, rejecting bare CR/LF, embedded NUL and oversized lines. */
	length = 0U;
	saw_cr = 0;
	for (;;) {
		error = imap_refill(reader);
		if (error != 0)
			return error;
		if (reader->offset >= reader->available)
			return ECONNRESET;
		byte = reader->buffer[reader->offset];
		reader->offset++;
		if (saw_cr != 0) {
			if (byte != '\n')
				return EPROTO;
			line[length] = '\0';
			*out_length = length;
			return 0;
		}
		if (byte == '\r') {
			saw_cr = 1;
			continue;
		}
		if (byte == '\n' || byte == '\0')
			return EPROTO;
		if (length >= max_content)
			return EMSGSIZE;
		line[length] = (char)byte;
		length++;
	}
}

/* Checks whether line starts with exact prefix followed by case-insensitive word and end-of-line or space. */
static int
match_response(
	const char *line,
	size_t length,
	const char *prefix,
	const char *word)
{
	size_t prefix_len;
	size_t word_len;
	size_t index;
	int differs;
	int left_ch;
	int right_ch;

	/* Checks minimum length and exact prefix ("* " or "a1 "). */
	prefix_len = strlen(prefix);
	word_len = strlen(word);
	if (length < prefix_len + word_len)
		return 0;
	differs = memcmp(line, prefix, prefix_len);
	if (differs != 0)
		return 0;

	/* Compares the response keyword case-insensitively in ASCII. */
	for (index = 0U; index < word_len; index++) {
		left_ch = ascii_lower((unsigned char)line[prefix_len + index]);
		right_ch = ascii_lower((unsigned char)word[index]);
		if (left_ch != right_ch)
			return 0;
	}

	/* Requires a word boundary after the keyword so OK does not match OKAY. */
	if (length > prefix_len + word_len && line[prefix_len + word_len] != ' ')
		return 0;

	/* Succeeded: response matches. */
	return 1;
}

/* Best-effort sends a2 LOGOUT and briefly drains the logout reply before closing TLS. */
static void
send_logout(
	struct ac_imap_reader *reader)
{
	static const char command[] = "a2 LOGOUT\r\n";
	char *line;
	size_t line_len;
	int64_t logout_deadline;
	int64_t saved_deadline;
	unsigned count;
	int matched;
	int error;

	/* Bounds logout cleanup so a silent peer never turns a decided login into a timeout. */
	saved_deadline = reader->deadline;
	logout_deadline = ac_clock_now_ms() + AC_IMAP_LOGOUT_MS;
	if (logout_deadline > saved_deadline)
		logout_deadline = saved_deadline;
	reader->deadline = logout_deadline;

	/* Writes the logout command; ignores errors because LOGIN already completed. */
	error = ac_tls_write(reader->tls, command, sizeof(command) - 1U, logout_deadline);
	if (error != 0) {
		reader->deadline = saved_deadline;
		return;
	}

	/* Drains up to a small number of lines until the tagged a2 response or EOF. */
	line = malloc(AC_APPLE_LINE_MAX);
	if (line == NULL) {
		reader->deadline = saved_deadline;
		return;
	}
	for (count = 0U; count < AC_IMAP_LOGOUT_LINES; count++) {
		error = imap_read_line(reader, line, AC_APPLE_LINE_MAX, &line_len);
		if (error != 0)
			break;
		matched = match_response(line, line_len, "a2 ", "OK");
		if (matched != 0)
			break;
		matched = match_response(line, line_len, "a2 ", "NO");
		if (matched != 0)
			break;
		matched = match_response(line, line_len, "a2 ", "BAD");
		if (matched != 0)
			break;
	}
	pk_crypto_wipe(line, AC_APPLE_LINE_MAX);
	free(line);
	reader->deadline = saved_deadline;
}

/* Runs one full IMAP TLS connection: greeting, a1 LOGIN, reply scan, and a2 LOGOUT. */
static enum ac_imap_outcome
try_one_login(
	const struct ac_endpoint *imap,
	const char *login_user,
	const char *login_password,
	int64_t deadline)
{
	struct ac_imap_reader reader;
	struct ac_tls *tls;
	char *command;
	char *line;
	size_t command_len;
	size_t line_len;
	unsigned lines_read;
	enum ac_imap_outcome outcome;
	int matched;
	int error;

	/* Opens a fresh verified TLS connection; failures before TLS completes are OFFLINE. */
	tls = NULL;
	error = ac_tls_connect(imap, deadline, &tls);
	if (error != 0)
		return AC_IMAP_OFFLINE;

	/* Prepares the buffered reader and line buffer. */
	memset(&reader, 0, sizeof(reader));
	reader.tls = tls;
	reader.deadline = deadline;
	command = NULL;
	command_len = 0U;
	line = malloc(AC_APPLE_LINE_MAX);
	if (line == NULL) {
		ac_tls_close(tls);
		return AC_IMAP_SERVER;
	}
	outcome = AC_IMAP_SERVER;

	/* Reads the server greeting and requires "* OK" (line 1 of AC_APPLE_LINES_MAX). */
	error = imap_read_line(&reader, line, AC_APPLE_LINE_MAX, &line_len);
	if (error != 0)
		goto done;
	lines_read = 1U;
	matched = match_response(line, line_len, "* ", "BYE");
	if (matched != 0)
		goto done;
	matched = match_response(line, line_len, "* ", "OK");
	if (matched == 0)
		goto done;

	/* Formats and transmits the quoted LOGIN command, wiping it right away. */
	error = build_login_command(login_user, login_password, &command, &command_len);
	if (error != 0)
		goto done;
	error = ac_tls_write(tls, command, command_len, deadline);
	pk_crypto_wipe(command, command_len);
	free(command);
	command = NULL;
	command_len = 0U;
	if (error != 0)
		goto done;

	/* Reads untagged lines until the tagged a1 response or the 100-line cap. */
	while (lines_read < AC_APPLE_LINES_MAX) {
		error = imap_read_line(&reader, line, AC_APPLE_LINE_MAX, &line_len);
		if (error != 0)
			goto done;
		lines_read++;

		/* Checks for tagged LOGIN completion. */
		matched = match_response(line, line_len, "a1 ", "OK");
		if (matched != 0) {
			outcome = AC_IMAP_OK;
			send_logout(&reader);
			goto done;
		}
		matched = match_response(line, line_len, "a1 ", "NO");
		if (matched != 0) {
			outcome = AC_IMAP_REFUSED;
			send_logout(&reader);
			goto done;
		}
		matched = match_response(line, line_len, "a1 ", "BAD");
		if (matched != 0) {
			outcome = AC_IMAP_REFUSED;
			send_logout(&reader);
			goto done;
		}

		/* Treats untagged BYE or non-untagged responses as server errors. */
		matched = match_response(line, line_len, "* ", "BYE");
		if (matched != 0)
			goto done;
		if (line_len < 2U || line[0] != '*' || line[1] != ' ')
			goto done;
	}

done:
	/* Wipes all buffers and closes the TLS session. */
	if (command != NULL) {
		pk_crypto_wipe(command, command_len);
		free(command);
	}
	pk_crypto_wipe(line, AC_APPLE_LINE_MAX);
	free(line);
	pk_crypto_wipe(reader.buffer, sizeof(reader.buffer));
	ac_tls_close(tls);

	/* Reports the classified attempt outcome. */
	return outcome;
}
