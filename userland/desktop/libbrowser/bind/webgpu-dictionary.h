/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversion of a script's value to a C struct as WebIDL converts it:
 * dictionaries, enumerations, sequences, records, numbers and strings, each
 * described by rows of a table.  It knows none of the types of an API: a
 * user writes the tables of its own dictionaries.
 *
 * A reading copies what it reads into memory of its own, so what a getter
 * does to the page's objects afterwards changes nothing that was read.  The
 * struct of a table holds no value of the script: an object a reading keeps
 * is kept by a number.  A reading that failed is ended as one that
 * succeeded is: gpu_reading_end frees everything.
 */

#ifndef KEILAND_BROWSER_BIND_WEBGPU_DICTIONARY_H
#define KEILAND_BROWSER_BIND_WEBGPU_DICTIONARY_H

#include "base/base.h"
#include "vm/vm.h"

#include <stddef.h>
#include <stdint.h>

/* The most elements of one sequence, and the most entries of one record. */
#define GPU_SEQUENCE_MOST	65536U

struct gpu_reading;
struct gpu_dictionary;

/* What a member is read as, and what its place holds. */
enum gpu_member_type {
	GPU_MEMBER_BOOLEAN,	/* uint8_t */
	GPU_MEMBER_U32,		/* uint32_t, EnforceRange */
	GPU_MEMBER_I32,		/* int32_t, EnforceRange */
	GPU_MEMBER_U64,		/* uint64_t, EnforceRange */
	GPU_MEMBER_FLOAT,	/* float */
	GPU_MEMBER_DOUBLE,	/* double */
	GPU_MEMBER_ENUM,	/* uint32_t: the value of the row of names */
	GPU_MEMBER_TEXT,	/* struct gpu_text, from a USVString */
	GPU_MEMBER_DICTIONARY,	/* the struct of the nested table, in place */
	GPU_MEMBER_SEQUENCE,	/* struct gpu_sequence of the element row */
	GPU_MEMBER_RECORD,	/* struct gpu_sequence of struct gpu_entry */
	GPU_MEMBER_CUSTOM	/* what the row's function writes */
};

/* One name of an enumeration and what it is read as; a row without a name ends them. */
struct gpu_name {
	const char *name;
	uint32_t value;
};

/* The page's text as UTF-8, from the reading's memory, with a NUL after its length. */
struct gpu_text {
	char *bytes;
	size_t length;
};

/* The elements of a sequence, count of the element's size. */
struct gpu_sequence {
	void *items;
	uint32_t count;
};

/*
 * One entry of a record: its key, and its value of the element row's type in
 * the reading's memory, or NULL for null or undefined of a nullable row.
 */
struct gpu_entry {
	struct gpu_text key;
	void *value;
};

/*
 * One member of a dictionary; a table ends with a row without a name.  A
 * row may also describe an element of a sequence or a record, or one
 * argument of a native, and then its name is for the messages alone, or
 * NULL.
 *
 * The size of an element is that of its type; of a custom element it is
 * inner->size, or that of one pointer where the row has no inner.  The
 * elements of a sequence are moved by their bytes as it grows, so a custom
 * one holds no address of itself.
 *
 * The value a custom function is given is a copy the collector does not
 * write: a function that calls anything that may collect pins it first
 * (vm_pin_argument).
 */
struct gpu_member {
	const char *name;
	enum gpu_member_type type;
	uint8_t required;
	uint8_t nullable;		/* null is as if it were left out */
	uint16_t place;			/* of the value in the struct */
	uint16_t present;		/* of a uint8_t told whether it was given; 0 for none */
	uint64_t otherwise;		/* the value when it is left out, of a whole number (a float takes it too), a boolean or an enum */
	const struct gpu_name *names;	/* of an enum */
	const struct gpu_dictionary *inner;	/* of a dictionary */
	const struct gpu_member *element;	/* of a sequence or a record: a row without a name */
	int (*custom)(struct gpu_reading *reading, vm_value value, void *place);
};

/*
 * A dictionary of WebIDL.  The members of the dictionary it inherits from,
 * if any, are read first, into the start of the same struct.
 */
struct gpu_dictionary {
	const char *name;
	const struct gpu_member *members;	/* its own, in the order they are read (by code units of their names) */
	size_t size;				/* of the struct */
	const struct gpu_dictionary *inherited;	/* NULL for none */
};

/*
 * One reading: what it allocated, and the objects it keeps alive until it
 * ends.  What follows the function's name is private.
 */
struct gpu_reading {
	struct vm_realm *realm;
	const char *function;		/* for the messages */

	/* The copies of what was read. */
	struct wb_arena memory;

	/* The kept values (vm_value), a root of the heap once rooted is set. */
	struct wb_vector kept;
	int rooted;

	/* The dictionary and member being read, for the messages; NULL outside them. */
	const char *dictionary;
	const char *member;
};

/* Begins a reading for a function of the script's API, named in its messages. */
void gpu_reading_begin(struct gpu_reading *reading, struct vm_realm *realm, const char *function);

/*
 * Reads a value as a dictionary into place, a struct of dictionary->size
 * bytes.  0, VM_THROWN (a TypeError or what the page's code threw) or ENOMEM.
 */
int gpu_reading_dictionary(struct gpu_reading *reading, const struct gpu_dictionary *dictionary, vm_value value, void *place);

/*
 * Reads one value, as an argument of a native, by a row: undefined, and null
 * of a nullable row, is as a member left out.  The value goes to
 * place + member->place.  0, VM_THROWN or ENOMEM.
 */
int gpu_reading_value(struct gpu_reading *reading, const struct gpu_member *member, vm_value value, void *place);

/* Memory that goes with the reading, all zero, or NULL. */
void *gpu_reading_memory(struct gpu_reading *reading, size_t size);

/*
 * Keeps a value alive until the reading ends, and gives its number, to look
 * the value up again when the handles are taken.  A number is never 0, so a
 * place left zero says that nothing was kept there.
 */
int gpu_reading_keep(struct gpu_reading *reading, vm_value value, uint32_t *number);

/* The value of a number gpu_reading_keep gave, where it is now; undefined for another number. */
vm_value gpu_reading_kept(const struct gpu_reading *reading, uint32_t number);

/*
 * Throws the TypeError of a value the reading refuses, naming the function,
 * the dictionary and the member being read; problem says what is wrong
 * ("is not a GPUBuffer").  For the functions of custom rows.
 */
int gpu_reading_refuse(struct gpu_reading *reading, const char *problem);

/* Frees what the reading allocated and keeps, after a success and after a failure alike. */
void gpu_reading_end(struct gpu_reading *reading);

#endif
