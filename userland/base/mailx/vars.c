/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The internal variables of the mailx utility.
 *
 * A variable is a name with either no value (a Boolean that is set) or a
 * string.  The names are kept in order so that the set command can list them
 * in order.  Names that begin with a period are marks the program leaves for
 * itself and are not listed.
 */

#include "userland/base/mailx/mailx.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/*
 * One variable that is set.
 *
 * A Boolean has no string; a variable set to a string, even an empty one, has
 * one.  The list shows the difference between "name" and "name=".
 */
struct variable {
	char *name;
	char *value;
};

/*
 * The variables that are set, in the order of their names.
 *
 * It is filled by the defaults, the environment, the options and the set
 * command, and lives as long as the program.
 */
static struct variable *variables;

/* How many variables are set. */
static size_t variable_count;

/* How many variables the array has room for. */
static size_t variable_capacity;

/*
 * The variables taken from the environment at start-up.
 *
 * They are the only ones the environment may set; the rest of the environment
 * does not matter to mailx.
 */
static const char *const imported_names[] = {
	"DEAD",
	"EDITOR",
	"MBOX",
	"LISTER",
	"PAGER",
	"SHELL",
	"VISUAL"
};

static const char *canonical_name(const char *name);
static size_t find_position(const char *name, int *found);

/*
 * Sets every variable to its default.
 */
void
mx_var_defaults(void)
{
	/* Sets the Booleans that are on by default. */
	mx_var_set("asksub", NULL);
	mx_var_set("header", NULL);
	mx_var_set("save", NULL);

	/* Sets the variables that have a string by default. */
	mx_var_set("prompt", "? ");
	mx_var_set("toplines", "5");
	mx_var_set("indentprefix", "\t");
}

/*
 * Takes DEAD, EDITOR, MBOX, LISTER, PAGER, SHELL and VISUAL from the
 * environment.
 */
void
mx_var_import_environment(void)
{
	const char *value;
	size_t index;

	/* Sets each of the variables the environment has. */
	for (index = 0;
	     index < sizeof(imported_names) / sizeof(imported_names[0]);
	     index++) {
		value = getenv(imported_names[index]);
		if (value != NULL)
			mx_var_set(imported_names[index], value);
	}
}

/*
 * Gives the value of a variable.
 *
 * A Boolean that is set gives the empty string; a variable that is not set
 * gives NULL.
 */
const char *
mx_var_get(
	const char *name)
{
	const char *real_name;
	size_t position;
	int found;

	/* Looks the variable up by its one name. */
	real_name = canonical_name(name);
	position = find_position(real_name, &found);
	if (!found)
		return NULL;

	/* A Boolean has no string. */
	if (variables[position].value == NULL)
		return "";

	/* Succeeded: the string the variable was set to. */
	return variables[position].value;
}

/*
 * Sets a variable.
 *
 * A NULL value makes a Boolean.  Gives 0, or -1 after a diagnostic when the
 * name is not one a variable can have.
 */
int
mx_var_set(
	const char *name,
	const char *value)
{
	const char *real_name;
	size_t position;
	size_t index;
	int found;

	/* Refuses an empty name. */
	if (name[0] == '\0') {
		fprintf(stderr, "mailx: invalid variable name\n");
		return -1;
	}

	/* Refuses a name that has a character the set command could not give back. */
	for (index = 0;
	     name[index] != '\0';
	     index++) {
		if (name[index] == '=' || name[index] == ' ' || name[index] == '\t') {
			fprintf(stderr, "mailx: %s: invalid variable name\n", name);
			return -1;
		}
	}

	/* Finds the place of the variable, which is its own if it is set already. */
	real_name = canonical_name(name);
	position = find_position(real_name, &found);

	/* Replaces the value of a variable that is set. */
	if (found) {
		free(variables[position].value);
		variables[position].value = NULL;
		if (value != NULL)
			variables[position].value = mx_strdup(value);

		/* Succeeded: the variable has its new value. */
		return 0;
	}

	/* Makes room for one more variable. */
	if (variable_count >= variable_capacity) {
		if (variable_capacity == 0)
			variable_capacity = 32;
		else
			variable_capacity *= 2;

		/* Takes the larger array. */
		variables = mx_realloc(variables, variable_capacity * sizeof(*variables));
	}

	/* Opens a gap at the place that keeps the names in order. */
	if (position < variable_count)
		memmove(variables + position + 1, variables + position, (variable_count - position) * sizeof(*variables));

	/* Puts the new variable in the gap. */
	variables[position].name = mx_strdup(real_name);
	variables[position].value = NULL;
	if (value != NULL)
		variables[position].value = mx_strdup(value);

	/* Counts the variable in. */
	variable_count++;

	/* Succeeded: the variable is set. */
	return 0;
}

