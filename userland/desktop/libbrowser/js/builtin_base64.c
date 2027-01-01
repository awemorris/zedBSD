/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The base64 and hex conversions of Uint8Array: toBase64, toHex,
 * setFromBase64 and setFromHex on the prototype, and fromBase64 and fromHex
 * on the constructor, as the language's "Uint8Array Objects" section says.
 *
 * Text is read by one function for base64 (FromBase64) and one for hex
 * (FromHex), which write into bytes of a given room and count what they
 * took, so that a bad character leaves what was read before it written.
 * The reading takes a whole group of four characters at a time while the
 * room is enough and every character is a base64 one, and goes one by one
 * otherwise.  Nothing here makes a cell between finding a view's bytes and
 * the last read or write of them.
 */

#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How the last chunk of base64 text, one of fewer than four characters, is read (the lastChunkHandling option). */
enum base64_last {
	BASE64_LOOSE,
	BASE64_STRICT,
	BASE64_STOP_BEFORE_PARTIAL
};

/* What a decoding table gives for a character that is no value: ASCII white space, the padding, anything else. */
#define BASE64_SPACE	64U
#define BASE64_PAD	65U
#define BASE64_OTHER	255U

/* The characters of the standard alphabet and of the URL one, by value. */
static const char base64_letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char base64_url_letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/* The value of each character below 256 in the standard alphabet. */
static const uint8_t base64_values[256] = {
	255, 255, 255, 255, 255, 255, 255, 255, 255,  64,  64, 255,  64,  64, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	 64, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,  62, 255, 255, 255,  63,
	 52,  53,  54,  55,  56,  57,  58,  59,  60,  61, 255, 255, 255,  65, 255, 255,
	255,   0,   1,   2,   3,   4,   5,   6,   7,   8,   9,  10,  11,  12,  13,  14,
	 15,  16,  17,  18,  19,  20,  21,  22,  23,  24,  25, 255, 255, 255, 255, 255,
	255,  26,  27,  28,  29,  30,  31,  32,  33,  34,  35,  36,  37,  38,  39,  40,
	 41,  42,  43,  44,  45,  46,  47,  48,  49,  50,  51, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255
};

/* The same for the URL alphabet. */
static const uint8_t base64_url_values[256] = {
	255, 255, 255, 255, 255, 255, 255, 255, 255,  64,  64, 255,  64,  64, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	 64, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,  62, 255, 255,
	 52,  53,  54,  55,  56,  57,  58,  59,  60,  61, 255, 255, 255,  65, 255, 255,
	255,   0,   1,   2,   3,   4,   5,   6,   7,   8,   9,  10,  11,  12,  13,  14,
	 15,  16,  17,  18,  19,  20,  21,  22,  23,  24,  25, 255, 255, 255, 255,  63,
	255,  26,  27,  28,  29,  30,  31,  32,  33,  34,  35,  36,  37,  38,  39,  40,
	 41,  42,  43,  44,  45,  46,  47,  48,  49,  50,  51, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255
};

/* The value of each hex digit below 256, BASE64_OTHER for the rest (a table keeps random text free of branches). */
static const uint8_t base64_hex_values[256] = {
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	  0,   1,   2,   3,   4,   5,   6,   7,   8,   9, 255, 255, 255, 255, 255, 255,
	255,  10,  11,  12,  13,  14,  15, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255,  10,  11,  12,  13,  14,  15, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255
};

/* The hex digits toHex writes. */
static const char base64_hex_letters[] = "0123456789abcdef";

