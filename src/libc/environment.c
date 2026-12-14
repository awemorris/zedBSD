/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the process environment: environ, getenv, setenv, unsetenv,
 * putenv and clearenv.
 */

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "environment-internal.h"

/*
 * The process environment, a NULL-terminated array of NAME=VALUE strings.
 *
 * It is the array the kernel passed at start-up until a variable is set, and
 * then the array libc allocated.  A program may also assign its own array;
 * the next setenv or putenv copies it into libc's array.
 */
char **environ;

/*
 * The array libc allocated for the environment, or NULL before the first
 * setenv or putenv.
 *
 * It holds environment_capacity entries and a terminator.  It is used and
 * changed only with the environment lock held.
 */
static char **environment_array;

/*
 * How many entries environment_array can hold, not counting its terminator.
 *
 * It is zero while environment_array is NULL.
 */
static size_t environment_capacity;

/*
 * The empty environment, used for a process started without one and after
 * clearenv before libc has an array of its own.
 *
 * Its one element is NULL for the life of the process.
 */
static char *environment_empty[1];

/*
 * The environment lock of the thread library.
 *
 * It is weak because a program without threads does not link the thread
 * library; a null test at each call then means that no lock is needed.
 */
extern void __libc_environment_lock(void) __attribute__((weak));
extern void __libc_environment_unlock(void) __attribute__((weak));

static void environment_lock(void);
static void environment_unlock(void);
static int environment_valid_name(const char *name);
static int environment_name(const char *entry, const char *name);
static size_t environment_count(void);
static int environment_adopt(void);
static int environment_grow(void);
static size_t environment_slot(const char *name, size_t name_length, int *found);

/*
 * Makes the kernel's array the environment.
 *
 * Nothing is copied, so the environment has as many variables as the kernel
 * passed.  The array is copied the first time a variable is set.
 */
void
environment_start(
	char **envp)
{
	/* The environment is the kernel's array until a variable is set. */
	environ = environment_empty;
	if (envp != NULL)
		environ = envp;
}

/*
 * Implements the getenv operation.
 *
 * The value is the one in the environment's entry itself, as the other
 * C libraries give it: programs keep a value while they read another
 * variable, or while another thread sets one.  So that a value stays
 * readable for the life of the process, setenv, putenv, unsetenv and
 * clearenv never free a string they replace (a small leak of the strings
 * a program replaces, as in glibc).
 */
char *
getenv(
	const char *name)
{
	size_t i;
	char *result;
	int valid;
	int matches;

	/* Refuses a name that no variable can have. */
	valid = environment_valid_name(name);
	if (!valid)
		return NULL;

	/* Looks for the value of the variable's entry. */
	result = NULL;
	environment_lock();
	for (i = 0; environ != NULL && environ[i] != NULL; i++) {
		matches = environment_name(environ[i], name);
		if (matches) {
			result = strchr(environ[i], '=') + 1;
			break;
		}
	}

	environment_unlock();

	/* Returns the value, or NULL for a variable not set. */
	return result;
}

/*
 * Implements the setenv operation.
 */
