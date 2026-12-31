/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Header fields, addresses and dates for the mailx utility.
 *
 * The addresses mailx handles are the forms people write: a bare login or
 * login@host, "Name <address>" and "address (comment)".  The dates are made
 * from tables of English names, never from the locale, so that a mailbox
 * reads the same whoever wrote it.
 */

#include "userland/base/mailx/mailx.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest host name compared with the name of this machine. */
#define MX_HOST_MAX 256

/*
 * The English names of the days of the week, counted from Sunday.
 */
static const char *const day_names[] = {
	"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

/*
 * The English names of the months, counted from January.
 */
static const char *const month_names[] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/*
 * The names of the header fields the user does not want written.
 *
 * It is filled by the discard and ignore commands and read by every command
 * that writes a message.
 */
static struct mx_list ignored_fields;

/*
 * The names of the header fields the user wants written and no others.
 *
 * When there is any name here the ignored fields do not matter.
 */
static struct mx_list retained_fields;

static void add_part(const char *text, size_t start, size_t end, struct mx_list *parts);
static void split_parts(const char *text, int comma, struct mx_list *parts);
static int valid_login(const char *name, size_t length);
static int utc_offset(const struct tm *local, const struct tm *universal);
static void add_field_name(struct mx_list *list, const char *name);

/*
 * Finds a header field in the text of a header.
 *
 * The text is the lines between the From line and the empty line.  Gives 1
 * and the value of the field, with a field that was folded over lines joined
 * by one space between its pieces, or 0 if there is no such field.  The
 * name of the field is compared without regard to case.
 */
int
mx_header_get(
	const char *header,
	size_t length,
	const char *field,
	struct mx_buf *value)
{
	size_t position;
	size_t end;
	size_t start;
	size_t name_length;
	size_t field_length;
	const char *newline;
	int found;
	int is_field;
	int different;

	/* Starts with no value. */
	mx_buf_reset(value);
	field_length = strlen(field);
	found = 0;
	position = 0;

	/* Reads the header line by line, up to its empty line. */
	while (position < length) {
		newline = memchr(header + position, '\n', length - position);
		if (newline == NULL)
			end = length;
		else
			end = (size_t)(newline - header);

		/* An empty line ends the header. */
		if (end == position)
			break;

		/* A line that begins with a blank continues the field before it. */
		if (header[position] == ' ' || header[position] == '\t') {
			if (found) {
				start = position;
				while (start < end && (header[start] == ' ' || header[start] == '\t'))
					start++;

				/* Joins the pieces of the folded field with one space. */
				mx_buf_add(value, " ", 1);
				mx_buf_add(value, header + start, end - start);
			}

			/* Goes on to the next line. */
			position = end + 1;
			continue;
		}

		/* A line that begins another field ends the one that was wanted. */
		is_field = mx_header_name(header + position, end - position, &name_length);
		if (is_field && found)
			break;

		/* Takes the value of the field that is wanted, without the blanks after its colon. */
		if (is_field && name_length == field_length) {
			different = mx_casencmp(header + position, field, field_length);
			if (different == 0) {
				found = 1;
				start = position + name_length + 1;
				while (start < end && (header[start] == ' ' || header[start] == '\t'))
					start++;

				/* Keeps the value. */
				mx_buf_add(value, header + start, end - start);
			}
		}

		/* Goes on to the next line. */
		position = end + 1;
	}

	/* Takes away the blanks that end the value. */
	while (value->length > 0 && (value->data[value->length - 1] == ' ' || value->data[value->length - 1] == '\t' || value->data[value->length - 1] == '\r')) {
		value->length--;
		value->data[value->length] = '\0';
	}

	/* Reports whether the field was there. */
	return found;
}

/*
 * Tells whether a line starts a header field.
 *
 * A header field is a name, with no blank or colon in it, then a colon.
 * Gives 1 and the length of the name if the line is one.
 */
int
mx_header_name(
	const char *line,
	size_t length,
	size_t *name_length)
{
	size_t index;

	/* Scans the name, which ends at the first character that cannot be in it. */
	index = 0;
	while (index < length && line[index] != ':' && line[index] != ' ' && line[index] != '\t' && line[index] != '\n')
		index++;

	/* Refuses an empty name, and a name that is not followed by a colon. */
	if (index == 0)
		return 0;

	/* A name that runs to the end of the line has no colon. */
	if (index >= length)
		return 0;

	/* Any other character than a colon ends a name that is not a field name. */
	if (line[index] != ':')
		return 0;

	/* Succeeded: the line starts a field with this name. */
	*name_length = index;
	return 1;
}

/*
 * Tells whether a line is the From line that begins a message.
 */
int
mx_line_is_from(
	const char *line,
	size_t length)
{
	int different;

	/* A From line needs the word and the blank after it. */
	if (length < 5)
		return 0;

	/* Compares the five bytes. */
	different = memcmp(line, "From ", 5);
	if (different != 0)
		return 0;

	/* The line is a From line. */
	return 1;
}

/*
 * Splits text into addresses and adds them to a list.
 *
 * Commas and blanks separate the addresses, except inside angle brackets,
 * parentheses and quotes.  A part with angle brackets is one address with its
 * name ("Name <address>"), and a comment in parentheses stays with the
 * address before it.
 */
void
mx_address_parse(
	const char *text,
	struct mx_list *out)
{
	struct mx_list pieces;
	struct mx_list tokens;
	struct mx_buf joined;
	size_t piece;
	size_t token;
	const char *angle;

	/* Splits the text at its commas. */
	pieces.item = NULL;
	pieces.count = 0;
	pieces.capacity = 0;
	split_parts(text, 1, &pieces);

	/* Handles each piece between commas. */
	for (piece = 0;
	     piece < pieces.count;
	     piece++) {
		/* A piece with an angle bracket is one address with its name. */
		angle = strchr(pieces.item[piece], '<');
		if (angle != NULL) {
			mx_list_add(out, pieces.item[piece]);
			continue;
		}

		/* Splits the piece at its blanks. */
		tokens.item = NULL;
		tokens.count = 0;
		tokens.capacity = 0;
		split_parts(pieces.item[piece], 0, &tokens);

		/* Joins each comment to the address before it, and takes the rest as they are. */
		joined.data = NULL;
		joined.length = 0;
		joined.capacity = 0;
		mx_buf_reset(&joined);
		for (token = 0;
		     token < tokens.count;
		     token++) {
			if (tokens.item[token][0] == '(' && joined.length > 0) {
				mx_buf_add(&joined, " ", 1);
				mx_buf_addstr(&joined, tokens.item[token]);
				continue;
			}

			/* A word that is not a comment starts the next address, so the one before is complete. */
			if (joined.length > 0)
				mx_list_add(out, joined.data);

			/* Starts the next address with the word. */
			mx_buf_reset(&joined);
			mx_buf_addstr(&joined, tokens.item[token]);
		}

		/* Takes the last address of the piece. */
		if (joined.length > 0)
			mx_list_add(out, joined.data);

		/* Gives back what the piece used. */
		mx_buf_free(&joined);
		mx_list_free(&tokens);
	}

	/* Gives back the pieces. */
	mx_list_free(&pieces);
}

/*
 * Gives the address proper of a written address.
 *
 * "Name <address>" gives address, and "address (comment)" gives address.  The
 * caller frees the result.
 */
char *
mx_address_bare(
	const char *address)
{
	struct mx_buf result;
	const char *open;
	const char *close;
	size_t index;
	size_t start;
	size_t end;
	int depth;

	/* Takes what is between the last pair of angle brackets, if there is one. */
	open = strrchr(address, '<');
	if (open != NULL) {
		close = strchr(open, '>');
		if (close == NULL)
			close = open + strlen(open);

		/* Takes away the blanks inside the brackets, at the start. */
		start = 1;
		while (open[start] == ' ' || open[start] == '\t')
			start++;

		/* Takes away the blanks inside the brackets, at the end. */
		end = (size_t)(close - open);
		while (end > start && (open[end - 1] == ' ' || open[end - 1] == '\t'))
			end--;

		/* Copies what is left. */
		result.data = mx_alloc(end - start + 1);
		memcpy(result.data, open + start, end - start);
		result.data[end - start] = '\0';

		/* Succeeded: the caller owns the address. */
		return result.data;
	}

	/* Copies the address without its comments. */
	result.data = NULL;
	result.length = 0;
	result.capacity = 0;
	mx_buf_reset(&result);
	depth = 0;
	for (index = 0;
	     address[index] != '\0';
	     index++) {
		if (address[index] == '(') {
			depth++;
		} else if (address[index] == ')') {
			if (depth > 0)
				depth--;
		} else if (depth == 0) {
			mx_buf_add(&result, address + index, 1);
		}
	}

	/* Takes away the blanks at both ends. */
	while (result.length > 0 && (result.data[result.length - 1] == ' ' || result.data[result.length - 1] == '\t')) {
		result.length--;
		result.data[result.length] = '\0';
	}

	/* Takes away the blanks at the start. */
	start = 0;
	while (result.data[start] == ' ' || result.data[start] == '\t')
		start++;

	/* Moves the address to the start of the memory. */
	memmove(result.data, result.data + start, result.length - start + 1);

	/* Succeeded: the caller owns the address. */
	return result.data;
}

/*
 * Gives the login name part of an address.
 *
 * It is what follows the last exclamation mark of the address proper and
 * comes before the first at sign.  The caller frees the result.
 */
char *
mx_address_login(
	const char *address)
{
	char *bare;
	char *login;
	const char *bang;
	const char *start;
	const char *at;
	size_t length;

	/* Takes the address proper, and then what follows its last exclamation mark. */
	bare = mx_address_bare(address);
	start = bare;
	bang = strrchr(bare, '!');
	if (bang != NULL)
		start = bang + 1;

	/* Takes what comes before the first at sign. */
	at = strchr(start, '@');
	if (at != NULL)
		length = (size_t)(at - start);
	else
		length = strlen(start);

	/* Copies the login name. */
	login = mx_alloc(length + 1);
	memcpy(login, start, length);
	login[length] = '\0';
	free(bare);

	/* Succeeded: the caller owns the login name. */
	return login;
}

/*
 * Tells whether an address is for this machine.
 *
 * An address is local when it is a login name, or a login name at localhost
 * or at the name of this machine.  Gives 0 and the login name for a local
 * address, and -1 for any other.
 */
int
mx_address_local(
	const char *address,
	char login[MX_LOGIN_MAX + 1])
{
	char host[MX_HOST_MAX + 1];
	char *bare;
	const char *at;
	const char *bang;
	size_t length;
	int valid;
	int same;
	int status;

	/* An address by way of other machines is not local. */
	bare = mx_address_bare(address);
	bang = strchr(bare, '!');
	if (bang != NULL) {
		free(bare);
		return -1;
	}

	/* Splits the login name from the host. */
	at = strchr(bare, '@');
	if (at != NULL)
		length = (size_t)(at - bare);
	else
		length = strlen(bare);

	/* Refuses a name that is not a login name. */
	valid = valid_login(bare, length);
	if (!valid) {
		free(bare);
		return -1;
	}

	/* Checks that the host, if there is one, is this machine. */
	if (at != NULL) {
		same = mx_casecmp(at + 1, "localhost");
		if (same != 0) {
			status = gethostname(host, sizeof(host) - 1);
			host[sizeof(host) - 1] = '\0';
			if (status != 0) {
				free(bare);
				return -1;
			}

			/* Compares the host with the name of this machine. */
			same = mx_casecmp(at + 1, host);
			if (same != 0) {
				free(bare);
				return -1;
			}
		}
	}

	/* Succeeded: the address is local, and this is its login name. */
	memcpy(login, bare, length);
	login[length] = '\0';
	free(bare);
	return 0;
}

/*
 * Writes a time in the form of the From line of a mailbox.
 *
 * The form is "Tue Dec 15 10:30:00 2026", in UTC as the mail-deliver utility
 * writes it and with the English names, whatever the locale is.
 */
void
mx_date_ctime(
	time_t when,
	char text[32])
{
	struct tm universal;
	struct tm *converted;

	/* Breaks the time into the universal calendar; a time that cannot be shown is shown as the epoch. */
	converted = gmtime_r(&when, &universal);
	if (converted == NULL)
		memset(&universal, 0, sizeof(universal));

	/* Writes the time. */
	snprintf(text, 32, "%s %s %2d %02d:%02d:%02d %d", day_names[universal.tm_wday % 7], month_names[universal.tm_mon % 12], universal.tm_mday, universal.tm_hour, universal.tm_min, universal.tm_sec, universal.tm_year + 1900);
}

/*
 * Turns the date of a From line into the local time, to be shown.
 *
 * The text is the date as mx_date_ctime writes it, in UTC; what is given is
 * its day, month and time to the minute, "Tue Dec 15 10:30".  Returns 0, or
 * -1 when the text is not of that form.
 */
int
mx_date_local(
	const char *text,
	char shown[17])
{
	struct tm fields;
	struct tm local;
	struct tm *converted;
	char month[4];
	char whole[64];
	time_t when;
	int index;
	int year;
	int count;
	int same;

	/* Takes the fields apart; the name of the day follows from them. */
	memset(&fields, 0, sizeof(fields));
	count = sscanf(text, "%*3s %3s %2d %2d:%2d:%2d %4d", month, &fields.tm_mday, &fields.tm_hour, &fields.tm_min, &fields.tm_sec, &year);
	if (count != 6)
		return -1;

	/* Finds the month by its English name. */
	for (index = 0; index < 12; index++) {
		same = strcmp(month, month_names[index]);
		if (same == 0)
			break;
	}

	/* A name of no month is not a date. */
	if (index == 12)
		return -1;

	/* Breaks the time into the local calendar. */
	fields.tm_mon = index;
	fields.tm_year = year - 1900;
	when = timegm(&fields);
	converted = localtime_r(&when, &local);
	if (converted == NULL)
		return -1;

	/* Succeeded: writes what is shown. */
	snprintf(whole, sizeof(whole), "%s %s %2d %02d:%02d", day_names[local.tm_wday % 7], month_names[local.tm_mon % 12], local.tm_mday, local.tm_hour, local.tm_min);
	snprintf(shown, 17, "%.16s", whole);
	return 0;
}

/*
 * Writes a time in the form of a Date header field.
 *
 * The form is "Tue, 15 Dec 2026 10:30:00 +0000", in the local time with its
 * offset from UTC.
 */
void
mx_date_rfc5322(
	time_t when,
	char text[48])
{
	struct tm local;
	struct tm universal;
	struct tm *converted;
	int offset;
	int minutes;
	char sign;

	/* Breaks the time into the local calendar and the universal one. */
	memset(&local, 0, sizeof(local));
	memset(&universal, 0, sizeof(universal));
	converted = localtime_r(&when, &local);
	if (converted == NULL)
		memset(&local, 0, sizeof(local));

	/* Does the same for the universal calendar. */
	converted = gmtime_r(&when, &universal);
	if (converted == NULL)
		memset(&universal, 0, sizeof(universal));

	/* Works out the offset of the local time from UTC, and its sign. */
	offset = utc_offset(&local, &universal);
	sign = '+';
	if (offset < 0) {
		sign = '-';
		offset = -offset;
	}

	/* Counts the offset in minutes. */
	minutes = offset / 60;

	/* Writes the time. */
	snprintf(text, 48, "%s, %d %s %d %02d:%02d:%02d %c%02d%02d", day_names[local.tm_wday % 7], local.tm_mday, month_names[local.tm_mon % 12], local.tm_year + 1900, local.tm_hour, local.tm_min, local.tm_sec, sign, minutes / 60, minutes % 60);
}

/*
 * Adds a header field name to the list of those not written.
 */
void
mx_field_ignore(
	const char *name)
{
	/* Remembers the name unless it is there already. */
	add_field_name(&ignored_fields, name);
}

/*
 * Adds a header field name to the list of those always written.
 */
void
mx_field_retain(
	const char *name)
{
	/* Remembers the name unless it is there already. */
	add_field_name(&retained_fields, name);
}

/*
 * Tells whether a header field is written.
 *
 * When any field is retained, only those are written; otherwise every field
 * is written but the ignored ones.  The name is given with its length and is
 * compared without regard to case.
 */
int
mx_field_shown(
	const char *name,
	size_t length)
{
	char copy[128];
	int position;

	/* A name too long to be in either list is not in them. */
	if (length >= sizeof(copy))
		length = 0;

	/* Makes a string of the name. */
	memcpy(copy, name, length);
	copy[length] = '\0';

	/* With fields retained, shows exactly those. */
	if (retained_fields.count > 0) {
		position = mx_list_find(&retained_fields, copy, 1);
		if (position >= 0)
			return 1;

		/* A field that is not retained is not shown. */
		return 0;
	}

	/* Without, shows every field but the ignored ones. */
	position = mx_list_find(&ignored_fields, copy, 1);
	if (position >= 0)
		return 0;

	/* The field is not ignored. */
	return 1;
}

/*
 * Writes the list of ignored or retained field names, one to a line.
 */
void
mx_field_list(
	FILE *out,
	int retained)
{
	const struct mx_list *list;
	size_t index;

	/* Chooses the list. */
	if (retained)
		list = &retained_fields;
	else
		list = &ignored_fields;

	/* Writes the names. */
	for (index = 0;
	     index < list->count;
	     index++)
		fprintf(out, "%s\n", list->item[index]);
}

/* Adds the text between two positions to a list of parts, without the blanks at its ends, unless it is empty. */
static void
add_part(
	const char *text,
	size_t start,
	size_t end,
	struct mx_list *parts)
{
	char *copy;

	/* Takes away the blanks at both ends. */
	while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\n'))
		start++;

	/* Does the same at the end. */
	while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\n'))
		end--;

	/* Leaves out an empty part. */
	if (end == start)
		return;

	/* Adds a copy of the part. */
	copy = mx_alloc(end - start + 1);
	memcpy(copy, text + start, end - start);
	copy[end - start] = '\0';
	mx_list_add(parts, copy);
	free(copy);
}

/* Splits text at commas or at blanks, but not inside angle brackets, parentheses or quotes. */
static void
split_parts(
	const char *text,
	int comma,
	struct mx_list *parts)
{
	size_t index;
	size_t start;
	int angle;
	int paren;
	int quoted;
	int delimiter;

	/* Scans the text, keeping track of what it is inside of. */
	angle = 0;
	paren = 0;
	quoted = 0;
	start = 0;
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		/* Inside quotes only the closing quote matters; a backslash hides the next character. */
		if (quoted) {
			if (text[index] == '\\' && text[index + 1] != '\0')
				index++;
			else if (text[index] == '"')
				quoted = 0;

			continue;
		}

		/* Notes what the character opens or closes. */
		if (text[index] == '"')
			quoted = 1;
		else if (text[index] == '<')
			angle++;
		else if (text[index] == '>' && angle > 0)
			angle--;
		else if (text[index] == '(')
			paren++;
		else if (text[index] == ')' && paren > 0)
			paren--;

		/* Ends the part at a delimiter that is not inside anything. */
		delimiter = 0;
		if (comma && text[index] == ',')
			delimiter = 1;
		else if (!comma && (text[index] == ' ' || text[index] == '\t' || text[index] == '\n'))
			delimiter = 1;

		/* Takes the part that ends here, when the delimiter is outside of brackets. */
		if (delimiter && angle == 0 && paren == 0) {
			add_part(text, start, index, parts);
			start = index + 1;
		}
	}

	/* Takes the last part. */
	add_part(text, start, index, parts);
}

