/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The environment of a command sudo runs, made anew.
 *
 * In this order, a later one taking the place of an earlier one of the same
 * name: the caller's variables of the terminal and the locale (with -E all of
 * the caller's), the target's HOME, SHELL, USER, LOGNAME and PATH, the command
 * line's VAR=value words, and SUDO_USER, SUDO_UID, SUDO_GID and SUDO_COMMAND.
 * With -E alone the caller's own HOME and SHELL stay.
 *
 * A value of the terminal's or the locale's that a program could be made to
 * read a file or misbehave by (a control character, a value too long, a path)
 * is dropped.  -E leaves out the variables that change what a program runs
 * (LD_* and the shell's).  A caller whose rule says ALL of the commands may
 * still set those by name, as with env, so this is a guard against a slip and
 * not a boundary.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How a variable of the caller's is checked when it comes along. */
enum environment_policy {
	ENVIRONMENT_NOT_KEPT,	/* it does not come along */
	ENVIRONMENT_LOCALE,	/* the terminal's and the locale's: no path and no % */
	ENVIRONMENT_ZONE,	/* TZ: no file named */
	ENVIRONMENT_PRESERVED	/* -E's others: anything but a function */
};

/*
 * The environment being made: the strings are laid one after another in
 * storage, a slot of variables names each.  A variable that replaces an earlier
 * one takes its slot, and its string is added after the others.
 */
struct environment_builder {
	char *storage;
	size_t storage_size;
	size_t used;
	char **variables;
	size_t capacity;	/* the slots, the list's NULL not counted */
	size_t count;
};

/* The terminal's and the locale's variables that always come along; LC_* and TZ are taken too. */
static const char *const environment_kept[] = {
	"TERM",
	"COLORTERM",
	"LANG",
	"LANGUAGE"
};

/* The target's variables, set after the caller's. */
static const char *const environment_target[] = {
	"HOME",
	"SHELL",
	"USER",
	"LOGNAME",
	"PATH"
};

/* Who asked and what, set last. */
static const char *const environment_asked[] = {
	"SUDO_USER",
	"SUDO_UID",
	"SUDO_GID",
	"SUDO_COMMAND"
};

/* The names -E leaves out, besides those beginning LD_. */
static const char *const environment_left_out[] = {
	"IFS",
	"ENV",
	"BASH_ENV",
	"SHELLOPTS",
	"BASHOPTS",
	"PS4",
	"CDPATH",
	"GLOBIGNORE"
};

static int environment_inherit(const struct sudo_environment_input *input, int preserve, struct environment_builder *builder);
static int environment_assign(const struct sudo_environment_input *input, struct environment_builder *builder, const char **refused);
static int environment_report(const struct sudo_environment_input *input, struct environment_builder *builder);
static int environment_assignable(int all_commands, const char *name, size_t name_length, const char *value);
static int environment_leaves_out(const char *name, size_t name_length);
static enum environment_policy environment_policy_of(const char *name, size_t name_length, int preserve);
static int environment_named(const char *name, size_t name_length, const char *expected);
static int environment_value_good(enum environment_policy policy, const char *value);
static int environment_function(const char *value);
static int environment_name_plain(const char *name, size_t name_length);
static const char *environment_value(const struct environment_builder *builder, const char *name);
static int environment_repeated(char *const *caller, size_t index, size_t name_length);
static int environment_set_all(struct environment_builder *builder, const char *const *names, const char *const *values, size_t count);
static int environment_put(struct environment_builder *builder, const char *name, size_t name_length, const char *value);
static int environment_refuse(struct environment_builder *builder, const char *name, size_t name_length, const char **refused);

/*
 * Builds the environment of a command into variables, its strings in storage.
 */
int
sudo_environment_build(
	const struct sudo_environment_input *input,
	char *storage,
	size_t storage_size,
	char **variables,
	size_t capacity,
	const char **refused)
{
	struct environment_builder builder;
	const char *values[sizeof(environment_target) / sizeof(environment_target[0])];
	const char *kept;
	int preserve;
	int error;

	/* Nothing is refused yet. */
	*refused = NULL;

	/* -E is only for a rule that lets the caller run any command. */
	if (input->preserve && !input->all_commands)
		return EPERM;

	/* A login shell starts as at a login, whatever -E says. */
	preserve = 0;
	if (input->preserve && !input->login)
		preserve = 1;

	/* Room for the list's NULL. */
	if (capacity == 0U)
		return E2BIG;

	/* The builder begins with nothing kept. */
	builder.storage = storage;
	builder.storage_size = storage_size;
	builder.used = 0;
	builder.variables = variables;
	builder.capacity = capacity - 1U;
	builder.count = 0;

	/* The caller's variables that come along. */
	error = environment_inherit(input, preserve, &builder);
	if (error != 0)
		return error;

	/* The target's home, shell and name (twice, for the programs that read either), and the secure PATH. */
	values[0] = input->home;
	values[1] = input->shell;
	values[2] = input->user;
	values[3] = input->user;
	values[4] = input->path;

	/* -E keeps the caller's own home, unless -H asks for the target's, and shell. */
	if (preserve) {
		kept = environment_value(&builder, "HOME");
		if (kept != NULL && !input->set_home)
			values[0] = kept;

		/* The shell the list has so far. */
		kept = environment_value(&builder, "SHELL");
		if (kept != NULL)
			values[1] = kept;
	}

	/* The five variables. */
	error = environment_set_all(&builder, environment_target, values, sizeof(values) / sizeof(values[0]));
	if (error != 0)
		return error;

	/* The command line's variables. */
	error = environment_assign(input, &builder, refused);
	if (error != 0)
		return error;

	/* Who asked and what, last, so that nothing before can stand for them. */
	error = environment_report(input, &builder);
	if (error != 0)
		return error;

	/* Succeeded: the list is ended. */
	variables[builder.count] = NULL;
	return 0;
}

/* Takes the caller's variables that are kept: the first of each name, and only with a value that may come. */
static int
environment_inherit(
	const struct sudo_environment_input *input,
	int preserve,
	struct environment_builder *builder)
{
	const char *entry;
	const char *equals;
	enum environment_policy policy;
	size_t name_length;
	size_t index;
	int plain;
	int repeated;
	int good;
	int error;

	/* Each entry of the caller's environment. */
	for (index = 0; input->caller != NULL && input->caller[index] != NULL; index++) {
		/* A word without "=" is not a variable. */
		entry = input->caller[index];
		equals = strchr(entry, '=');
		if (equals == NULL)
			continue;

		/* A name that is not kept does not come along. */
		name_length = (size_t)(equals - entry);
		policy = environment_policy_of(entry, name_length, preserve);
		if (policy == ENVIRONMENT_NOT_KEPT)
			continue;

		/* An always kept name must be a plain one; -E's others may be any. */
		plain = environment_name_plain(entry, name_length);
		if (!plain && policy != ENVIRONMENT_PRESERVED)
			continue;

		/* Only the first of a name is looked at. */
		repeated = environment_repeated(input->caller, index, name_length);
		if (repeated)
			continue;

		/* A value that could mislead a program is dropped. */
		good = environment_value_good(policy, equals + 1);
		if (!good)
			continue;

		/* The variable joins. */
		error = environment_put(builder, entry, name_length, equals + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller's part is in. */
	return 0;
}

/* Takes the command line's variables, or refuses the first that may not be set. */
static int
environment_assign(
	const struct sudo_environment_input *input,
	struct environment_builder *builder,
	const char **refused)
{
	const char *entry;
	const char *value;
	size_t name_length;
	size_t index;
	int allowed;
	int error;

	/* Each "NAME=value" word. */
	for (index = 0; index < input->variable_count; index++) {
		/* A word without "=" sets nothing and is refused. */
		entry = input->variables[index];
		name_length = strcspn(entry, "=");
		value = entry + name_length;
		allowed = 0;
		if (value[0] == '=') {
			value++;
			allowed = environment_assignable(input->all_commands, entry, name_length, value);
		}

		/* One that may not be set stops the whole, and is named. */
		if (!allowed) {
			error = environment_refuse(builder, entry, name_length, refused);
			return error;
		}

		/* The variable joins, in the place of an earlier one of the name. */
		error = environment_put(builder, entry, name_length, value);
		if (error != 0)
			return error;
	}

	/* Succeeded: the command line's part is in. */
	return 0;
}

/* Sets SUDO_USER, SUDO_UID, SUDO_GID and SUDO_COMMAND. */
static int
environment_report(
	const struct sudo_environment_input *input,
	struct environment_builder *builder)
{
	const char *values[sizeof(environment_asked) / sizeof(environment_asked[0])];
	char user_number[24];
	char group_number[24];
	int error;

	/* The caller's IDs as text. */
	(void)snprintf(user_number, sizeof(user_number), "%u", (unsigned)input->sudo_uid);
	(void)snprintf(group_number, sizeof(group_number), "%u", (unsigned)input->sudo_gid);

	/* The caller's name and IDs, and the command. */
	values[0] = input->sudo_user;
	values[1] = user_number;
	values[2] = group_number;
	values[3] = input->sudo_command;
	error = environment_set_all(builder, environment_asked, values, sizeof(values) / sizeof(values[0]));
	if (error != 0)
		return error;

	/* Succeeded: the command knows who asked for it. */
	return 0;
}

/*
 * Tells whether the command line may set a variable.  A rule that says ALL of
 * the commands lets any; any other rule lets only the terminal's, the locale's
 * and TZ, with a value the caller's own could have come along with.
 */
static int
environment_assignable(
	int all_commands,
	const char *name,
	size_t name_length,
	const char *value)
{
	enum environment_policy policy;
	int good;

	/* With ALL of the commands, the variables are the caller's to choose. */
	if (all_commands)
		return 1;

	/* Otherwise only what is always kept, and only with a value that may come. */
	policy = environment_policy_of(name, name_length, 0);
	if (policy == ENVIRONMENT_NOT_KEPT)
		return 0;

	/* A value kept only when the policy takes it. */
	good = environment_value_good(policy, value);
	if (!good)
		return 0;

	/* Succeeded: it may be set. */
	return 1;
}

/* Tells whether a name is one -E leaves out; name is followed by "=" or the end. */
static int
environment_leaves_out(
	const char *name,
	size_t name_length)
{
	size_t index;
	int differs;
	int named;

	/* The run-time loader's. */
	differs = strncmp(name, "LD_", 3U);
	if (differs == 0)
		return 1;

	/* The shell's variables that change how it reads. */
	for (index = 0; index < sizeof(environment_left_out) / sizeof(environment_left_out[0]); index++) {
		named = environment_named(name, name_length, environment_left_out[index]);
		if (named)
			return 1;
	}

	/* Not left out. */
	return 0;
}

/* Says whether and how a name of the caller's comes along. */
static enum environment_policy
environment_policy_of(
	const char *name,
	size_t name_length,
	int preserve)
{
	size_t index;
	int named;
	int differs;
	int leaves_out;

	/* The terminal's and the locale's. */
	for (index = 0; index < sizeof(environment_kept) / sizeof(environment_kept[0]); index++) {
		named = environment_named(name, name_length, environment_kept[index]);
		if (named)
			return ENVIRONMENT_LOCALE;
	}

	/* The locale's categories. */
	differs = strncmp(name, "LC_", 3U);
	if (differs == 0)
		return ENVIRONMENT_LOCALE;

	/* The time zone. */
	named = environment_named(name, name_length, "TZ");
	if (named)
		return ENVIRONMENT_ZONE;

	/* Nothing else without -E. */
	if (!preserve)
		return ENVIRONMENT_NOT_KEPT;

	/* -E leaves out what changes the programs a command runs, and what has no name. */
	leaves_out = environment_leaves_out(name, name_length);
	if (leaves_out || name_length == 0)
		return ENVIRONMENT_NOT_KEPT;

	/* -E keeps the rest. */
	return ENVIRONMENT_PRESERVED;
}

/* Tells whether the name of name_length bytes is exactly the expected one. */
static int
environment_named(
	const char *name,
	size_t name_length,
	const char *expected)
{
	size_t length;
	int differs;

	/* Both the length and the bytes must match. */
	length = strlen(expected);
	if (length != name_length)
		return 0;

	/* The bytes of the two. */
	differs = memcmp(name, expected, length);
	if (differs != 0)
		return 0;

	/* Succeeded: the same name. */
	return 1;
}

/* Tells whether a value of the caller's may come along under its policy. */
static int
environment_value_good(
	enum environment_policy policy,
	const char *value)
{
	const char *found;
	size_t length;
	size_t index;
	int function;

	/* A value that a shell could read as a function. */
	function = environment_function(value);
	if (function)
		return 0;

	/* -E's others come as they are. */
	if (policy == ENVIRONMENT_PRESERVED)
		return 1;

	/* A value too long is not taken. */
	length = strlen(value);
	if (length > SUDO_ENVIRONMENT_VALUE_MAX)
		return 0;

	/* No control character. */
	for (index = 0; index < length; index++) {
		if ((unsigned char)value[index] < 0x20U || (unsigned char)value[index] == 0x7fU)
			return 0;
	}

	/* A locale or a terminal that names a file or a format. */
	if (policy == ENVIRONMENT_LOCALE) {
		found = strpbrk(value, "/%");
		if (found != NULL)
			return 0;
	}

	/* A time zone that names a file, or holds a space. */
	if (policy == ENVIRONMENT_ZONE) {
		if (value[0] == '/' || value[0] == ':')
			return 0;

		/* No step up out of the zone files. */
		found = strstr(value, "..");
		if (found != NULL)
			return 0;

		/* No space. */
		found = strchr(value, ' ');
		if (found != NULL)
			return 0;
	}

	/* Succeeded: it may come. */
	return 1;
}

/* Tells whether a value begins as a function a shell exports does. */
static int
environment_function(
	const char *value)
{
	int differs;

	/* "()" is how it begins. */
	differs = strncmp(value, "()", 2U);
	if (differs != 0)
		return 0;

	/* Succeeded: it looks like one. */
	return 1;
}

/* Tells whether a name of the caller's is of letters, digits and _ alone, and not too long. */
static int
environment_name_plain(
	const char *name,
	size_t name_length)
{
	size_t index;
	char byte;
	int plain;

	/* A name too long is not taken. */
	if (name_length > SUDO_ENVIRONMENT_NAME_MAX)
		return 0;

	/* The letters and digits of ASCII only, whatever the locale says, and _. */
	for (index = 0; index < name_length; index++) {
		byte = name[index];
		plain = 0;
		if ((byte >= 'a' && byte <= 'z') ||
		    (byte >= 'A' && byte <= 'Z') ||
		    (byte >= '0' && byte <= '9') ||
		    byte == '_')
			plain = 1;

		/* Any other byte makes it no plain name. */
		if (!plain)
			return 0;
	}

	/* Succeeded: a plain name. */
	return 1;
}

/* Returns the value a variable has so far, or NULL without one. */
static const char *
environment_value(
	const struct environment_builder *builder,
	const char *name)
{
	size_t length;
	size_t slot;
	int differs;

	/* Each variable so far. */
	length = strlen(name);
	for (slot = 0; slot < builder->count; slot++) {
		differs = strncmp(builder->variables[slot], name, length);
		if (differs == 0 && builder->variables[slot][length] == '=')
			return builder->variables[slot] + length + 1U;
	}

	/* There is none. */
	return NULL;
}

/* Tells whether an entry before the one at index has the same name. */
static int
environment_repeated(
	char *const *caller,
	size_t index,
	size_t name_length)
{
	size_t earlier;
	int differs;

	/* The "=" is compared too, so that a longer name does not count. */
	for (earlier = 0; earlier < index; earlier++) {
		differs = strncmp(caller[earlier], caller[index], name_length + 1U);
		if (differs == 0)
			return 1;
	}

	/* The first of its name. */
	return 0;
}

/* Sets each NAME to its value.  Every one of them must have one: EINVAL otherwise. */
static int
environment_set_all(
	struct environment_builder *builder,
	const char *const *names,
	const char *const *values,
	size_t count)
{
	size_t name_length;
	size_t index;
	int error;

	/* Each variable in turn. */
	for (index = 0; index < count; index++) {
		/* A command must not run without one of these. */
		if (values[index] == NULL)
			return EINVAL;

		/* The variable joins. */
		name_length = strlen(names[index]);
		error = environment_put(builder, names[index], name_length, values[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: all of them are set. */
	return 0;
}

/* Writes "NAME=value" into storage, in the place of an earlier variable of the name.  Returns 0 or E2BIG. */
static int
environment_put(
	struct environment_builder *builder,
	const char *name,
	size_t name_length,
	const char *value)
{
	char *written;
	size_t value_length;
	size_t length;
	size_t slot;
	int differs;

	/* The name, "=", the value and the end must fit what is left. */
	value_length = strlen(value);
	length = name_length + 1U + value_length + 1U;
	if (length > builder->storage_size - builder->used)
		return E2BIG;

	/* The slot of the same name, or one more. */
	for (slot = 0; slot < builder->count; slot++) {
		differs = strncmp(builder->variables[slot], name, name_length);
		if (differs == 0 && builder->variables[slot][name_length] == '=')
			break;
	}

	/* One more than there is room for. */
	if (slot == builder->count && builder->count >= builder->capacity)
		return E2BIG;

	/* The string, after the others. */
	written = builder->storage + builder->used;
	memcpy(written, name, name_length);
	written[name_length] = '=';
	memcpy(written + name_length + 1U, value, value_length + 1U);
	builder->used += length;
	builder->variables[slot] = written;
	if (slot == builder->count)
		builder->count++;

	/* Succeeded: the variable is in. */
	return 0;
}

/* Leaves the refused name in storage for the message.  Returns EPERM, or E2BIG when not even the name fits. */
static int
environment_refuse(
	struct environment_builder *builder,
	const char *name,
	size_t name_length,
	const char **refused)
{
	char *written;

	/* The name and its end. */
	if (name_length >= builder->storage_size - builder->used)
		return E2BIG;

	/* The entry goes at the end of the storage. */
	written = builder->storage + builder->used;
	memcpy(written, name, name_length);
	written[name_length] = '\0';
	*refused = written;

	/* Refused. */
	return EPERM;
}
