/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The variables (macros) of make.
 *
 * A variable lives in a table: the global one, or a target's own.  A
 * definition only replaces one of the same or a lower origin, so that the
 * command line beats the makefiles and the makefiles beat the
 * environment (unless -e).  The environment of a recipe is built from
 * the variables that are exported: those make was started with, whose
 * value a makefile may have replaced, those of the command line, and those
 * an export directive named.  SHELL is apart: a recipe gets the one make
 * was started with, unless an export directive named it.
 *
 * A private variable is seen where its own table is the first one looked
 * at, and nowhere inside it: not by the prerequisites of a target, nor, for
 * a global one, by any target.  A recipe has a private global one that make
 * was started with all the same, with the value it had then: it is the
 * variable of the makefile that is private, not the environment.  Those
 * whose value make itself writes are not handled so.
 */

#include "make.h"

#include <stdlib.h>
#include <string.h>

/* The global variables, which live until make ends. */
struct variable_set make_global_variables;

/* The scope of the global variables alone. */
const struct variable_scope make_global_scope = {&make_global_variables, NULL, 0};

/*
 * Set by .EXPORT_ALL_VARIABLES and by an export without a name: every
 * variable that is not built in, with a valid name, goes to the environment
 * of the recipes, but for SHELL.  Those that make sets as a makefile would
 * go too: CURDIR, MAKEFILE_LIST, MAKEOVERRIDES and MFLAGS.  A private global
 * one is not seen by a recipe, and so does not go.
 */
static int export_all;

/* SHELL in the environment make was started with, or NULL. */
static const char *environment_shell;

/*
 * How many environments of $(shell) are being built, one for the needs of
 * the other: an exported variable may run a $(shell) of its own.
 */
static int shell_environments;

/*
 * Set once a variable is private, and never cleared: a target without
 * variables of its own then needs an empty table, so that the one of what
 * needed it is not its first.
 */
static int any_private;

static unsigned hash_name(const char *name, size_t length);
static struct variable *find_in_set(struct variable_set *set, const char *name, size_t length);
static struct variable *lookup_scope(const struct variable_scope *scope, const char *name, size_t length, int inherited);
static int origin_rank(enum variable_origin origin);
static char **build_environment(const struct variable_scope *scope, const struct automatic *automatic, int plain, const char *makeflags, int recipe);
static int is_made_by_make(const char *name);
static int is_exported(const struct variable_scope *scope, const struct variable *variable);
static int is_valid_name(const char *name);
static int add_environment_entry(struct buffer *entries, const struct variable *variable, const struct expansion *context, int plain, const char *instead);
static const char *plain_value(const struct variable *variable);
static char *shell_value(const struct expansion *context, const char *command);

/*
 * Finds a variable by name in a scope, innermost table first; returns
 * NULL when no table has it.  A variable of the command line (or an
 * override) wins over a target's own of a lower origin, as GNU make
 * does.  A private one of an outer table is passed over.
 */
struct variable *
variable_lookup(
	const struct variable_scope *scope,
	const char *name,
	size_t length)
{
	struct variable *found;

	/* The scope from its first table. */
	found = lookup_scope(scope, name, length, 0);

	/* Succeeded or not: what is seen there. */
	return found;
}

/*
 * Finds a variable by name in the tables outside the one that holds a
 * given variable (for a target's += that adds to what it inherits);
 * returns NULL when none has it.
 */
struct variable *
variable_lookup_outer(
	const struct variable_scope *scope,
	const struct variable *inner)
{
	struct variable *found;
	size_t length;

	/* The table that holds the inner variable. */
	length = strlen(inner->name);
	for (;
	     scope != NULL;
	     scope = scope->parent) {
		found = find_in_set(scope->set, inner->name, length);
		if (found == inner)
			break;
	}

	/* The variable is in none of the tables. */
	if (scope == NULL)
		return NULL;

	/* Succeeded or not: the tables after it, which inherit nothing private. */
	found = lookup_scope(scope->parent, inner->name, length, 1);
	return found;
}

