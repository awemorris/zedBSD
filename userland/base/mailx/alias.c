/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Aliases and alternate addresses of the mailx utility.
 *
 * An alias is a name that stands for a list of addresses when it is used as a
 * whole address in an outgoing message.  The members of an alias may be
 * aliases too, which are expanded in turn to a limited depth, and a member
 * that begins with a backslash is never expanded.  The alternate addresses
 * are other names of the user, which are not wanted among the recipients of a
 * reply.
 */

#include "userland/base/mailx/mailx.h"

#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * One alias: its name and the addresses it stands for.
 */
struct alias {
	char *name;
	struct mx_list members;
};

/*
 * The aliases, in the order of their names.
 *
 * It is filled by the alias command, normally in a start-up file, and lives
 * as long as the program.
 */
static struct alias *aliases;

/* How many aliases there are. */
static size_t alias_count;

/* How many aliases the array has room for. */
static size_t alias_capacity;

/*
 * The other names of the user.
 *
 * The alternates command adds to it.  An address in it is not the address of
 * a person other than the user.
 */
static struct mx_list alternates;

static size_t find_alias(const char *name, int *found);
static void expand_one(const char *address, int depth, int from_alias, struct mx_list *raw);
static int same_recipient(const char *first, const char *second);

/*
 * Adds addresses to an alias, making the alias if it is new.
 */
void
mx_alias_add(
	const char *name,
	const struct mx_list *addresses)
{
	size_t position;
	size_t index;
	int found;

	/* Finds the alias, or the place a new one goes. */
	position = find_alias(name, &found);

	/* Makes a new alias when there is none by this name. */
	if (!found) {
		if (alias_count >= alias_capacity) {
			if (alias_capacity == 0)
				alias_capacity = 16;
			else
				alias_capacity *= 2;

			/* Takes the larger array. */
			aliases = mx_realloc(aliases, alias_capacity * sizeof(*aliases));
		}

		/* Opens a gap that keeps the names in order. */
		if (position < alias_count)
			memmove(aliases + position + 1, aliases + position, (alias_count - position) * sizeof(*aliases));

		/* Puts the new alias in the gap. */
		aliases[position].name = mx_strdup(name);
		aliases[position].members.item = NULL;
		aliases[position].members.count = 0;
		aliases[position].members.capacity = 0;
		alias_count++;
	}

	/* Adds the addresses to the members. */
	for (index = 0;
	     index < addresses->count;
	     index++)
		mx_list_add(&aliases[position].members, addresses->item[index]);
}

/*
 * Removes an alias.
 *
 * Does nothing if there is no alias by the name.
 */
void
mx_alias_remove(
	const char *name)
{
	size_t position;
	int found;

	/* Finds the alias. */
	position = find_alias(name, &found);
	if (!found)
		return;

	/* Gives back its memory. */
	free(aliases[position].name);
	mx_list_free(&aliases[position].members);

	/* Closes the gap it leaves. */
	if (position + 1 < alias_count)
		memmove(aliases + position, aliases + position + 1, (alias_count - position - 1) * sizeof(*aliases));

	/* Counts the alias out. */
	alias_count--;
}

/*
 * Writes one alias, or all of them when the name is NULL.
 *
 * Each is written as the name, a tab, and the addresses separated by blanks.
 * Gives 1 if a named alias does not exist, and 0 otherwise.
 */
int
mx_alias_list(
	FILE *out,
	const char *name)
{
	size_t position;
	size_t start;
	size_t end;
	size_t member;
	int found;

	/* Chooses what to write: the one alias, or all. */
	start = 0;
	end = alias_count;
	if (name != NULL) {
		position = find_alias(name, &found);
		if (!found)
			return 1;

		/* Narrows the choice to the one alias. */
		start = position;
		end = position + 1;
	}

	/* Writes each chosen alias. */
	for (position = start;
	     position < end;
	     position++) {
		fprintf(out, "%s\t", aliases[position].name);
		for (member = 0;
		     member < aliases[position].members.count;
		     member++) {
			if (member > 0)
				fprintf(out, " ");

			/* Writes one member. */
			fprintf(out, "%s", aliases[position].members.item[member]);
		}

		/* Ends the line of the alias. */
		fprintf(out, "\n");
	}

	/* Succeeded: what was asked for exists. */
	return 0;
}