int
setenv(
	const char *name,
	const char *value,
	int overwrite)
{
	size_t name_length;
	size_t value_length;
	char *entry;
	size_t slot;
	int found;
	int valid;
	int failed;

	/* Refuses a name that no variable can have, and a missing value. */
	valid = environment_valid_name(name);
	if (!valid || value == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* The entry is NAME=VALUE with its terminator. */
	name_length = strlen(name);
	value_length = strlen(value);

	/* Refuses an entry whose length does not fit in memory. */
	if (name_length > SIZE_MAX - value_length - 2U) {
		errno = ENOMEM;

		/* Reports operation failure. */
		return -1;
	}

	/* The environment is libc's own array before it changes. */
	environment_lock();
	failed = environment_adopt();
	if (failed) {
		environment_unlock();
		errno = ENOMEM;

		/* Reports operation failure. */
		return -1;
	}

	/* The variable's own slot, or the end of the environment. */
	slot = environment_slot(name, name_length, &found);

	/* An existing variable is kept unless the caller overwrites it. */
	if (found && !overwrite) {
		environment_unlock();

		/* Reports successful completion. */
		return 0;
	}

	/* A new variable needs a free slot, so a full array grows. */
	if (!found && slot == environment_capacity) {
		failed = environment_grow();
		if (failed) {
			environment_unlock();
			errno = ENOMEM;

			/* Reports operation failure. */
			return -1;
		}
	}

	/* Allocates the entry. */
	entry = malloc(name_length + value_length + 2U);
	if (entry == NULL) {
		environment_unlock();
		errno = ENOMEM;

		/* Reports operation failure. */
		return -1;
	}

	/* Writes NAME=VALUE. */
	memcpy(entry, name, name_length);
	entry[name_length] = '=';
	memcpy(entry + name_length + 1U, value, value_length + 1U);

	/* Stores the entry; a replaced entry's string stays (getenv's values live on). */
	environ[slot] = entry;
	if (!found)
		environ[slot + 1U] = NULL;

	environment_unlock();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the unsetenv operation.
 *
 * The array is changed in place, whoever owns it, so no memory is needed and
 * the call can only fail on its argument.
 */
int
unsetenv(
	const char *name)
{
	size_t j;
	size_t i;
	int valid;
	int matches;

	/* Refuses a name that no variable can have. */
	valid = environment_valid_name(name);
	if (!valid) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Removes every entry of the variable, keeping the others in order. */
	environment_lock();
	i = 0;
	while (environ != NULL && environ[i] != NULL) {
		matches = environment_name(environ[i], name);
		if (matches) {
			/* The entry leaves the environment; its string stays (getenv's values live on). */
			for (j = i; environ[j] != NULL; j++)
				environ[j] = environ[j + 1U];
		} else {
			i++;
		}
	}

	environment_unlock();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the putenv operation.
 *
 * The caller's string itself becomes the entry.
 */
int
putenv(
	char *entry)
{
	char *equal;
	size_t slot;
	int found;
	int failed;

	/* Finds the '=' that ends the name. */
	equal = NULL;
	if (entry != NULL)
		equal = strchr(entry, '=');

	/* Refuses a string that is not NAME=VALUE. */
	if (equal == NULL || equal == entry) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* The environment is libc's own array before it changes. */
	environment_lock();
	failed = environment_adopt();
	if (failed) {
		environment_unlock();
		errno = ENOMEM;

		/* Reports operation failure. */
		return -1;
	}

	/* The variable's own slot, or the end of the environment. */
	slot = environment_slot(entry, (size_t)(equal - entry), &found);

	/* A new variable needs a free slot, so a full array grows. */
	if (!found && slot == environment_capacity) {
		failed = environment_grow();
		if (failed) {
			environment_unlock();
			errno = ENOMEM;

			/* Reports operation failure. */
			return -1;
		}
	}

	/* Stores the caller's string as the entry. */
	environ[slot] = entry;
	if (!found)
		environ[slot + 1U] = NULL;

	environment_unlock();

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the clearenv operation.
 */
int
clearenv(
	void)
{
	/*
	 * The entries leave the environment; their strings stay, so that the
	 * values getenv gave remain readable.  libc's own array is kept
	 * empty for the next setenv, and without one the empty array is used.
	 */
	environment_lock();
	if (environment_array != NULL) {
		environment_array[0] = NULL;
		environ = environment_array;
	} else {
		environ = environment_empty;
	}

	environment_unlock();

	/* Reports successful completion. */
	return 0;
}

/* Supports the environment lock operation. */
static void
environment_lock(
	void)
{
	/* Handles the libc environment lock availability. */
	if (__libc_environment_lock != NULL)
		__libc_environment_lock();
}

/* Supports the environment unlock operation. */
static void
environment_unlock(
	void)
{
	/* Handles the libc environment unlock availability. */
	if (__libc_environment_unlock != NULL)
		__libc_environment_unlock();
}

/* Tells whether NAME can be the name of a variable: not empty, no '='. */
static int
environment_valid_name(
	const char *name)
{
	char *equal;

	/* A missing or empty name is no variable's. */
	if (name == NULL || name[0] == '\0')
		return 0;

	/* A name with '=' is no variable's. */
	equal = strchr(name, '=');
	if (equal != NULL)
		return 0;

	/* A plain name. */
	return 1;
}

/* Tells whether ENTRY is the entry of the variable NAME. */
static int
environment_name(
	const char *entry,
	const char *name)
{
	size_t length;
	int same;

	/* A missing entry or name matches nothing. */
	if (entry == NULL || name == NULL)
		return 0;

	/* The entry matches when it begins with NAME and '='. */
	length = strlen(name);
	same = strncmp(entry, name, length) == 0 && entry[length] == '=';

	/* Returns the result of the comparison. */
	return same;
}

/* Counts the entries of the current environment, not counting the terminator. */
static size_t
environment_count(
	void)
{
	size_t count;

	/* A missing array has no entries. */
	if (environ == NULL)
		return 0;

	/* Counts up to the terminator. */
	count = 0;
	while (environ[count] != NULL)
		count++;

	/* Returns the count. */
	return count;
}

/*
 * Makes environ libc's own array, with the environment lock held.
 *
 * The array the kernel passed, or one the program assigned to environ, is
 * copied and left as it is.  The copy has room for more variables.  Returns
 * 0, or -1 when memory is not available.
 */
static int
environment_adopt(
	void)
{
	size_t count;
	size_t capacity;
	size_t index;
	char **array;

	/* libc's own array needs nothing. */
	if (environment_array != NULL && environ == environment_array)
		return 0;

	/* Refuses a count whose doubled room does not fit in memory. */
	count = environment_count();
	if (count > SIZE_MAX / 2U / sizeof(char *) - 2U)
		return -1;

	/* The room is twice the entries, and at least sixteen. */
	capacity = 16U;
	if (count + 1U >= 16U)
		capacity = (count + 1U) * 2U;

	/* Allocates the array with its terminator. */
	array = malloc((capacity + 1U) * sizeof(char *));
	if (array == NULL)
		return -1;

	/* Copies the entries. */
	for (index = 0; index < count; index++)
		array[index] = environ[index];

	/* Ends the array. */
	array[count] = NULL;

	/* The array of an earlier program assignment is no longer in use. */
	free(environment_array);

	/* Publishes the array. */
	environment_array = array;
	environment_capacity = capacity;
	environ = environment_array;

	/* Reports successful completion. */
	return 0;
}

/*
 * Doubles the room of libc's own array, with the environment lock held.
 *
 * It is called when the array is full.  Returns 0, or -1 when memory is not
 * available, and then the array is as it was.
 */
static int
environment_grow(
	void)
{
	size_t capacity;
	size_t index;
	char **array;

	/* Refuses a doubling that does not fit in memory. */
	if (environment_capacity > SIZE_MAX / 2U / sizeof(char *) - 2U)
		return -1;

	/* Allocates the larger array with its terminator. */
	capacity = environment_capacity * 2U;
	array = malloc((capacity + 1U) * sizeof(char *));
	if (array == NULL)
		return -1;

	/* Copies the entries. */
	for (index = 0; index < environment_capacity; index++)
		array[index] = environment_array[index];

	/* Ends the array. */
	array[environment_capacity] = NULL;

	/* The smaller array is no longer in use. */
	free(environment_array);

	/* Publishes the array. */
	environment_array = array;
	environment_capacity = capacity;
	environ = environment_array;

	/* Reports successful completion. */
	return 0;
}

/*
 * Finds the slot for the variable NAME of NAME_LENGTH bytes, with the
 * environment lock held and libc's own array in use: the index of its entry
 * (*found is 1), or the terminator's index where a new entry goes (*found is
 * 0).
 */
static size_t
environment_slot(
	const char *name,
	size_t name_length,
	int *found)
{
	size_t i;
	int same;

	/* Looks at the entries before the terminator. */
	*found = 0;
	for (i = 0; environ[i] != NULL; i++) {
		same = strncmp(environ[i], name, name_length) == 0 &&
		       environ[i][name_length] == '=';
		if (same) {
			*found = 1;

			/* The variable's own entry. */
			return i;
		}
	}

	/* The terminator, where a new entry goes. */
	return i;
}