/*
 * Defines a variable in a table, unless it is there already from an
 * origin that takes precedence; returns the variable as it stands.  A value
 * that is replaced while it is being expanded stays allocated.
 */
struct variable *
variable_set_value(
	struct variable_set *set,
	const char *name,
	const char *value,
	enum variable_flavor flavor,
	enum variable_origin origin)
{
	struct variable *variable;
	size_t length;
	unsigned chain;
	int old_rank;
	int new_rank;

	/* An existing variable is replaced only from the same or a higher origin. */
	length = strlen(name);
	variable = find_in_set(set, name, length);
	if (variable != NULL) {
		old_rank = origin_rank(variable->origin);
		new_rank = origin_rank(origin);
		if (new_rank < old_rank)
			return variable;

		/* A value whose expansion assigns to its own variable is read further. */
		if (!variable->expanding)
			free(variable->value);
		variable->value = make_strdup(value);
		variable->flavor = flavor;
		variable->origin = origin;
		return variable;
	}

	/* A new variable at the head of its chain. */
	chain = hash_name(name, length);
	variable = make_malloc(sizeof(*variable));
	memset(variable, 0, sizeof(*variable));
	variable->name = make_strdup(name);
	variable->value = make_strdup(value);
	variable->flavor = flavor;
	variable->origin = origin;
	variable->next = set->chains[chain];
	set->chains[chain] = variable;

	/* Succeeded: the new variable. */
	return variable;
}

/*
 * Takes a global variable away, as if it was never set, unless it is from
 * an origin that takes precedence.  It stays allocated, as it may be being
 * expanded.
 */
void
variable_undefine(
	const char *name,
	enum variable_origin origin)
{
	struct variable **link;
	struct variable *variable;
	size_t length;
	unsigned chain;
	int old_rank;
	int new_rank;

	/* The variable, if there is one that the origin may replace. */
	length = strlen(name);
	variable = find_in_set(&make_global_variables, name, length);
	if (variable == NULL)
		return;
	old_rank = origin_rank(variable->origin);
	new_rank = origin_rank(origin);
	if (new_rank < old_rank)
		return;

	/* What leads to it in its chain leads past it. */
	chain = hash_name(name, length);
	link = &make_global_variables.chains[chain];
	while (*link != variable)
		link = &(*link)->next;
	*link = variable->next;
}

/*
 * Marks a variable of a table, if it is there, as one that goes to the
 * environment of the recipes (1) or stays in make (-1).
 */
void
variable_set_export(
	struct variable_set *set,
	const char *name,
	int export)
{
	struct variable *variable;
	size_t length;

	/* The variable of that table alone. */
	length = strlen(name);
	variable = find_in_set(set, name, length);
	if (variable != NULL)
		variable->export_state = export;
}

/*
 * Marks a variable of a table as private, unless it is from an origin
 * above that of the assignment that said so: an assignment that was
 * ignored marks nothing.
 */
void
variable_set_private(
	struct variable_set *set,
	const char *name,
	enum variable_origin origin)
{
	struct variable *variable;
	size_t length;
	int old_rank;
	int new_rank;

	/* The variable of that table alone. */
	length = strlen(name);
	variable = find_in_set(set, name, length);
	if (variable == NULL)
		return;
	old_rank = origin_rank(variable->origin);
	new_rank = origin_rank(origin);
	if (new_rank < old_rank)
		return;

	/* The mark stays, whatever is assigned later; the targets are to know there is one. */
	variable->is_private = 1;
	any_private = 1;
}

/* Reports whether any variable is private. */
int
variable_has_private(
	void)
{
	/* One was, at the least. */
	if (any_private)
		return 1;

	/* None. */
	return 0;
}

/*
 * Carries out an assignment with one of the operators =, :=, +=, ?= and
 * != (the value is the text after the operator, unexpanded).
 */