static int base64_to_base64(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int base64_to_hex(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int base64_set_from_base64(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int base64_set_from_hex(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int base64_from_base64(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int base64_from_hex(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int base64_string_check(struct vm_realm *realm, vm_value value);
static int base64_options(struct vm_realm *realm, vm_value options);
static int base64_option_url(struct vm_realm *realm, vm_value options, int *url);
static int base64_option_last(struct vm_realm *realm, vm_value options, enum base64_last *handling);
static int base64_option(struct vm_realm *realm, vm_value options, const char *name, vm_value *value);
static int base64_read(const struct vm_text *text, const uint8_t *values, enum base64_last handling, unsigned char *output, size_t limit, size_t *read, size_t *written);
static int base64_chunk(uint32_t bits, unsigned chunk_length, int strict, unsigned char *output, size_t *written);
static size_t base64_skip_space(const struct vm_text *text, const uint8_t *values, size_t index);
static unsigned base64_value(const struct vm_text *text, const uint8_t *values, size_t index);
static int base64_read_hex(const struct vm_text *text, unsigned char *output, size_t limit, size_t *read, size_t *written);
static unsigned base64_hex_value(uint16_t unit);
static int base64_progress(struct vm_realm *realm, size_t read, size_t written, vm_value *result);

/*
 * Installs the conversions on Uint8Array: the methods on its prototype and
 * then the functions on the constructor.
 */
int
js_builtin_install_base64(
	struct vm_realm *realm,
	vm_value constructor,
	vm_value prototype)
{
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &constructor);
	vm_pin_argument(realm->heap, &prototype);

	/* The methods. */
	error = js_builtin_method(realm, vm_object_of(prototype), "toBase64", 0, base64_to_base64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setFromBase64", 1, base64_set_from_base64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "toHex", 0, base64_to_hex);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(prototype), "setFromHex", 1, base64_set_from_hex);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The constructor's functions. */
	error = js_builtin_method(realm, vm_object_of(constructor), "fromBase64", 1, base64_from_base64);
	if (error == 0)
		error = js_builtin_method(realm, vm_object_of(constructor), "fromHex", 1, base64_from_hex);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the conversions are installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Uint8Array.prototype.toBase64(options): the bytes as base64 text. */
static int
base64_to_base64(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *letters;
	unsigned char *bytes;
	unsigned char *out;
	vm_value options;
	vm_value omit_value;
	size_t length;
	size_t out_length;
	size_t at;
	size_t index;
	size_t rest;
	uint32_t group;
	int url;
	int omit;
	int reached;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &options);
	vm_pin_local(realm->heap, &omit_value);

	/* The receiver, the options and then the bytes. */
	error = js_typed_uint8_check(realm, this_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	options = js_argument(args, count, 0);
	error = base64_options(realm, options);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = base64_option_url(realm, options, &url);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = base64_option(realm, options, "omitPadding", &omit_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	omit = vm_to_boolean(omit_value);
	reached = js_typed_uint8_bytes(this_value, &bytes, &length);
	if (!reached) {
		error = vm_throw_type_error(realm, "Cannot perform Uint8Array.prototype.toBase64 on a detached or out-of-bounds ArrayBuffer");
		return vm_pin_return(realm->heap, mark, error);
	}

	/* How many characters: four for each three bytes, and the last group short when the padding is left out. */
	rest = length % 3U;
	out_length = length / 3U * 4U;
	if (rest != 0U)
		out_length += omit ? rest + 1U : 4U;
	if (out_length > VM_STRING_LENGTH_MAX) {
		error = vm_throw_range_error(realm, "Invalid string length");
		return vm_pin_return(realm->heap, mark, error);
	}
	out = malloc(out_length + 1U);
	if (out == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The whole groups of three bytes. */
	letters = url ? base64_url_letters : base64_letters;
	at = 0;
	for (index = 0; index + 3U <= length; index += 3U) {
		group = (uint32_t)bytes[index] << 16 | (uint32_t)bytes[index + 1U] << 8 | (uint32_t)bytes[index + 2U];
		out[at] = (unsigned char)letters[group >> 18];
		out[at + 1U] = (unsigned char)letters[(group >> 12) & 63U];
		out[at + 2U] = (unsigned char)letters[(group >> 6) & 63U];
		out[at + 3U] = (unsigned char)letters[group & 63U];
		at += 4U;
	}

	/* The last one or two bytes, with the padding unless it is left out. */
	if (rest != 0U) {
		group = (uint32_t)bytes[index] << 16;
		if (rest == 2U)
			group |= (uint32_t)bytes[index + 1U] << 8;
		out[at] = (unsigned char)letters[group >> 18];
		out[at + 1U] = (unsigned char)letters[(group >> 12) & 63U];
		at += 2U;
		if (rest == 2U) {
			out[at] = (unsigned char)letters[(group >> 6) & 63U];
			at++;
		}
		while (at < out_length) {
			out[at] = '=';
			at++;
		}
	}

	/* The string. */
	error = vm_string_new_latin1(realm->heap, out, out_length, result);
	free(out);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the text. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Uint8Array.prototype.toHex(): the bytes as lower-case hex text. */
static int
base64_to_hex(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned char *bytes;
	unsigned char *out;
	size_t length;
	size_t index;
	int reached;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver and its bytes. */
	error = js_typed_uint8_check(realm, this_value);
	if (error != 0)
		return error;
	reached = js_typed_uint8_bytes(this_value, &bytes, &length);
	if (!reached)
		return vm_throw_type_error(realm, "Cannot perform Uint8Array.prototype.toHex on a detached or out-of-bounds ArrayBuffer");

	/* Two characters for each byte. */
	if (length > VM_STRING_LENGTH_MAX / 2U)
		return vm_throw_range_error(realm, "Invalid string length");
	out = malloc(length * 2U + 1U);
	if (out == NULL)
		return ENOMEM;
	for (index = 0; index < length; index++) {
		out[index * 2U] = (unsigned char)base64_hex_letters[bytes[index] >> 4];
		out[index * 2U + 1U] = (unsigned char)base64_hex_letters[bytes[index] & 15U];
	}

	/* The string. */
	error = vm_string_new_latin1(realm->heap, out, length * 2U, result);
	free(out);
	if (error != 0)
		return error;

	/* Succeeded: the text. */
	return 0;
}

/* Uint8Array.prototype.setFromBase64(string, options): decodes into the receiver; { read, written }. */
static int
base64_set_from_base64(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *values;
	unsigned char *bytes;
	vm_value string;
	vm_value options;
	enum base64_last handling;
	size_t length;
	size_t read;
	size_t written;
	int url;
	int reached;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &string);
	vm_pin_local(realm->heap, &options);

	/* The receiver, the string and the options, in that order. */
	error = js_typed_uint8_check(realm, this_value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	string = js_argument(args, count, 0);
	error = base64_string_check(realm, string);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	options = js_argument(args, count, 1);
	error = base64_options(realm, options);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = base64_option_url(realm, options, &url);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = base64_option_last(realm, options, &handling);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The bytes, found once every getter has run (one may have detached the buffer). */
	reached = js_typed_uint8_bytes(this_value, &bytes, &length);
	if (!reached) {
		error = vm_throw_type_error(realm, "Cannot perform Uint8Array.prototype.setFromBase64 on a detached or out-of-bounds ArrayBuffer");
		return vm_pin_return(realm->heap, mark, error);
	}

	/* What the text holds goes straight into the view. */
	values = url ? base64_url_values : base64_values;
	error = base64_read(vm_text_of(string), values, handling, bytes, length, &read, &written);
	if (error != 0) {
		error = vm_throw_error(realm, VM_ERROR_SYNTAX, "The base64 input is not valid");
		return vm_pin_return(realm->heap, mark, error);
	}

	/* How much was read and written. */
	error = base64_progress(realm, read, written, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the counts. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Uint8Array.prototype.setFromHex(string): decodes into the receiver; { read, written }. */
static int
base64_set_from_hex(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned char *bytes;
	vm_value string;
	size_t length;
	size_t read;
	size_t written;
	int reached;
	int error;

	/* The receiver, the string and then the bytes. */
	error = js_typed_uint8_check(realm, this_value);
	if (error != 0)
		return error;
	string = js_argument(args, count, 0);
	error = base64_string_check(realm, string);
	if (error != 0)
		return error;
	reached = js_typed_uint8_bytes(this_value, &bytes, &length);
	if (!reached)
		return vm_throw_type_error(realm, "Cannot perform Uint8Array.prototype.setFromHex on a detached or out-of-bounds ArrayBuffer");

	/* What the text holds goes straight into the view. */
	error = base64_read_hex(vm_text_of(string), bytes, length, &read, &written);
	if (error != 0)
		return vm_throw_error(realm, VM_ERROR_SYNTAX, "Input string must contain hex characters in even length");

	/* How much was read and written. */
	error = base64_progress(realm, read, written, result);
	if (error != 0)
		return error;

	/* Succeeded: the counts. */
	return 0;
}

/* Uint8Array.fromBase64(string, options): a new Uint8Array of what the text holds. */
static int
base64_from_base64(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *values;
	const struct vm_text *text;
	unsigned char *buffer;
	vm_value string;
	vm_value options;
	enum base64_last handling;
	size_t room;
	size_t read;
	size_t written;
	int url;
	size_t mark;
	int error;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &string);
	vm_pin_local(realm->heap, &options);

	/* The string and the options. */
	string = js_argument(args, count, 0);
	error = base64_string_check(realm, string);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	options = js_argument(args, count, 1);
	error = base64_options(realm, options);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = base64_option_url(realm, options, &url);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = base64_option_last(realm, options, &handling);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Room for the most the characters can hold (three bytes for four, and a last group). */
	text = vm_text_of(string);
	room = vm_text_length(text) / 4U * 3U + 3U;
	buffer = malloc(room);
	if (buffer == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	values = url ? base64_url_values : base64_values;
	error = base64_read(text, values, handling, buffer, room, &read, &written);
	if (error != 0) {
		free(buffer);
		error = vm_throw_error(realm, VM_ERROR_SYNTAX, "The base64 input is not valid");
		return vm_pin_return(realm->heap, mark, error);
	}

	/* The bytes as a plain Uint8Array, whatever this is. */
	error = js_typed_uint8_from(realm, buffer, written, result);
	free(buffer);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the array. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Uint8Array.fromHex(string): a new Uint8Array of what the text holds. */
static int
base64_from_hex(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_text *text;
	unsigned char *buffer;
	vm_value string;
	size_t room;
	size_t read;
	size_t written;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The string. */
	string = js_argument(args, count, 0);
	error = base64_string_check(realm, string);
	if (error != 0)
		return error;

	/* A byte for each two characters. */
	text = vm_text_of(string);
	room = vm_text_length(text) / 2U + 1U;
	buffer = malloc(room);
	if (buffer == NULL)
		return ENOMEM;
	error = base64_read_hex(text, buffer, room, &read, &written);
	if (error != 0) {
		free(buffer);
		return vm_throw_error(realm, VM_ERROR_SYNTAX, "Input string must contain hex characters in even length");
	}

	/* The bytes as a plain Uint8Array, whatever this is. */
	error = js_typed_uint8_from(realm, buffer, written, result);
	free(buffer);
	if (error != 0)
		return error;

	/* Succeeded: the array. */
	return 0;
}

/* Throws unless a value is a string (nothing is converted). */
static int
base64_string_check(
	struct vm_realm *realm,
	vm_value value)
{
	int is_string;

	/* Only a string is read. */
	is_string = vm_value_is_string(value);
	if (!is_string)
		return vm_throw_type_error(realm, "input argument must be a string");

	/* Succeeded: it is one. */
	return 0;
}

/* Throws unless an options argument is undefined or an object. */
static int
base64_options(
	struct vm_realm *realm,
	vm_value options)
{
	int is_object;

	/* Undefined stands for no options. */
	if (options == VM_VALUE_UNDEFINED)
		return 0;
	is_object = vm_value_is_object(options);
	if (!is_object)
		return vm_throw_type_error(realm, "options called on non-object");

	/* Succeeded: an object. */
	return 0;
}

/* Reads the alphabet option: *url is nonzero for 'base64url'; only the two strings are taken. */
static int
base64_option_url(
	struct vm_realm *realm,
	vm_value options,
	int *url)
{
	const struct vm_text *text;
	vm_value alphabet;
	size_t mark;
	int is_string;
	int plain;
	int named_url;
	int error;

	/* The standard alphabet unless the option says otherwise. */
	*url = 0;

	/* Keeps in a slot what the option's getter gives. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &alphabet);
	error = base64_option(realm, options, "alphabet", &alphabet);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (alphabet == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* One of the two names, without converting anything else. */
	is_string = vm_value_is_string(alphabet);
	if (is_string) {
		text = vm_text_of(alphabet);
		plain = vm_text_equal_ascii(text, "base64");
		if (plain)
			return vm_pin_return(realm->heap, mark, 0);
		named_url = vm_text_equal_ascii(text, "base64url");
		if (named_url) {
			*url = 1;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}
	error = vm_throw_type_error(realm, "invalid option alphabet");
	return vm_pin_return(realm->heap, mark, error);
}

/* Reads the lastChunkHandling option: 'loose' unless it names another of the three. */
static int
base64_option_last(
	struct vm_realm *realm,
	vm_value options,
	enum base64_last *handling)
{
	const struct vm_text *text;
	vm_value given;
	size_t mark;
	int is_string;
	int loose;
	int strict;
	int stop;
	int error;

	/* loose unless the option says otherwise. */
	*handling = BASE64_LOOSE;

	/* Keeps in a slot what the option's getter gives. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &given);
	error = base64_option(realm, options, "lastChunkHandling", &given);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	if (given == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* One of the three names, without converting anything else. */
	is_string = vm_value_is_string(given);
	if (is_string) {
		text = vm_text_of(given);
		loose = vm_text_equal_ascii(text, "loose");
		if (loose)
			return vm_pin_return(realm->heap, mark, 0);
		strict = vm_text_equal_ascii(text, "strict");
		if (strict) {
			*handling = BASE64_STRICT;
			return vm_pin_return(realm->heap, mark, 0);
		}
		stop = vm_text_equal_ascii(text, "stop-before-partial");
		if (stop) {
			*handling = BASE64_STOP_BEFORE_PARTIAL;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}
	error = vm_throw_type_error(realm, "invalid option lastChunkHandling");
	return vm_pin_return(realm->heap, mark, error);
}

/* Reads a property of the options (undefined when there are none), which may run a script's getter. */
static int
base64_option(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	vm_value *value)
{
	vm_key key;
	size_t mark;
	int error;

	/* No options. */
	*value = VM_VALUE_UNDEFINED;
	if (options == VM_VALUE_UNDEFINED)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &options);

	/* The property. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_get(realm, options, key, value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * FromBase64: decodes text into at most limit bytes.  *read is how many
 * characters were taken (up to the end of the last whole group, or all of
 * them) and *written how many bytes came of them.  Returns EINVAL for text
 * that is not valid, with the bytes of the whole groups before it written.
 */
static int
base64_read(
	const struct vm_text *text,
	const uint8_t *values,
	enum base64_last handling,
	unsigned char *output,
	size_t limit,
	size_t *read,
	size_t *written)
{
	const unsigned char *narrow;
	uint32_t bits;
	uint32_t group;
	size_t length;
	size_t index;
	size_t remaining;
	unsigned chunk_length;
	unsigned value;
	unsigned first;
	unsigned second;
	unsigned third;
	unsigned fourth;
	int wide;
	int error;

	*read = 0;
	*written = 0;
	if (limit == 0U)
		return 0;

	/* The bytes of a string that has one a character, for the groups read at once. */
	length = vm_text_length(text);
	wide = vm_text_wide(text);
	narrow = NULL;
	if (!wide)
		narrow = vm_text_latin1(text);

	index = 0;
	chunk_length = 0;
	bits = 0;
	for (;;) {
		/* Whole groups of four values, while three bytes still fit and no other character is among them. */
		while (narrow != NULL && chunk_length == 0U && limit - *written >= 3U && length - index >= 4U) {
			first = values[narrow[index]];
			second = values[narrow[index + 1U]];
			third = values[narrow[index + 2U]];
			fourth = values[narrow[index + 3U]];
			if ((first | second | third | fourth) >= BASE64_SPACE)
				break;
			group = (uint32_t)first << 18 | (uint32_t)second << 12 | (uint32_t)third << 6 | (uint32_t)fourth;
			output[*written] = (unsigned char)(group >> 16);
			output[*written + 1U] = (unsigned char)(group >> 8);
			output[*written + 2U] = (unsigned char)group;
			*written += 3U;
			index += 4U;
			*read = index;
			if (*written == limit)
				return 0;
		}

		/* At the end, what is left of a group is read as the option says. */
		index = base64_skip_space(text, values, index);
		if (index == length) {
			if (chunk_length != 0U) {
				if (handling == BASE64_STOP_BEFORE_PARTIAL)
					return 0;
				if (handling == BASE64_STRICT || chunk_length == 1U)
					return EINVAL;
				error = base64_chunk(bits, chunk_length, 0, output, written);
				if (error != 0)
					return error;
			}
			*read = length;
			return 0;
		}
		value = base64_value(text, values, index);
		index++;

		/* The padding ends the text, after two or three characters of a group. */
		if (value == BASE64_PAD) {
			if (chunk_length < 2U)
				return EINVAL;
			index = base64_skip_space(text, values, index);
			if (chunk_length == 2U) {
				if (index == length) {
					if (handling == BASE64_STOP_BEFORE_PARTIAL)
						return 0;
					return EINVAL;
				}
				value = base64_value(text, values, index);
				if (value == BASE64_PAD)
					index = base64_skip_space(text, values, index + 1U);
			}
			if (index < length)
				return EINVAL;
			error = base64_chunk(bits, chunk_length, handling == BASE64_STRICT, output, written);
			if (error != 0)
				return error;
			*read = length;
			return 0;
		}
		if (value >= BASE64_SPACE)
			return EINVAL;

		/* A group that would not fit whole is not read. */
		remaining = limit - *written;
		if ((remaining == 1U && chunk_length == 2U) || (remaining == 2U && chunk_length == 3U))
			return 0;
		bits = bits << 6 | value;
		chunk_length++;
		if (chunk_length == 4U) {
			output[*written] = (unsigned char)(bits >> 16);
			output[*written + 1U] = (unsigned char)(bits >> 8);
			output[*written + 2U] = (unsigned char)bits;
			*written += 3U;
			chunk_length = 0;
			bits = 0;
			*read = index;
			if (*written == limit)
				return 0;
		}
	}
}

/* Decodes a last group of two or three characters; strict refuses bits left over that are not zero. */
static int
base64_chunk(
	uint32_t bits,
	unsigned chunk_length,
	int strict,
	unsigned char *output,
	size_t *written)
{
	/* Two characters hold one byte and four bits over. */
	if (chunk_length == 2U) {
		if (strict && (bits & 15U) != 0U)
			return EINVAL;
		output[*written] = (unsigned char)(bits >> 4);
		*written += 1U;
		return 0;
	}

	/* Three hold two bytes and two bits over. */
	if (strict && (bits & 3U) != 0U)
		return EINVAL;
	output[*written] = (unsigned char)(bits >> 10);
	output[*written + 1U] = (unsigned char)(bits >> 2);
	*written += 2U;
	return 0;
}

/* Gives the place of the first character from index that is not ASCII white space, or the length. */
static size_t
base64_skip_space(
	const struct vm_text *text,
	const uint8_t *values,
	size_t index)
{
	size_t length;
	unsigned value;

	/* Past every space. */
	length = vm_text_length(text);
	while (index < length) {
		value = base64_value(text, values, index);
		if (value != BASE64_SPACE)
			break;
		index++;
	}
	return index;
}

/* Gives a character's place in an alphabet: a unit past 255 is none. */
static unsigned
base64_value(
	const struct vm_text *text,
	const uint8_t *values,
	size_t index)
{
	uint16_t unit;

	/* The tables cover the bytes. */
	unit = vm_text_at(text, index);
	if (unit > 255U)
		return BASE64_OTHER;
	return values[unit];
}

/*
 * FromHex: decodes pairs of hex digits into at most limit bytes, *read
 * characters and *written bytes of them.  Returns EINVAL for a text of odd
 * length (nothing written) or a pair that is not hex (what came before it is
 * written).
 */
static int
base64_read_hex(
	const struct vm_text *text,
	unsigned char *output,
	size_t limit,
	size_t *read,
	size_t *written)
{
	const unsigned char *narrow;
	size_t length;
	uint16_t unit;
	unsigned high;
	unsigned low;
	int wide;

	*read = 0;
	*written = 0;
	length = vm_text_length(text);
	if ((length & 1U) != 0U)
		return EINVAL;

	/* The bytes of a string that has one a character, for the quick reading. */
	wide = vm_text_wide(text);
	narrow = NULL;
	if (!wide)
		narrow = vm_text_latin1(text);

	/* A pair for each byte, until the room is full (the rest is not looked at). */
	while (*read < length && *written < limit) {
		if (narrow != NULL) {
			high = base64_hex_values[narrow[*read]];
			low = base64_hex_values[narrow[*read + 1U]];
		} else {
			unit = vm_text_at(text, *read);
			high = base64_hex_value(unit);
			unit = vm_text_at(text, *read + 1U);
			low = base64_hex_value(unit);
		}
		if (high == BASE64_OTHER || low == BASE64_OTHER)
			return EINVAL;
		output[*written] = (unsigned char)(high << 4 | low);
		*written += 1U;
		*read += 2U;
	}

	/* Succeeded: the bytes are written. */
	return 0;
}

/* Gives a unit's value as a hex digit, or BASE64_OTHER. */
static unsigned
base64_hex_value(
	uint16_t unit)
{
	/* The table covers the bytes. */
	if (unit > 255U)
		return BASE64_OTHER;
	return base64_hex_values[unit];
}

/* Makes the { read, written } a set method answers with: data properties of a plain object, which no setter sees. */
static int
base64_progress(
	struct vm_realm *realm,
	size_t read,
	size_t written,
	vm_value *result)
{
	vm_value object;
	vm_key key;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* The object. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* read, then written. */
	key = vm_key_from_ascii(realm->heap, "read");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_number((double)read), VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	key = vm_key_from_ascii(realm->heap, "written");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_number((double)written), VM_PROPERTY_DEFAULT);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the counts. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}
