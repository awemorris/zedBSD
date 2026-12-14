/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel copy of the argument and environment vectors of an exec.
 *
 * The call reads the strings of both vectors out of user memory before the
 * image is loaded, because the old address space is still the one in use and
 * the new one cannot be reached until the old one is given up.  One block of
 * strings serves both vectors.  It starts small and doubles when a string
 * does not fit, so the cost follows the size of the command line: a typical
 * exec takes one small block, and only a call with a very large command line
 * takes a block near the limit.  The offset of every string is recorded
 * rather than its address, so moving the block into a larger one does not
 * invalidate anything already copied.
 *
 * The limit is one byte budget, KERN_ARG_MAX, shared by the strings and the
 * pointer tables the new image's stack will hold (one user pointer per string
 * plus the terminating null of each vector).  Counting the tables here makes a
 * command line that cannot fit fail with E2BIG before the image is read; the
 * final decision, which also counts the executable path and the auxiliary
 * vector, stays with the stack builder.
 */

#include <kern/exec-args.h>

#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/uaccess.h>
#include <uapi/errno.h>
#include <uapi/process.h>

/*
 * The word the user's argument and environment tables are made of.
 *
 * A pointer in a user vector is read as this type, and the byte budget
 * charges this many bytes for every entry.
 */
#ifdef KERN_USER_ABI_LP64
typedef uintptr_t exec_args_word_t;
#else
typedef uint32_t exec_args_word_t;
#endif

/* The size of the string block when the first string is read, in bytes. */
#define EXEC_ARGS_INITIAL_BYTES 4096U

/* How many string offsets the offset array holds when the first is recorded. */
#define EXEC_ARGS_INITIAL_ITEMS 32U

/* The bytes the budget charges for one entry of a user pointer table. */
#define EXEC_ARGS_WORD_SIZE sizeof(exec_args_word_t)

/*
 * The terminating null entries the budget always charges: one for the
 * argument table and one for the environment table.
 */
#define EXEC_ARGS_TERMINATORS 2U

static int exec_args_grow_strings(struct exec_args *args, size_t maximum);
static int exec_args_grow_offsets(struct exec_args *args);
static int exec_args_append_string(struct exec_args *args, uintptr_t pointer);

/*
 * Prepares an object that owns nothing.
 */
void
exec_args_init(
	struct exec_args *args)
{
	/* Clears every field, so that release has nothing to give back. */
	kern_memset(args, 0, sizeof(*args));
}

/*
 * Copies one NULL-terminated string vector from user memory.
 *
 * The strings are appended to the shared block, argument vector first.  The
 * vector is refused with E2BIG when it has more entries than the budget could
 * ever hold or when the strings and tables together exceed KERN_ARG_MAX.
 */
int
exec_args_copy_vector(
	struct exec_args *args,
	uintptr_t address,
	int is_environment,
	int optional)
{
	exec_args_word_t pointer;
	size_t index;
	int error;

	/* Refuses a vector copied out of order or twice. */
	if (args == NULL)
		return EINVAL;
	if (is_environment == 0 && args->argv_copied != 0)
		return EINVAL;
	if (is_environment != 0 && args->argv_copied == 0)
		return EINVAL;
	if (is_environment != 0 && args->envp_copied != 0)
		return EINVAL;

	/* A missing vector is allowed only where the caller says so. */
	if (address == 0) {
		if (optional == 0)
			return EFAULT;

		/* Records the vector as copied and empty. */
		if (is_environment == 0)
			args->argv_copied = 1;
		else
			args->envp_copied = 1;

		/* Succeeded: an absent optional vector is an empty one. */
		return 0;
	}

	/* Copies each string until the terminating null pointer. */
	for (index = 0;
	     index < KERN_EXEC_VECTOR_MAX;
	     index++) {
		/* Reads the next pointer of the user's vector. */
		error = copyin(address + index * sizeof(pointer),
			       &pointer,
			       sizeof(pointer));
		if (error != 0)
			return error;

		/* The null pointer ends the vector, and an argument vector may not be empty. */
		if (pointer == 0) {
			if (index == 0 && optional == 0)
				return EINVAL;

			/* Records the vector as copied. */
			if (is_environment == 0)
				args->argv_copied = 1;
			else
				args->envp_copied = 1;

			/* Succeeded: the whole vector is in the block. */
			return 0;
		}

		/* Copies the string the pointer names into the block. */
		error = exec_args_append_string(args, (uintptr_t)pointer);
		if (error != 0)
			return error;

		/* Counts the string in the vector it belongs to. */
		if (is_environment == 0)
			args->argc++;
		else
			args->envc++;
	}

	/* A vector with no end within the entry limit is too large. */
	return E2BIG;
}

/*
 * Builds the pointer tables once both vectors have been copied.
 *
 * The strings no longer move after this, so the tables can hold their
 * addresses.  One allocation holds both tables: the arguments, a null, the
 * environment strings, a null.
 */
int
exec_args_finish(
	struct exec_args *args)
{
	char **table;
	size_t slots;
	size_t index;

	/* Refuses an object whose argument vector was never copied. */
	if (args == NULL || args->argv_copied == 0)
		return EINVAL;