void
variable_assign(
	struct variable_set *set,
	const char *name,
	const char *value,
	enum assign_kind kind,
	enum variable_origin origin,
	const struct expansion *context)
{
	struct variable *existing;
	struct buffer joined;
	char *expanded;
	char *addition;
	size_t length;

	/* Chooses what the operator does with the value. */
	length = strlen(name);
	existing = find_in_set(set, name, length);
	switch (kind) {
	case ASSIGN_RECURSIVE:
		/* The text as it is, expanded when it is used. */
		variable_set_value(set, name, value, FLAVOR_RECURSIVE, origin);
		break;
	case ASSIGN_SIMPLE:
		/* The text expanded now. */
		expanded = expand(context, value);
		variable_set_value(set, name, expanded, FLAVOR_SIMPLE, origin);
		free(expanded);
		break;
	case ASSIGN_CONDITIONAL:
		/* Only a variable that is not defined at all, empty or not. */
		if (existing == NULL)
			variable_set_value(set, name, value, FLAVOR_RECURSIVE, origin);
		break;
	case ASSIGN_APPEND:
		/* A new variable is an ordinary one. */
		if (existing == NULL) {
			variable_set_value(set, name, value, FLAVOR_RECURSIVE, origin);
			break;
		}

		/* The new text, expanded now for a simple variable. */
		if (existing->flavor == FLAVOR_SIMPLE) {
			addition = expand(context, value);
		} else {
			addition = make_strdup(value);
		}

		/* The old value and the new text, with a space only between two that are not empty. */
		memset(&joined, 0, sizeof(joined));
		buffer_add_string(&joined, existing->value);
		if (existing->value[0] != '\0' && addition[0] != '\0')
			buffer_add_char(&joined, ' ');
		buffer_add_string(&joined, addition);
		free(addition);
		expanded = buffer_finish(&joined);
		variable_set_value(set, name, expanded, existing->flavor, origin);
		free(expanded);
		break;
	case ASSIGN_SHELL:
		/* The output of the command, its newlines made spaces. */
		expanded = shell_value(context, value);
		variable_set_value(set, name, expanded, FLAVOR_RECURSIVE, origin);
		free(expanded);
		break;
	default:
		break;
	}
}

/*
 * Makes a variable of each NAME=value of the environment, which stays
 * where it is.  SHELL is left out, but for the recipes: a makefile's shell
 * never comes from the environment.  So are MFLAGS and MAKEOVERRIDES, which
 * each make writes from its own options and variables.  It writes MAKEFLAGS
 * from them too, so that -e does not put that above the makefiles.
 * MAKEFILE_LIST starts empty, with -e too: the makefiles of the make above
 * are not among those this one reads.
 */
void
variable_import_environment(
	char **environment)
{
	enum variable_origin origin;
	struct variable *variable;
	const char *equals;
	const char *value;
	char *name;
	size_t index;
	int shell;
	int flags;
	int overrides;
	int all_flags;
	int makefiles;

	/* Each entry with a name before its =. */
	for (index = 0; environment[index] != NULL; index++) {
		equals = strchr(environment[index], '=');
		if (equals == NULL || equals == environment[index])
			continue;
		name = make_strndup(environment[index], (size_t)(equals - environment[index]));
		shell = strcmp(name, "SHELL");
		flags = strcmp(name, "MFLAGS");
		overrides = strcmp(name, "MAKEOVERRIDES");
		if (shell == 0)
			environment_shell = equals + 1;

		/* -e puts the environment above the makefiles. */
		origin = ORIGIN_ENVIRONMENT;
		all_flags = strcmp(name, "MAKEFLAGS");
		if (make_options.environment_overrides && all_flags != 0)
			origin = ORIGIN_ENVIRONMENT_OVERRIDE;

		/* The makefiles are listed from the first that this make reads. */
		value = equals + 1;
		makefiles = strcmp(name, "MAKEFILE_LIST");
		if (makefiles == 0) {
			value = "";
			origin = ORIGIN_ENVIRONMENT;
		}

		/* The variable, unless it is one of those left out. */
		if (shell != 0 && flags != 0 && overrides != 0) {
			variable = variable_set_value(&make_global_variables, name, value, FLAVOR_RECURSIVE, origin);
			variable->environment = equals + 1;
		}

		/* The next one. */
		free(name);
	}
}