/* Tells whether a name of the given length can be a login name; 1 if it can. */
static int
valid_login(
	const char *name,
	size_t length)
{
	size_t index;
	char character;

	/* Refuses an empty name. */
	if (length == 0)
		return 0;

	/* Refuses a name that is too long. */
	if (length > MX_LOGIN_MAX)
		return 0;

	/* Refuses a name that begins with a hyphen or a period. */
	if (name[0] == '-' || name[0] == '.')
		return 0;

	/* Refuses a name with a character other than letters, digits, period, underscore and hyphen. */
	for (index = 0;
	     index < length;
	     index++) {
		character = name[index];
		if (character >= 'a' && character <= 'z')
			continue;

		/* Capital letters are allowed. */
		if (character >= 'A' && character <= 'Z')
			continue;

		/* Digits are allowed. */
		if (character >= '0' && character <= '9')
			continue;

		/* Period, underscore and hyphen are allowed. */
		if (character == '.' || character == '_' || character == '-')
			continue;

		/* Any other character is not allowed. */
		return 0;
	}

	/* The name can be a login name. */
	return 1;
}

/* Gives the offset in seconds of a local time from the same instant in UTC. */
static int
utc_offset(
	const struct tm *local,
	const struct tm *universal)
{
	int offset;
	int days;

	/* Takes the difference of the times of day. */
	offset = (local->tm_hour - universal->tm_hour) * 3600;
	offset += (local->tm_min - universal->tm_min) * 60;
	offset += local->tm_sec - universal->tm_sec;

	/* Takes one day more or less when the local calendar day is not the universal one. */
	days = 0;
	if (local->tm_year > universal->tm_year)
		days = 1;
	else if (local->tm_year < universal->tm_year)
		days = -1;
	else if (local->tm_yday > universal->tm_yday)
		days = 1;
	else if (local->tm_yday < universal->tm_yday)
		days = -1;

	/* Succeeded: the offset in seconds. */
	return offset + days * 86400;
}

/* Adds a name to a list of field names unless it is there already, ignoring case. */
static void
add_field_name(
	struct mx_list *list,
	const char *name)
{
	int position;

	/* Looks for the name. */
	position = mx_list_find(list, name, 1);
	if (position >= 0)
		return;

	/* Adds it. */
	mx_list_add(list, name);
}