/*
 * Replaces the aliases in a list of addresses.
 *
 * An address is replaced only when it is a whole alias name.  The members are
 * expanded in turn, to a limited depth.  When metoo is not set, the user's own
 * addresses that came out of an alias are left out, but one the user wrote is
 * kept.  An address that is given twice, as the same login name, is kept once.
 */
void
mx_alias_expand(
	const struct mx_list *in,
	struct mx_list *out)
{
	struct mx_list raw;
	size_t index;
	size_t other;
	int duplicate;
	int same;

	/* Expands each address into a list that may hold repeats. */
	raw.item = NULL;
	raw.count = 0;
	raw.capacity = 0;
	for (index = 0;
	     index < in->count;
	     index++)
		expand_one(in->item[index], 0, 0, &raw);

	/* Adds each address to the result unless the result has it. */
	for (index = 0;
	     index < raw.count;
	     index++) {
		duplicate = 0;
		for (other = 0;
		     other < out->count;
		     other++) {
			same = same_recipient(out->item[other], raw.item[index]);
			if (same)
				duplicate = 1;
		}

		/* Keeps the address that is new. */
		if (!duplicate)
			mx_list_add(out, raw.item[index]);
	}

	/* Gives back the list with the repeats. */
	mx_list_free(&raw);
}

/*
 * Adds a name to the other names of the user.
 */
void
mx_alternate_add(
	const char *name)
{
	int position;

	/* Looks for the name. */
	position = mx_list_find(&alternates, name, 1);
	if (position >= 0)
		return;

	/* Adds the name that is new. */
	mx_list_add(&alternates, name);
}

/*
 * Writes the other names of the user on one line.
 *
 * Writes nothing when there are none.
 */
void
mx_alternates_list(
	FILE *out)
{
	size_t index;

	/* Writes nothing when there is nothing to list. */
	if (alternates.count == 0)
		return;

	/* Writes the names separated by blanks. */
	for (index = 0;
	     index < alternates.count;
	     index++) {
		if (index > 0)
			fprintf(out, " ");

		/* Writes one name. */
		fprintf(out, "%s", alternates.item[index]);
	}

	/* Ends the line. */
	fprintf(out, "\n");
}

/*
 * Tells whether an address is the user's own.
 *
 * An address is the user's when it is local with the user's login name, or is
 * one of the alternates.  When allnet is set, only the login name part of an
 * address is compared with the login name and the alternates.  Gives 1 if it
 * is.
 */
int
mx_is_me(
	const char *address)
{
	char login[MX_LOGIN_MAX + 1];
	char *bare;
	char *address_login;
	char *alternate_bare;
	char *alternate_login;
	size_t index;
	const char *me;
	int local;
	int same;
	int allnet;
	int matched;

	/* Takes the forms of the address that can be compared. */
	bare = mx_address_bare(address);
	address_login = mx_address_login(address);
	local = mx_address_local(address, login);
	allnet = (mx_var_get("allnet") != NULL);
	me = mx_login();

	/* A local address with the user's login name is the user's. */
	matched = 0;
	if (local == 0) {
		same = strcmp(login, me);
		if (same == 0)
			matched = 1;
	}

	/* With allnet, the login name part decides, whatever the host. */
	if (allnet) {
		same = strcmp(address_login, me);
		if (same == 0)
			matched = 1;
	}

	/* Compares the address with each alternate. */
	for (index = 0;
	     index < alternates.count && !matched;
	     index++) {
		alternate_bare = mx_address_bare(alternates.item[index]);
		alternate_login = mx_address_login(alternates.item[index]);

		/* The whole address has to be equal, or the login name part with allnet. */
		same = mx_casecmp(alternate_bare, bare);
		if (same == 0)
			matched = 1;

		/* A local address is compared with an alternate that is a login name alone. */
		if (local == 0) {
			same = mx_casecmp(alternate_bare, login);
			if (same == 0)
				matched = 1;
		}

		/* With allnet, the login names are compared. */
		if (allnet) {
			same = mx_casecmp(alternate_login, address_login);
			if (same == 0)
				matched = 1;
		}

		/* Gives back the forms of the alternate. */
		free(alternate_bare);
		free(alternate_login);
	}

	/* Gives back the forms. */
	free(bare);
	free(address_login);

	/* Reports whether the address is the user's. */
	return matched;
}

