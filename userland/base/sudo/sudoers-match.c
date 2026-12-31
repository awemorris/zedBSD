/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the rules of /etc/sudoers say of one request.
 *
 * Every spec is looked at from the top, and the last one whose user list,
 * run-as list and command all match wins; in a list the last name that
 * matches wins, and an odd number of "!" turns it round.  A user is matched
 * by user ID and a group by group ID, the groups being those the account
 * files give, not the ones the caller's process holds.  Without a match the
 * command is refused.
 *
 * A name or a path that is not there matches nothing.  A look that fails
 * (an account file that cannot be read, a lack of memory) stops the match and
 * refuses, so that a line which forbids cannot vanish with the failure.  A
 * command's path is looked up only when its user and run-as lists match, so
 * that another user's rule cannot stop the match.
 */

#include "userland/base/sudo/sudoers.h"

#include <errno.h>
#include <limits.h>
#include <string.h>

static int match_users(const struct sudoers *rules, const struct sudoers_range *range, const char *name, uid_t uid, const gid_t *groups, size_t group_count, const struct sudoers_lookup *lookup, int *listed);
static int match_groups(const struct sudoers *rules, const struct sudoers_range *range, gid_t gid, const struct sudoers_lookup *lookup, int *listed);
static int match_member(const gid_t *groups, size_t count, gid_t gid);
static int match_runas(const struct sudoers *rules, const struct sudoers_spec *spec, const struct sudoers_request *request, const struct sudoers_lookup *lookup, int *runs);
static int match_command(const struct sudoers *rules, const struct sudoers_spec *spec, const struct sudoers_request *request, const struct sudoers_lookup *lookup, int *matches);
static int match_arguments(const struct sudoers *rules, const struct sudoers_spec *spec, char *const *arguments);

/*
 * Says what the rules say of a request.
 */
int
sudoers_match(
	const struct sudoers *rules,
	const struct sudoers_request *request,
	const struct sudoers_lookup *lookup,
	struct sudoers_answer *answer)
{
	const struct sudoers_spec *spec;
	size_t users_first;
	size_t index;
	int applies;
	int runs;
	int matches;
	int some_password;
	int looked;
	int error;

	/* Nothing is permitted until a spec says so. */
	memset(answer, 0, sizeof(*answer));
	some_password = 0;
	looked = 0;
	users_first = 0;
	applies = 0;

	/* Every spec, from the top. */
	for (index = 0; index < rules->spec_count; index++) {
		spec = &rules->specs[index];

		/* A rule's specs share its user list, which is read once. */
		if (!looked || spec->users.first != users_first) {
			error = sudoers_applies(rules, spec, request, lookup, &applies);
			if (error != 0)
				return error;

			/* The list these specs share. */
			users_first = spec->users.first;
			looked = 1;
		}

		/* A spec of another user says nothing. */
		if (!applies)
			continue;

		/* What the caller's specs hold, whatever they run as. */
		if (!spec->negated) {
			answer->listed = 1;
			if (spec->all)
				answer->any_all_commands = 1;

			/* A spec without a password. */
			if (spec->no_password)
				answer->any_no_password = 1;
			else
				some_password = 1;
		}

		/* Without a command there is nothing to permit. */
		if (request->path == NULL)
			continue;

		/* Whether this spec is of this target and command. */
		error = match_runas(rules, spec, request, lookup, &runs);
		if (error != 0)
			return error;

		/* Another target's spec says nothing. */
		if (!runs)
			continue;

		/* The command it names. */
		error = match_command(rules, spec, request, lookup, &matches);
		if (error != 0)
			return error;

		/* Another command's spec says nothing. */
		if (!matches)
			continue;

		/* The last one so far decides. */
		answer->allowed = 0;
		answer->all_commands = 0;
		answer->no_password = 0;
		if (!spec->negated) {
			answer->allowed = 1;
			answer->all_commands = spec->all;
			answer->no_password = spec->no_password;
		}
	}

	/* -v asks only when every one of them says NOPASSWD:. */
	answer->every_no_password = 0;
	if (answer->listed && !some_password)
		answer->every_no_password = 1;