/*
 * Builds the environment of a recipe: every exported variable visible in
 * the scope, expanded, with MAKELEVEL one deeper.  The caller frees it
 * with variable_free_environment().
 */
char **
variable_environment(
	const struct variable_scope *scope,
	const struct automatic *automatic)
{
	char **environment;

	/* All of them, expanded. */
	environment = build_environment(scope, automatic, 0, NULL, 1);

	/* Succeeded. */
	return environment;
}

/*
 * Builds the environment of a $(shell) or a !=, from the global variables.
 * An exported variable may itself be made by a $(shell), and need the
 * environment being built: it has the value make was started with there, as
 * in GNU make.  In the environment of a $(shell) that such a variable runs
 * nothing is expanded, so that several of them do not run each other over
 * and over.  makeflags, when not NULL, is the value MAKEFLAGS has in this
 * environment instead of its own; recipe is set for a $(shell) that runs once
 * the makefiles are read.  The caller frees it with
 * variable_free_environment().
 */
char **
variable_shell_environment(
	const char *makeflags,
	int recipe)
{
	char **environment;
	int plain;

	/* Whether this one is for the needs of another. */
	plain = 0;
	if (shell_environments > 0)
		plain = 1;

	/* The variables. */
	shell_environments++;
	environment = build_environment(&make_global_scope, NULL, plain, makeflags, recipe);
	shell_environments--;

	/* Succeeded. */
	return environment;
}

/* Reports whether the environment of a $(shell) is being built. */
int
variable_in_shell_environment(
	void)
{
	/* One of them, at the least. */
	if (shell_environments > 0)
		return 1;

	/* None. */
	return 0;
}

/*
 * Starts expanding what the environment of a $(shell) needs, before that is
 * built: as while it is built, a variable that needs itself has the value
 * make was started with, and a $(shell) gets an environment with nothing
 * expanded.  variable_shell_need_end() ends it.
 */
void
variable_shell_need_begin(
	void)
{
	/* One more that is for the needs of another. */
	shell_environments++;
}

/* Ends what variable_shell_need_begin() started. */
void
variable_shell_need_end(
	void)
{
	/* One fewer. */
	shell_environments--;
}

/*
 * Builds an environment from the exported variables visible in a scope.
 * With plain set none is expanded: one that needs it has the value make was
 * started with, or is left out.  A makeflags that is not NULL is what
 * MAKEFLAGS has there.  With recipe set the environment is for a recipe or
 * a $(shell) of one: a private global variable that make was started with,
 * and that no other of its name stands before, has there the value of then.
 */
