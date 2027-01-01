/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (c) 2025, 2026, Awe Morris
 */

/*
 * CLI: Native API Routines
 */

#include "cli-main.h"

static bool cfunc_print(NoctEnv *env);

/*
 * Mapping from a built-in CLI native function name to its C implementation.
 */
struct napi_item {
	const char *name;
	uint32_t param_count;
	const char *param[NOCT_ARG_MAX];
	bool (*cfunc)(NoctEnv *env);
};

/*
 * Table of CLI-provided native functions registered into every VM instance.
 */
static struct napi_item napi_items[] = {
	{"print", 1, {"msg"}, cfunc_print},
};

static bool serialize_printer(NoctEnv *env, char *buf, size_t size, NoctValue *value);
static bool serialize_printer_containers(NoctEnv *env, char *buf, size_t size, NoctValue *value, NoctValue *stack, NoctValue *container, NoctValue *key, NoctValue *elem);
static bool printer_append_scalar(NoctEnv *env, char *buf, size_t size, NoctValue *value, bool is_inside_obj);
static void printer_append(char *buf, size_t size, const char *text);

/*
 * Registers CLI-provided native functions into the Noct environment.
 *
 * Iterates through the static NAPI table and binds each entry so scripts
 * can call built-in CLI routines such as print().
 */
bool
register_cli_cfunc(
	NoctEnv *env)
{
	int i;
	int count;
	bool ok;

	/* Registers each built-in NAPI entry in table order. */
	count = (int)(sizeof(napi_items) / sizeof(struct napi_item));
	for (i = 0; i < count; i++) {
		ok = noct_register_cfunc(env,
					 napi_items[i].name,
					 napi_items[i].param_count,
					 napi_items[i].param,
					 napi_items[i].cfunc,
					 NULL);
		if (!ok)
			return false;
	}

	/* Succeeded: all CLI native functions are registered. */
	return true;
}

/* Implement the built-in print() native function. */
static bool
cfunc_print(
	NoctEnv *env)
{
	char buf[8192];
	NoctValue arg_val;
	int type;
	const char *text;
	bool ok;

	/* Pins one local slot to receive the message argument safely. */
	ok = noct_pin_local(env, 1, &arg_val);
	if (!ok)
		return false;

	/* Fetches the first argument passed to print(). */
	ok = noct_get_arg(env, 0, &arg_val);
	if (!ok) {
		noct_unpin_local(env, 1, &arg_val);
		return false;
	}

	/* Queries the runtime type of the argument. */
	ok = noct_get_value_type(env, &arg_val, &type);
	if (!ok) {
		noct_unpin_local(env, 1, &arg_val);
		return false;
	}

	/* Prints top-level strings directly without using the 8 KiB buffer. */
	if (type == NOCT_VALUE_STRING) {
		ok = noct_get_string(env, &arg_val, &text);
		if (!ok) {
			noct_unpin_local(env, 1, &arg_val);
			return false;
		}
#if defined(_WIN32)
		wide_printf("%s\n", text);
#else
		printf("%s\n", text);
#endif
		noct_unpin_local(env, 1, &arg_val);

		/* Succeeded: printed the top-level string argument. */
		return true;
	}

	/* Formats non-string values into the diagnostic output buffer. */
	memset(buf, 0, sizeof(buf));
	(void)serialize_printer(env, buf, sizeof(buf), &arg_val);
	wide_printf("%s\n", buf);

	/* Releases the pinned local slot before returning. */
	noct_unpin_local(env, 1, &arg_val);

	/* Succeeded: printed the formatted value. */
	return true;
}

/* Append text to the bounded print output buffer. */
static void
printer_append(
	char *buf,
	size_t size,
	const char *text)
{
	size_t used;

	/* Ignores appends when the buffer has no capacity. */
	if (size == 0)
		return;

	/* Stops appending once the buffer is already full. */
	used = strlen(buf);
	if (used >= size - 1)
		return;

	/* Copies as much of text as fits before the NUL terminator. */
	strncat(buf, text, size - used - 1);
}

/* Serialize any NoctValue into a human-readable string in buf. */
static bool
serialize_printer(
	NoctEnv *env,
	char *buf,
	size_t size,
	NoctValue *value)
{
	NoctValue stack;
	NoctValue container;
	NoctValue key;
	NoctValue elem;
	bool ok;

	/* Ignores serialization when the output buffer has no capacity. */
	if (size == 0)
		return true;

	/* Initializes and pins the four local GC roots used for traversal. */
	memset(&stack, 0, sizeof(stack));
	memset(&container, 0, sizeof(container));
	memset(&key, 0, sizeof(key));
	memset(&elem, 0, sizeof(elem));
	if (!noct_pin_local(env, 4, &stack, &container, &key, &elem))
		return false;

	/* Serializes scalar or container values using the pinned state. */
	ok = serialize_printer_containers(
		env,
		buf,
		size,
		value,
		&stack,
		&container,
		&key,
		&elem);

	/* Unpins the local GC roots on the single exit path. */
	(void)noct_unpin_local(env, 4, &stack, &container, &key, &elem);

	/* Reports whether serialization completed without an API error. */
	return ok;
}