/*
 * Unsets a variable.
 *
 * Gives 0 even if the variable was not set.
 */
int
mx_var_unset(
	const char *name)
{
	const char *real_name;
	size_t position;
	int found;

	/* Looks the variable up by its one name. */
	real_name = canonical_name(name);
	position = find_position(real_name, &found);
	if (!found)
		return 0;

	/* Gives back the variable's memory. */
	free(variables[position].name);
	free(variables[position].value);

	/* Closes the gap it leaves. */
	if (position + 1 < variable_count)
		memmove(variables + position, variables + position + 1, (variable_count - position - 1) * sizeof(*variables));

	/* Counts the variable out. */
	variable_count--;

	/* Succeeded: the variable is not set any more. */
	return 0;
}

/*
 * Gives the value of a numeric variable.
 *
 * The value must be a decimal number of 0 or more; anything else, and a
 * variable that is not set, gives the fallback.
 */
long
mx_var_number(
	const char *name,
	long fallback)
{
	const char *text;
	long number;
	size_t index;
	int digit;

	/* Takes the string of the variable; a variable that is not set has no number. */
	text = mx_var_get(name);
	if (text == NULL)
		return fallback;

	/* An empty string is no number. */
	if (text[0] == '\0')
		return fallback;

	/* Reads the decimal digits, refusing anything else and a number too large. */
	number = 0;
	for (index = 0;
	     text[index] != '\0';
	     index++) {
		if (text[index] < '0' || text[index] > '9')
			return fallback;

		/* Refuses a number that would not fit. */
		digit = text[index] - '0';
		if (number > (LONG_MAX - digit) / 10)
			return fallback;

		/* Takes the digit in. */
		number = number * 10 + digit;
	}

	/* Succeeded: the number the variable holds. */
	return number;
}

/*
 * Writes every variable that is set, one per line, in the order of the names.
 *
 * A Boolean is written as its name, a variable with a string as name=string.
 * The marks the program keeps for itself are not written.
 */
void
mx_var_list(
	FILE *out)
{
	size_t index;

	/* Writes each variable that is meant to be seen. */
	for (index = 0;
	     index < variable_count;
	     index++) {
		if (variables[index].name[0] == '.')
			continue;

		/* Writes a Boolean as its name, any other variable with its string. */
		if (variables[index].value == NULL)
			fprintf(out, "%s\n", variables[index].name);
		else
			fprintf(out, "%s=%s\n", variables[index].name, variables[index].value);
	}
}

/* Gives the one name a variable goes by: ask is another name of asksub. */
static const char *
canonical_name(
	const char *name)
{
	int same;

	/* Names the synonym of asksub after it. */
	same = strcmp(name, "ask");
	if (same == 0)
		return "asksub";

	/* Every other name is its own. */
	return name;
}

/* Finds where a variable is or would go; found tells whether it is set. */
static size_t
find_position(
	const char *name,
	int *found)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Searches the ordered array by halves. */
	low = 0;
	high = variable_count;
	while (low < high) {
		middle = low + (high - low) / 2;
		order = strcmp(variables[middle].name, name);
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

	/* The variable is not set; this is where it would go. */
	*found = 0;
	return low;
}