static char **
build_environment(
	const struct variable_scope *scope,
	const struct automatic *automatic,
	int plain,
	const char *makeflags,
	int recipe)
{
	const struct variable_scope *table;
	struct expansion context;
	struct buffer entries;
	struct variable *variable;
	struct variable *visible;
	const char *instead;
	char **environment;
	char *cursor;
	size_t count;
	size_t index;
	size_t length;
	unsigned chain;
	int exported;
	int added;
	int compare;
	int has_shell;
	int as_started;
	int made;

	/* Variables expand in the scope of the recipe. */
	context.scope = scope;
	context.automatic = automatic;
	context.file = NULL;
	context.line = 0;

	/* Each exported variable that no inner table hides, as NAME=value and a null. */
	memset(&entries, 0, sizeof(entries));
	count = 0;
	has_shell = 0;
	for (table = scope; table != NULL; table = table->parent) {
		for (chain = 0; chain < MAKE_HASH_SIZE; chain++) {
			for (variable = table->set->chains[chain]; variable != NULL; variable = variable->next) {
				length = strlen(variable->name);
				visible = variable_lookup(scope, variable->name, length);

				/* A private global one that a recipe does not see, or must not see changed, goes as it was. */
				as_started = 0;
				if (recipe && table->set == &make_global_variables && variable->is_private && variable->environment != NULL) {
					made = is_made_by_make(variable->name);
					if (!made && (visible == NULL || visible == variable))
						as_started = 1;
				}

				/* That one unless unexport names it; any other when it is the one seen and is exported. */
				instead = NULL;
				if (as_started) {
					if (variable->export_state < 0)
						continue;
					instead = variable->environment;
				} else {
					if (visible != variable)
						continue;
					exported = is_exported(table, variable);
					if (!exported)
						continue;

					/* MAKEFLAGS as the caller has it for this environment. */
					compare = strcmp(variable->name, "MAKEFLAGS");
					if (compare == 0)
						instead = makeflags;
				}
				added = add_environment_entry(&entries, variable, &context, plain, instead);
				if (!added)
					continue;
				count++;

				/* The makefile's own SHELL is there now. */
				compare = strcmp(variable->name, "SHELL");
				if (compare == 0)
					has_shell = 1;
			}
		}
	}

	/* The SHELL make was started with, unless the makefile's own went. */
	if (environment_shell != NULL && !has_shell) {
		buffer_add_string(&entries, "SHELL=");
		buffer_add_string(&entries, environment_shell);
		buffer_add(&entries, "", 1);
		count++;
	}

	/* The array points into one block of entries; the block follows the pointers. */
	environment = make_malloc((count + 1U) * sizeof(*environment) + entries.length + 1U);
	cursor = (char *)(environment + count + 1U);
	if (entries.length > 0)
		memcpy(cursor, entries.text, entries.length);
	for (index = 0; index < count; index++) {
		environment[index] = cursor;
		length = strlen(cursor);
		cursor += length + 1U;
	}

	/* The array ends with a null pointer. */
	environment[count] = NULL;
	free(entries.text);

	/* Succeeded. */
	return environment;
}

/*
 * Frees an environment from variable_environment().
 */
void
variable_free_environment(
	char **environment)
{
	/* One block holds the array and the entries. */
	free(environment);
}

/*
 * Returns a new, empty table of variables, for a target.
 */
struct variable_set *
variable_new_set(
	void)
{
	struct variable_set *set;

	/* Every chain empty. */
	set = make_malloc(sizeof(*set));
	memset(set, 0, sizeof(*set));

	/* Succeeded. */
	return set;
}

/*
 * Frees a table of variables that variable_new_set() made, with every
 * variable in it.
 */
void
variable_free_set(
	struct variable_set *set)
{
	struct variable *variable;
	struct variable *next;
	unsigned chain;

	/* Each chain's variables. */
	for (chain = 0; chain < MAKE_HASH_SIZE; chain++) {
		for (variable = set->chains[chain]; variable != NULL; variable = next) {
			next = variable->next;
			free(variable->name);
			free(variable->value);
			free(variable);
		}
	}

	/* The table itself. */
	free(set);
}

/*
 * Exports every variable with a valid name (.EXPORT_ALL_VARIABLES).
 */
void
variable_export_all(
	void)
{
	/* is_exported() reads it. */
	export_all = 1;
}

/* Returns the hash chain of a name. */
static unsigned
hash_name(
	const char *name,
	size_t length)
{
	unsigned hash;
	size_t index;

	/* A multiplicative hash of the bytes. */
	hash = 5381U;
	for (index = 0; index < length; index++)
		hash = hash * 33U + (unsigned char)name[index];

	/* Succeeded: the chain. */
	return hash % MAKE_HASH_SIZE;
}

