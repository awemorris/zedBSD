/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The groups of a user, counted from the whole of /etc/group.
 *
 * The C library's getgrouplist cannot say that the file could not be read, and
 * answers the primary group alone, which would take away a rule that refuses a
 * group.  So sudo reads the file itself: all of it, or a failure.  A line is
 * "name:password:gid:member,member", four fields, the group ID in digits alone;
 * a comment or a broken line names no one.  A line of any length is read whole,
 * as one line, so that a long list of members cannot lose a group that a rule
 * refuses.
 */

#include "userland/base/common/account.h"
#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <string.h>

/* A group ID field of this length or more is not one, as in the C library. */
#define GROUPS_NUMBER_MAX	32U

/* The largest group ID a line may give: the value above it stands for no group. */
#define GROUPS_ID_MAX		4294967294UL

/*
 * The group file's text while groups_read counts in it.  It is static because
 * of its size; sudo has one thread, and nothing keeps it after the count.
 */
static char groups_text[SUDO_GROUPS_FILE_MAX];

static int groups_line_names(const char *line, size_t length, const char *name, gid_t *gid);
static int groups_members_name(const char *members, size_t length, const char *name);
static int groups_number(const char *field, size_t length, gid_t *gid);

/*
 * Collects the groups of a user from the text of a group file.
 */
int
groups_collect(
	const char *text,
	size_t length,
	const char *name,
	gid_t primary,
	gid_t *groups,
	size_t capacity,
	size_t *count)
{
	const char *line;
	const char *newline;
	const char *end;
	const char *line_end;
	size_t used;
	size_t index;
	gid_t gid;
	int named;
	int known;

	/* The primary group comes first. */
	*count = 0;
	if (capacity == 0U)
		return E2BIG;

	/* The primary group comes first. */
	groups[0] = primary;
	used = 1U;

	/* Each line, the last one with or without its end. */
	line = text;
	end = text + length;
	while (line < end) {
		newline = memchr(line, '\n', (size_t)(end - line));
		line_end = newline;
		if (newline == NULL)
			line_end = end;

		/* Only the lines that list the user count. */
		named = groups_line_names(line, (size_t)(line_end - line), name, &gid);
		if (named) {
			/* A group counted already is not counted twice. */
			known = 0;
			for (index = 0; index < used; index++) {
				if (groups[index] == gid)
					known = 1;
			}

			/* A new one, if there is room for it. */
			if (!known) {
				if (used == capacity)
					return E2BIG;

				/* The group joins the list. */
				groups[used] = gid;
				used++;
			}
		}

		/* The next line. */
		line = line_end;
		if (newline != NULL)
			line++;
	}

	/* Succeeded: every group of the user. */
	*count = used;
	return 0;
}

/*
 * Reads the group file and collects the groups of a user.
 */
int
groups_read(
	const char *name,
	gid_t primary,
	gid_t *groups,
	size_t capacity,
	size_t *count)
{
	size_t length;
	int error;

	/* The whole file, or a failure: a part of it could miss a group. */
	*count = 0;
	error = account_file_read(ACCOUNT_GROUP_FILE, groups_text, sizeof(groups_text), &length);
	if (error != 0)
		return error;

	/* The groups in it. */
	error = groups_collect(groups_text, length, name, primary, groups, capacity, count);
	if (error != 0)
		return error;

	/* Succeeded: the groups of the user. */
	return 0;
}

/* Tells whether one line of the group file lists the user, and gives its group ID. */
static int
groups_line_names(
	const char *line,
	size_t length,
	const char *name,
	gid_t *gid)
{
	const char *nul;
	const char *name_end;
	const char *password_end;
	const char *gid_end;
	const char *more;
	const char *members;
	const char *carriage;
	const char *end;
	size_t members_length;
	int good;
	int listed;

	/* An empty line or a comment. */
	if (length == 0U || line[0] == '#')
		return 0;

	/* The library reads the line as a string, so it ends at a NUL. */
	nul = memchr(line, '\0', length);
	if (nul != NULL)
		length = (size_t)(nul - line);

	/* The line's end. */
	end = line + length;

	/* Three colons split four fields, and there is no fifth. */
	name_end = memchr(line, ':', (size_t)(end - line));
	if (name_end == NULL)
		return 0;

	/* The end of the password. */
	password_end = memchr(name_end + 1, ':', (size_t)(end - name_end - 1));
	if (password_end == NULL)
		return 0;

	/* The end of the group ID. */
	gid_end = memchr(password_end + 1, ':', (size_t)(end - password_end - 1));
	if (gid_end == NULL)
		return 0;

	/* A colon after the members makes a fifth field. */
	more = memchr(gid_end + 1, ':', (size_t)(end - gid_end - 1));
	if (more != NULL)
		return 0;

	/* The group ID. */
	good = groups_number(password_end + 1, (size_t)(gid_end - password_end - 1), gid);
	if (!good)
		return 0;

	/* The members, which a carriage return ends. */
	members = gid_end + 1;
	members_length = (size_t)(end - members);
	carriage = memchr(members, '\r', members_length);
	if (carriage != NULL)
		members_length = (size_t)(carriage - members);

	/* Whether the caller is one of its members. */
	listed = groups_members_name(members, members_length, name);
	if (!listed)
		return 0;

	/* Succeeded: the user is a member. */
	return 1;
}

/* Tells whether a comma-separated list of members names the user, whole. */
static int
groups_members_name(
	const char *members,
	size_t length,
	const char *name)
{
	const char *member;
	const char *comma;
	const char *end;
	const char *member_end;
	size_t name_length;
	int differs;

	/* No name is not the empty member of ",,". */
	name_length = strlen(name);
	if (name_length == 0U)
		return 0;

	/* Each member between the commas. */
	member = members;
	end = members + length;
	while (member < end) {
		comma = memchr(member, ',', (size_t)(end - member));
		member_end = comma;
		if (comma == NULL)
			member_end = end;

		/* The whole name, not a part of a longer one. */
		if ((size_t)(member_end - member) == name_length) {
			differs = memcmp(member, name, name_length);
			if (differs == 0)
				return 1;
		}

		/* The next member. */
		member = member_end + 1;
	}

	/* Not listed. */
	return 0;
}

/* Reads a group ID written in decimal digits.  Returns 1 with it in *gid, or 0 when the field is not one. */
static int
groups_number(
	const char *field,
	size_t length,
	gid_t *gid)
{
	unsigned long value;
	unsigned long digit;
	size_t index;

	/* An empty field, or one too long to be a number. */
	if (length == 0U || length >= GROUPS_NUMBER_MAX)
		return 0;

	/* Digits alone, no sign and no space, never past the largest ID. */
	value = 0;
	for (index = 0; index < length; index++) {
		if (field[index] < '0' || field[index] > '9')
			return 0;

		/* The digit must keep the value within range. */
		digit = (unsigned long)(field[index] - '0');
		if (value > (GROUPS_ID_MAX - digit) / 10UL)
			return 0;

		/* The digit joins the number. */
		value = value * 10UL + digit;
	}

	/* Succeeded: the ID. */
	*gid = (gid_t)value;
	return 1;
}