/* Iteratively serialize containers using an explicit Noct array stack. */
static bool
serialize_printer_containers(
	NoctEnv *env,
	char *buf,
	size_t size,
	NoctValue *value,
	NoctValue *stack,
	NoctValue *container,
	NoctValue *key,
	NoctValue *elem)
{
	int type;
	int elem_type;
	size_t depth;
	size_t index;
	size_t item_count;
	const char *key_str;
	bool ok;

	/* Queries the top-level value type. */
	if (!noct_get_value_type(env, value, &type))
		return false;

	/* Serializes non-container values directly. */
	if (type != NOCT_VALUE_ARRAY && type != NOCT_VALUE_DICT) {
		ok = printer_append_scalar(env, buf, size, value, false);
		if (!ok)
			return false;

		/* Succeeded: serialized the scalar value. */
		return true;
	}

	/* Allocates the explicit traversal stack as a Noct array. */
	if (!noct_make_empty_array(env, stack))
		return false;

	/* Starts traversal at the outer container and emits its opening brace. */
	*container = *value;
	index = 0;
	depth = 0;
	if (type == NOCT_VALUE_ARRAY) {
		printer_append(buf, size, "[");
	} else {
		printer_append(buf, size, "{");
	}

	/* Walks nested arrays and dictionaries until the buffer fills or finishes. */
	while (strlen(buf) < size - 1) {
		/* Reads the current container type and current item count on each step. */
		if (!noct_get_value_type(env, container, &type))
			return false;
		if (type == NOCT_VALUE_ARRAY) {
			if (!noct_get_array_size(env, container, &item_count))
				return false;
		} else if (type == NOCT_VALUE_DICT) {
			if (!noct_get_dict_size(env, container, &item_count))
				return false;
		} else {
			return false;
		}

		/* Closes the container and pops the parent frame at the end. */
		if (index >= item_count) {
			if (type == NOCT_VALUE_ARRAY) {
				printer_append(buf, size, "]");
			} else {
				printer_append(buf, size, "}");
			}
			if (depth == 0)
				break;

			/* Restores the parent container and continuation index. */
			depth--;
			if (!noct_get_array_elem(env, stack, 2 * depth, container))
				return false;
			if (!noct_get_array_elem(env, stack, 2 * depth + 1, key))
				return false;
			if (!noct_get_size_t(env, key, &index))
				return false;
			continue;
		}

		/* Emits the element separator before subsequent entries. */
		if (index > 0)
			printer_append(buf, size, ", ");

		/* Reads the next item and emits dictionary keys before values. */
		if (type == NOCT_VALUE_ARRAY) {
			if (!noct_get_array_elem(env, container, index, elem))
				return false;
		} else {
			if (!noct_get_dict_by_index(env, container, index, key, elem))
				return false;
			if (!noct_get_string(env, key, &key_str))
				return false;
			printer_append(buf, size, key_str);
			printer_append(buf, size, ": ");
		}
		index++;

		/* Pushes nested containers onto the stack or appends scalar items. */
		if (!noct_get_value_type(env, elem, &elem_type))
			return false;
		if (elem_type == NOCT_VALUE_ARRAY || elem_type == NOCT_VALUE_DICT) {
			if (!noct_set_array_elem(env, stack, 2 * depth, container))
				return false;
			if (!noct_make_int_long(env, key, index))
				return false;
			if (!noct_set_array_elem(env, stack, 2 * depth + 1, key))
				return false;
			depth++;
			*container = *elem;
			index = 0;
			if (elem_type == NOCT_VALUE_ARRAY) {
				printer_append(buf, size, "[");
			} else {
				printer_append(buf, size, "{");
			}
		} else {
			if (!printer_append_scalar(env, buf, size, elem, true))
				return false;
		}
	}

	/* Succeeded: serialized the container value into buf. */
	return true;
}

/* Append one non-container value to the bounded print output buffer. */
static bool
printer_append_scalar(
	NoctEnv *env,
	char *buf,
	size_t size,
	NoctValue *value,
	bool is_inside_obj)
{
	int type;
	int ival;
	int64_t lval;
	float fval;
	double lfval;
	const char *sval;
	char digits[1024];
	bool ok;

	/* Inspects the value tag to select the formatting branch. */
	ok = noct_get_value_type(env, value, &type);
	if (!ok)
		return false;

	/* Formats the scalar value according to its Noct runtime type. */
	switch (type) {
	case NOCT_VALUE_INT:
		ok = noct_get_int(env, value, &ival);
		if (!ok)
			return false;
		snprintf(digits, sizeof(digits), "%d", ival);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_LONG:
		ok = noct_get_long(env, value, &lval);
		if (!ok)
			return false;
		snprintf(digits, sizeof(digits), "%" PRId64, lval);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_FLOAT:
		ok = noct_get_float(env, value, &fval);
		if (!ok)
			return false;
		snprintf(digits, sizeof(digits), "%.7g", fval);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_DOUBLE:
		ok = noct_get_double(env, value, &lfval);
		if (!ok)
			return false;
		snprintf(digits, sizeof(digits), "%.15g", lfval);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_STRING:
		ok = noct_get_string(env, value, &sval);
		if (!ok)
			return false;
		if (is_inside_obj)
			printer_append(buf, size, "\"");
		printer_append(buf, size, sval);
		if (is_inside_obj)
			printer_append(buf, size, "\"");
		break;
	case NOCT_VALUE_FUNC:
		printer_append(buf, size, "<func>");
		break;
	case NOCT_VALUE_PACKED:
	default:
		break;
	}

	/* Succeeded: appended the scalar representation to buf. */
	return true;
}