/* Finds a variable in one table; returns NULL when it is not there. */
static struct variable *
find_in_set(
	struct variable_set *set,
	const char *name,
	size_t length)
{
	struct variable *variable;
	unsigned chain;
	int compare;

	/* The chain of the name. */
	chain = hash_name(name, length);
	for (variable = set->chains[chain]; variable != NULL; variable = variable->next) {
		compare = strncmp(variable->name, name, length);
		if (compare == 0 && variable->name[length] == '\0')
			return variable;
	}

	/* Not in this table. */
	return NULL;
}

/*
 * variable_lookup() from a table of a scope on; inherited is set when a
 * target's or the global table stands before it, whose private variables
 * of this one and of those outside it are then not seen.
 */
static struct variable *
lookup_scope(
	const struct variable_scope *scope,
	const char *name,
	size_t length,
	int inherited)
{
	struct variable *found;
	struct variable *global;
	int hidden;

	/* Each table outward. */
	for (;
	     scope != NULL;
	     scope = scope->parent) {
		found = find_in_set(scope->set, name, length);
		hidden = 0;
		if (found != NULL && inherited && found->is_private)
			hidden = 1;

		/* What is inside a table of a target or the global one inherits from it; a function's table is no level. */
		if (!scope->of_function)
			inherited = 1;
		if (found == NULL || hidden)
			continue;

		/* A target's variable yields to the command line's, but not to a private one, which it does not inherit. */
		if (scope->set != &make_global_variables && found->origin < ORIGIN_COMMAND_LINE) {
			global = find_in_set(&make_global_variables, name, length);
			if (global != NULL && global->origin >= ORIGIN_COMMAND_LINE && !global->is_private)
				return global;
		}

		/* Succeeded: the target's variable. */
		return found;
	}

	/* No table has it. */
	return NULL;
}

/* Returns the precedence of an origin: a higher one is not replaced by a lower. */
static int
origin_rank(
	enum variable_origin origin)
{
	/* The order of the enumeration, which is the order of precedence. */
	return (int)origin;
}

/*
 * Reports whether a variable that a scope shows goes to the environment of
 * the recipes.  A target's own variable goes where the one of the same name
 * outside it goes, unless a directive says so of itself.
 */
static int
is_exported(
	const struct variable_scope *scope,
	const struct variable *variable)
{
	const struct variable *same;
	size_t length;
	int state;
	int from_environment;
	int from_command_line;
	int compare;
	int valid;

	/* The innermost export or unexport directive, and whether make was started with one of the name. */
	length = strlen(variable->name);
	state = 0;
	from_environment = 0;
	from_command_line = 0;
	for (;
	     scope != NULL;
	     scope = scope->parent) {
		same = find_in_set(scope->set, variable->name, length);
		if (same == NULL)
			continue;

		/* One further out that is private is not inherited, nor what a directive said of it; where its name came from stays. */
		if (state == 0 && (same == variable || !same->is_private))
			state = same->export_state;
		if (same->environment != NULL)
			from_environment = 1;
		if (same->command_line)
			from_command_line = 1;
	}

	/* The directive decides. */
	if (state > 0)
		return 1;
	if (state < 0)
		return 0;

	/* SHELL goes only when a directive names it. */
	compare = strcmp(variable->name, "SHELL");
	if (compare == 0)
		return 0;

	/* What came from the environment goes back out, with any value a makefile gave it. */
	if (from_environment)
		return 1;

	/* So does what came from the command line, and .EXPORT_ALL_VARIABLES takes the rest, when the shell can hold the name. */
	valid = is_valid_name(variable->name);
	if (valid && from_command_line)
		return 1;
	if (export_all && valid && variable->origin != ORIGIN_DEFAULT)
		return 1;

	/* Anything else stays in make. */
	return 0;
}

/* Reports whether make itself writes the value of a variable, whatever the environment had. */
static int
is_made_by_make(
	const char *name)
{
	static const char *const names[] = {
		"MAKEFLAGS", "MAKEOVERRIDES", "MFLAGS", "MAKELEVEL", "CURDIR", "MAKEFILE_LIST"
	};
	size_t index;
	int compare;

	/* One of the names. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		compare = strcmp(name, names[index]);
		if (compare == 0)
			return 1;
	}

	/* Another variable. */
	return 0;
}