/*
 * Gives the login name of the user running the program.
 *
 * It is the name of the real user ID, or uid followed by the number when the
 * user has no name.
 */
const char *
mx_login(void)
{
	static char name[MX_LOGIN_MAX + 24];
	struct passwd *entry;
	unsigned long number;
	size_t length;

	/* Gives the name already found. */
	if (name[0] != '\0')
		return name;

	/* Looks the user up by the real user ID. */
	number = (unsigned long)getuid();
	entry = getpwuid(getuid());

	/* Names the user by login name when there is one that is short enough. */
	length = MX_LOGIN_MAX + 1;
	if (entry != NULL && entry->pw_name != NULL)
		length = strlen(entry->pw_name);

	/* Names the user by number when there is no name to use. */
	if (length <= MX_LOGIN_MAX)
		snprintf(name, sizeof(name), "%s", entry->pw_name);
	else
		snprintf(name, sizeof(name), "uid%lu", number);

	/* Succeeded: the name of the user. */
	return name;
}

/* Finds an alias by name, or the place it would go; found tells whether it exists. */
static size_t
find_alias(
	const char *name,
	int *found)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Searches the ordered array by halves. */
	low = 0;
	high = alias_count;
	while (low < high) {
		middle = low + (high - low) / 2;
		order = strcmp(aliases[middle].name, name);
		if (order == 0) {
			*found = 1;
			return middle;
		}

		/* Goes on in the half that can hold the name. */
		if (order < 0)
			low = middle + 1;
		else
			high = middle;
	}

	/* There is no such alias; this is where it would go. */
	*found = 0;
	return low;
}

/* Expands one address into a list; from_alias is set when it is a member of an alias. */
static void
expand_one(
	const char *address,
	int depth,
	int from_alias,
	struct mx_list *raw)
{
	size_t position;
	size_t member;
	int found;
	int metoo;
	int mine;
	const char *literal;

	/* Takes an address with a leading backslash as it is, without the backslash. */
	literal = address;
	position = 0;
	if (address[0] == '\\') {
		literal = address + 1;
		found = 0;
	} else {
		position = find_alias(address, &found);
	}

	/* Expands an alias into its members, which may be aliases too, to a limited depth. */
	if (found && depth < MX_ALIAS_DEPTH) {
		for (member = 0;
		     member < aliases[position].members.count;
		     member++)
			expand_one(aliases[position].members.item[member], depth + 1, 1, raw);

		/* The members have taken the alias's place. */
		return;
	}

	/* Leaves the user out of what an alias gave, unless metoo is set. */
	metoo = (mx_var_get("metoo") != NULL);
	if (from_alias && !metoo) {
		mine = mx_is_me(literal);
		if (mine)
			return;
	}

	/* Keeps the address. */
	mx_list_add(raw, literal);
}

/* Tells whether two addresses name the same recipient: the same login on this machine, or the same address. */
static int
same_recipient(
	const char *first,
	const char *second)
{
	char first_login[MX_LOGIN_MAX + 1];
	char second_login[MX_LOGIN_MAX + 1];
	char *first_bare;
	char *second_bare;
	int first_here;
	int second_here;
	int same;

	/* Two local addresses are the same recipient when their login names are the same. */
	first_here = mx_address_local(first, first_login);
	second_here = mx_address_local(second, second_login);
	if (first_here == 0 && second_here == 0) {
		same = strcmp(first_login, second_login);
		if (same == 0)
			return 1;

		/* Different login names are different recipients. */
		return 0;
	}

	/* Other addresses are the same when the addresses proper are equal, ignoring case. */
	first_bare = mx_address_bare(first);
	second_bare = mx_address_bare(second);
	same = mx_casecmp(first_bare, second_bare);
	free(first_bare);
	free(second_bare);
	if (same == 0)
		return 1;

	/* The addresses differ. */
	return 0;
}