	/* Succeeded: the rules have answered. */
	return 0;
}

/*
 * Tells whether a spec's user list names the caller.
 */
int
sudoers_applies(
	const struct sudoers *rules,
	const struct sudoers_spec *spec,
	const struct sudoers_request *request,
	const struct sudoers_lookup *lookup,
	int *applies)
{
	int error;

	/* The caller by name, user ID and the groups of the account files. */
	error = match_users(rules, &spec->users, request->user, request->uid, request->groups, request->group_count, lookup, applies);
	if (error != 0)
		return error;

	/* Succeeded: the answer is in *applies. */
	return 0;
}

/* Whether a list of users names one, the last name that matches deciding.  Returns 0 or errno. */
static int
match_users(
	const struct sudoers *rules,
	const struct sudoers_range *range,
	const char *name,
	uid_t uid,
	const gid_t *groups,
	size_t group_count,
	const struct sudoers_lookup *lookup,
	int *listed)
{
	const struct sudoers_item *item;
	const char *word;
	size_t index;
	uid_t found_uid;
	gid_t gid;
	int differs;
	int hit;
	int error;

	/* Not listed until a name says so. */
	*listed = 0;

	/* Every name, so that a failed look is never passed over. */
	for (index = 0; index < range->count; index++) {
		item = &rules->items[range->first + index];
		hit = 0;

		/* Everyone, a user or the members of a group. */
		if (item->kind == SUDOERS_ITEM_ALL) {
			hit = 1;
		} else if (item->kind == SUDOERS_ITEM_GROUP) {
			word = rules->text + item->name;
			error = lookup->group(word, &gid);
			if (error != 0 && error != ENOENT)
				return error;

			/* The group's members match. */
			if (error == 0)
				hit = match_member(groups, group_count, gid);
		} else {
			/* The same name, or a name of the same user ID. */
			word = rules->text + item->name;
			differs = strcmp(word, name);
			if (differs == 0) {
				hit = 1;
			} else {
				error = lookup->user(word, &found_uid);
				if (error != 0 && error != ENOENT)
					return error;

				/* A name of the caller's own ID is the caller. */
				if (error == 0 && found_uid == uid)
					hit = 1;
			}
		}

		/* A name that matches decides. */
		if (hit)
			*listed = !item->negated;
	}

	/* Succeeded: the answer is in *listed. */
	return 0;
}

/* Whether a list of groups names one group ID, the last name that matches deciding.  Returns 0 or errno. */
static int
match_groups(
	const struct sudoers *rules,
	const struct sudoers_range *range,
	gid_t gid,
	const struct sudoers_lookup *lookup,
	int *listed)
{
	const struct sudoers_item *item;
	size_t index;
	gid_t found_gid;
	int hit;
	int error;

	/* Not listed until a name says so. */
	*listed = 0;

	/* Every name of the list. */
	for (index = 0; index < range->count; index++) {
		item = &rules->items[range->first + index];
		hit = 0;
		if (item->kind == SUDOERS_ITEM_ALL) {
			hit = 1;
		} else {
			error = lookup->group(rules->text + item->name, &found_gid);
			if (error != 0 && error != ENOENT)
				return error;

			/* A group of the same ID matches. */
			if (error == 0 && found_gid == gid)
				hit = 1;
		}

		/* A name that matches decides. */
		if (hit)
			*listed = !item->negated;
	}

	/* Succeeded: the answer is in *listed. */
	return 0;
}

/* Whether a group ID is one of a list. */
static int
match_member(
	const gid_t *groups,
	size_t count,
	gid_t gid)
{
	size_t index;

	/* Each group. */
	for (index = 0; index < count; index++) {
		if (groups[index] == gid)
			return 1;
	}

	/* Not one of them. */
	return 0;
}

