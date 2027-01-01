/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * Noct Programming Language
 * Copyright (C) 2025, 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Console API.
 */

#include <noct/noct.h>

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static const char *console_print_param[NOCT_ARG_MAX] = {
	"msg"
};

static bool register_console_pinned(NoctEnv *env, NoctValue *dict);
static bool cfunc_Console_print(NoctEnv *env);
static bool serialize_printer(NoctEnv *env, char *buf, size_t size, NoctValue *value);
static bool serialize_printer_containers(NoctEnv *env, char *buf, size_t size, NoctValue *value, NoctValue *stack, NoctValue *container, NoctValue *key, NoctValue *elem);
static bool printer_append_scalar(NoctEnv *env, char *buf, size_t size, NoctValue *value, bool is_inside_obj);
static void printer_append(char *buf, size_t size, const char *text);
static int console_wide_printf(const char *format, ...);

/*
 * Registers the Console API functions.
 */
NOCT_DLL
bool
noct_register_api_console(
	NoctEnv *env)
{
	NoctValue dict;
	bool result;

	/* Initializes the dictionary before exposing it as a GC root. */
	memset(&dict, 0, sizeof(dict));

	/* Roots the Console dictionary during registration. */
	if (!noct_pin_local(env, 1, &dict))
		return false;

	/* Registers the Console API while the dictionary remains rooted. */
	result = register_console_pinned(env, &dict);

	/* Releases the dictionary root after registration. */
	(void)noct_unpin_local(env, 1, &dict);

	/* Reports the Console API registration result. */
	return result;
}

/* Registers the Console API functions while the dictionary is pinned. */
static bool
register_console_pinned(
	NoctEnv *env,
	NoctValue *dict)
{
	NoctValue funcval;

	/* Creates the global Console dictionary. */
	if (!noct_make_empty_dict(env, dict))
		return false;

	/* Publishes the empty Console dictionary. */
	if (!noct_set_global(env, "Console", dict))
		return false;

	/* Registers the native Console.print function. */
	if (!noct_register_cfunc(env,
				 "Console.print",
				 1,
				 console_print_param,
				 cfunc_Console_print,
				 NULL)) {
		return false;
	}

	/* Reads the registered function value. */
	if (!noct_get_global(env, "Console.print", &funcval))
		return false;

	/* Publishes the function in the Console dictionary. */
	if (!noct_set_dict_elem_cstr(env, dict, "print", &funcval)) {
		return false;
	}

	/* Reports successful Console API registration. */
	return true;
}

/* Implements Console.print(). */
static bool
cfunc_Console_print(
	NoctEnv *env)
{
	char buf[8192];
	NoctValue value;

	/* Pins the argument while its value is serialized. */
	if (!noct_pin_local(env, 1, &value))
		return false;

	/* Reads the value to print. */
	if (!noct_get_arg(env, 0, &value)) {
		/* Releases the argument root after a failed lookup. */
		noct_unpin_local(env, 1, &value);

		/* Reports the argument lookup failure. */
		return false;
	}

	/* Serializes the value through the existing best-effort path. */
	memset(buf, 0, sizeof(buf));
	(void)serialize_printer(env, buf, sizeof(buf), &value);

	/* Writes the serialized value and its trailing newline. */
	(void)console_wide_printf("%s\n", buf);

	/* Releases the rooted argument after printing. */
	noct_unpin_local(env, 1, &value);

	/* Reports a completed print operation. */
	return true;
}

/* Serializes one value into the bounded print buffer. */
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

/* Iteratively serializes containers using an explicit Noct array stack. */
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

	/* Reads the top-level value type. */
	if (!noct_get_value_type(env, value, &type))
		return false;

	/* Serializes non-container values directly. */
	if (type != NOCT_VALUE_ARRAY && type != NOCT_VALUE_DICT) {
		ok = printer_append_scalar(env, buf, size, value, false);
		if (!ok)
			return false;

		/* Reports successful scalar serialization. */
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

	/* Reports successful container serialization. */
	return true;
}

/* Appends one non-container value to the bounded print buffer. */
static bool
printer_append_scalar(
	NoctEnv *env,
	char *buf,
	size_t size,
	NoctValue *value,
	bool is_inside_obj)
{
	const char *string_value;
	char digits[1024];
	double double_value;
	float float_value;
	int64_t long_value;
	int int_value;
	int type;

	/* Reads the scalar value representation to serialize. */
	if (!noct_get_value_type(env, value, &type))
		return false;

	/* Serializes the scalar value according to its runtime type. */
	switch (type) {
	case NOCT_VALUE_INT:
		if (!noct_get_int(env, value, &int_value))
			return false;
		snprintf(digits, sizeof(digits), "%d", int_value);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_LONG:
		if (!noct_get_long(env, value, &long_value))
			return false;
		snprintf(digits, sizeof(digits), "%" PRId64, long_value);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_FLOAT:
		if (!noct_get_float(env, value, &float_value))
			return false;
		snprintf(digits, sizeof(digits), "%.7g", float_value);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_DOUBLE:
		if (!noct_get_double(env, value, &double_value))
			return false;
		snprintf(digits, sizeof(digits), "%.15g", double_value);
		printer_append(buf, size, digits);
		break;
	case NOCT_VALUE_STRING:
		if (!noct_get_string(env, value, &string_value))
			return false;
		if (is_inside_obj)
			printer_append(buf, size, "\"");
		printer_append(buf, size, string_value);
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

	/* Reports successful scalar serialization. */
	return true;
}

/* Appends text to the bounded print output buffer. */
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

/* Writes formatted UTF-8 text to the platform console. */
static int
console_wide_printf(
	const char *format,
	...)
{
#if defined(_WIN32)
	char buf[10240];
	wchar_t wide_buf[10240];
	DWORD written;
	HANDLE output;
	int wide_length;
	size_t format_len;
#endif
	va_list ap;
	int size;

#if !defined(_WIN32)
	/* Writes the formatted message directly to standard output. */
	va_start(ap, format);
	size = vprintf(format, ap);
	va_end(ap);

	/* Reports the formatter's byte count. */
	return size;
#else
	/* Formats the complete console message in UTF-8. */
	va_start(ap, format);
	size = vsnprintf(buf, sizeof(buf), format, ap);
	va_end(ap);

	/* Preserves the trailing newline when line output is truncated. */
	if (size < 0 || (size_t)size >= sizeof(buf)) {
		buf[sizeof(buf) - 1] = '\0';
		format_len = strlen(format);
		if (format_len > 0 && format[format_len - 1] == '\n')
			buf[sizeof(buf) - 2] = '\n';
	}

	/* Converts the UTF-8 message into the Windows console buffer. */
	memset(wide_buf, 0, sizeof(wide_buf));
	(void)MultiByteToWideChar(CP_UTF8,
				  0,
				  buf,
				  -1,
				  wide_buf,
				  (int)(sizeof(wide_buf) / sizeof(wchar_t)));

	/* Resolves the output console and converted character count. */
	output = GetStdHandle(STD_OUTPUT_HANDLE);
	wide_length = lstrlenW(wide_buf);

	/* Writes the converted message through the Windows console API. */
	(void)WriteConsoleW(output, wide_buf, (DWORD)wide_length, &written, NULL);

	/* Reports the formatter's UTF-8 byte count. */
	return size;
#endif
}