/* Reports whether a name is one the shell can hold: letters, digits and _. */
static int
is_valid_name(
	const char *name)
{
	const char *cursor;
	char character;

	/* A letter or _ first, then letters, digits and _. */
	if (name[0] >= '0' && name[0] <= '9')
		return 0;
	for (cursor = name; *cursor != '\0'; cursor++) {
		character = *cursor;
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (character == '_')
			continue;
		return 0;
	}

	/* Succeeded: an empty name is not one. */
	if (name[0] == '\0')
		return 0;
	return 1;
}

/*
 * Appends NAME=value and a null for a variable, its value expanded, or as
 * plain_value() gives it with plain set, or instead when that is not NULL.
 * Returns 0 when there is no value.
 */
static int
add_environment_entry(
	struct buffer *entries,
	const struct variable *variable,
	const struct expansion *context,
	int plain,
	const char *instead)
{
	char level[32];
	const char *text;
	char *value;
	char *reference;
	int compare;

	/* What the caller gives goes; what no makefile replaced goes as it came, and what is in the making as it was. */
	text = instead;
	if (text == NULL && (variable->origin == ORIGIN_ENVIRONMENT || variable->origin == ORIGIN_ENVIRONMENT_OVERRIDE)) {
		text = variable->value;
	} else if (text == NULL && (plain || variable->expanding)) {
		text = plain_value(variable);
		if (text == NULL)
			return 0;
	}

	/* The name and the =. */
	buffer_add_string(entries, variable->name);
	buffer_add_char(entries, '=');

	/* A recursive make runs one level deeper. */
	compare = strcmp(variable->name, "MAKELEVEL");
	if (compare == 0) {
		snprintf(level, sizeof(level), "%d", make_level + 1);
		buffer_add_string(entries, level);
		buffer_add(entries, "", 1);
		return 1;
	}

	/* The value that is not to be expanded, then the null. */
	if (text != NULL) {
		buffer_add_string(entries, text);
		buffer_add(entries, "", 1);
		return 1;
	}

	/* The value as a reference to it would read (a target's += included), then the null. */
	reference = make_malloc(strlen(variable->name) + 4U);
	strcpy(reference, "$(");
	strcat(reference, variable->name);
	strcat(reference, ")");
	value = expand(context, reference);
	buffer_add_string(entries, value);
	free(value);
	free(reference);

	/* The null after the entry. */
	buffer_add(entries, "", 1);

	/* Succeeded: the entry is there. */
	return 1;
}

/*
 * Returns the value of a variable that is not to be expanded: its own when
 * it has no reference, else that make was started with, which may be NULL.
 */
static const char *
plain_value(
	const struct variable *variable)
{
	const char *dollar;

	/* Its own. */
	dollar = strchr(variable->value, '$');
	if (dollar == NULL || variable->flavor == FLAVOR_SIMPLE)
		return variable->value;

	/* That of the environment. */
	return variable->environment;
}

/*
 * Runs a command for !=, and returns its output with trailing newlines
 * dropped and the others made spaces.
 */
static char *
shell_value(
	const struct expansion *context,
	const char *command)
{
	char *expanded;
	char *output;
	size_t length;
	size_t index;
	int status;

	/* The command, expanded, run by the shell. */
	expanded = expand(context, command);
	output = job_shell_output(expanded, &status);
	free(expanded);

	/* Trailing newlines go. */
	length = strlen(output);
	while (length > 0 && output[length - 1U] == '\n') {
		length--;
		output[length] = '\0';
	}

	/* Each other newline becomes a space. */
	for (index = 0; index < length; index++) {
		if (output[index] == '\n')
			output[index] = ' ';
	}

	/* Succeeded: the output. */
	return output;
}