/* Whether a spec lets a command run as the request's target, with its group.  Returns 0 or errno. */
static int
match_runas(
	const struct sudoers *rules,
	const struct sudoers_spec *spec,
	const struct sudoers_request *request,
	const struct sudoers_lookup *lookup,
	int *runs)
{
	int own_group;
	int listed;
	int error;

	/* Refused until a case below says otherwise. */
	*runs = 0;

	/* -g may always name a group the target belongs to. */
	own_group = 0;
	if (request->group_given)
		own_group = match_member(request->target_groups, request->target_group_count, request->target_group);

	/* No list: root alone. */
	if (!spec->runas_written) {
		if (request->target_uid != 0)
			return 0;

		/* A group the target is not of is refused. */
		if (request->group_given && !own_group)
			return 0;

		/* The rule runs root as it is. */
		*runs = 1;
		return 0;
	}

	/* "()" and "(:groups)": the caller alone. */
	if (spec->runas_users.count == 0U) {
		if (request->target_uid != request->uid)
			return 0;

		/* Without -g nothing more is asked. */
		if (!request->group_given) {
			*runs = 1;
			return 0;
		}

		/* Without a list of groups, only the target's own group. */
		if (spec->runas_groups.count == 0U) {
			*runs = own_group;
			return 0;
		}

		/* The group list decides. */
		error = match_groups(rules, &spec->runas_groups, request->target_group, lookup, runs);
		if (error != 0)
			return error;

		/* A failed look is said. */
		return 0;
	}

	/* "(users)" and "(users:groups)". */
	error = match_users(rules, &spec->runas_users, request->target, request->target_uid, request->target_groups, request->target_group_count, lookup, &listed);
	if (error != 0)
		return error;

	/* A target not named is refused. */
	if (!listed)
		return 0;

	/* Without -g the users' list is all. */
	if (!request->group_given) {
		*runs = 1;
		return 0;
	}

	/* The groups of the list, when there is one. */
	listed = 0;
	if (spec->runas_groups.count != 0U) {
		error = match_groups(rules, &spec->runas_groups, request->target_group, lookup, &listed);
		if (error != 0)
			return error;
	}

	/* Named, or the target's own group. */
	if (listed || own_group)
		*runs = 1;

	/* Succeeded: the answer is in *runs. */
	return 0;
}

/* Whether a spec's command is the request's.  Returns 0 or errno. */
static int
match_command(
	const struct sudoers *rules,
	const struct sudoers_spec *spec,
	const struct sudoers_request *request,
	const struct sudoers_lookup *lookup,
	int *matches)
{
	char resolved[PATH_MAX];
	int differs;
	int error;

	/* ALL is any command with any arguments. */
	*matches = 0;
	if (spec->all) {
		*matches = 1;
		return 0;
	}

	/* The rule's path made the same way as the one that runs; one that is not there matches nothing. */
	error = lookup->path(rules->text + spec->path, resolved, sizeof(resolved));
	if (error == ENOENT)
		return 0;

	/* A failed look is said. */
	if (error != 0)
		return error;

	/* The same canonical path. */
	differs = strcmp(resolved, request->path);
	if (differs != 0)
		return 0;

	/* Then its arguments. */
	*matches = match_arguments(rules, spec, request->arguments);
	return 0;
}

/* Whether the arguments are those a spec allows. */
static int
match_arguments(
	const struct sudoers *rules,
	const struct sudoers_spec *spec,
	char *const *arguments)
{
	size_t count;
	size_t index;
	int differs;

	/* None written: any. */
	if (spec->arguments == SUDOERS_ARGUMENTS_ANY)
		return 1;

	/* How many were given. */
	count = 0;
	if (arguments != NULL) {
		while (arguments[count] != NULL)
			count++;
	}

	/* "": none. */
	if (spec->arguments == SUDOERS_ARGUMENTS_NONE) {
		if (count != 0U)
			return 0;

		/* None were given. */
		return 1;
	}

	/* The same words, as many of them. */
	if (count != spec->words.count)
		return 0;

	/* Each word in its place. */
	for (index = 0; index < count; index++) {
		differs = strcmp(rules->text + rules->words[spec->words.first + index], arguments[index]);
		if (differs != 0)
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}