	/* Allocates the tables for both vectors in one block. */
	slots = args->argc + 1U + args->envc + 1U;
	table = kern_malloc(slots * sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* Publishes the block, so release gives it back on any later path. */
	args->table = table;
	args->argv = table;
	args->envp = table + args->argc + 1U;

	/* Points each argument entry at its string. */
	for (index = 0;
	     index < args->argc;
	     index++)
		args->argv[index] = args->strings + args->offsets[index];
	args->argv[args->argc] = NULL;

	/* Points each environment entry at its string. */
	for (index = 0;
	     index < args->envc;
	     index++)
		args->envp[index] = args->strings + args->offsets[args->argc + index];
	args->envp[args->envc] = NULL;

	/* Succeeded: argv and envp are ready for the loader. */
	return 0;
}

/*
 * Gives back everything the object owns.
 */
void
exec_args_release(
	struct exec_args *args)
{
	/* Gives back the table block. */
	if (args->table != NULL)
		kern_free(args->table);

	/* Gives back the offset array. */
	if (args->offsets != NULL)
		kern_free(args->offsets);

	/* Gives back the string block. */
	if (args->strings != NULL)
		kern_free(args->strings);

	/* Leaves the object owning nothing, so a second release is harmless. */
	kern_memset(args, 0, sizeof(*args));
}

/*
 * Grows the string block to hold more strings.
 *
 * The block doubles, but never past maximum, the size at which the byte
 * budget is spent.  The strings already copied move with it; their offsets
 * are unchanged.
 */
static int
exec_args_grow_strings(
	struct exec_args *args,
	size_t maximum)
{
	char *block;
	size_t new_capacity;

	/* Chooses the next size: the initial block, or twice the current one. */
	new_capacity = args->capacity * 2U;
	if (args->capacity == 0)
		new_capacity = EXEC_ARGS_INITIAL_BYTES;

	/* Never grows beyond what the budget could use. */
	if (new_capacity > maximum)
		new_capacity = maximum;

	/* Refuses a block that would not be larger than the one in hand. */
	if (new_capacity <= args->capacity)
		return E2BIG;

	/* Allocates the larger block. */
	block = kern_malloc(new_capacity);
	if (block == NULL)
		return ENOMEM;

	/* Moves the strings copied so far into the larger block. */
	if (args->used != 0)
		kern_memcpy(block, args->strings, args->used);

	/* Replaces the old block with the new one. */
	if (args->strings != NULL)
		kern_free(args->strings);
	args->strings = block;
	args->capacity = new_capacity;

	/* Succeeded: the block has room for more strings. */
	return 0;
}

/*
 * Grows the array of string offsets to hold more items.
 */
static int
exec_args_grow_offsets(
	struct exec_args *args)
{
	size_t *offsets;
	size_t new_capacity;

	/* Chooses the next size: the initial array, or twice the current one. */
	new_capacity = args->offset_capacity * 2U;
	if (args->offset_capacity == 0)
		new_capacity = EXEC_ARGS_INITIAL_ITEMS;

	/* Allocates the larger array. */
	offsets = kern_malloc(new_capacity * sizeof(*offsets));
	if (offsets == NULL)
		return ENOMEM;

	/* Moves the offsets recorded so far into the larger array. */
	if (args->item_count != 0)
		kern_memcpy(offsets, args->offsets, args->item_count * sizeof(*offsets));

	/* Replaces the old array with the new one. */
	if (args->offsets != NULL)
		kern_free(args->offsets);
	args->offsets = offsets;
	args->offset_capacity = new_capacity;

	/* Succeeded: the array has room for more items. */
	return 0;
}

/*
 * Copies one user string onto the end of the block.
 *
 * The room the string may take is what the budget has left after the
 * pointer table entry this string will need.  The read is tried in the space
 * the block has; when the string is longer than that space and the budget
 * still has room, the block grows and the string is read again from its start.
 */
static int
exec_args_append_string(
	struct exec_args *args,
	uintptr_t pointer)
{
	size_t table_bytes;
	size_t limit;
	size_t room;
	size_t available;
	size_t length;
	int error;

	/*
	 * Charges the pointer table for this item and the two terminators, then
	 * finds how many string bytes the budget still allows.  A string needs at
	 * least its terminator.
	 */
	table_bytes = (args->item_count + 1U + EXEC_ARGS_TERMINATORS) *
		      EXEC_ARGS_WORD_SIZE;
	if (table_bytes >= KERN_ARG_MAX)
		return E2BIG;
	limit = KERN_ARG_MAX - table_bytes;
	if (args->used >= limit)
		return E2BIG;
	room = limit - args->used;

	/* Makes room in the offset array for this item. */
	if (args->item_count == args->offset_capacity) {
		error = exec_args_grow_offsets(args);
		if (error != 0)
			return error;
	}

	/* Reads the string, growing the block each time it does not fit. */
	for (;;) {
		/* The space the read may use: what the block has, within the budget. */
		available = args->capacity - args->used;
		if (available > room)
			available = room;

		/* Reads the string into that space when there is any. */
		if (available != 0) {
			error = copyinstr(pointer,
					  args->strings + args->used,
					  available,
					  &length);
			if (error == 0)
				break;
			if (error != ENAMETOOLONG)
				return error;
		}

		/* The string needs more than the budget allows. */
		if (args->capacity - args->used >= room)
			return E2BIG;

		/* The string is longer than the block's space, so the block grows. */
		error = exec_args_grow_strings(args, args->used + room);
		if (error != 0)
			return error;
	}

	/* Records where the string starts and takes its bytes into the block. */
	args->offsets[args->item_count] = args->used;
	args->used += length;
	args->item_count++;

	/* Succeeded: the string is in the block. */
	return 0;
}
