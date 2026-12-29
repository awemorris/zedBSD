/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Encoding API for scripts: TextEncoder and TextDecoder.
 *
 * The encoder writes a string's UTF-8, a lone surrogate as U+FFFD.
 *
 * The decoder takes every label of the Encoding Standard.  UTF-8 is read
 * by the Encoding Standard's UTF-8 decoder here: a byte sequence that is
 * not UTF-8 decodes to U+FFFD for each maximal part of it (or throws a
 * TypeError when the decoder is fatal), a leading byte order mark is
 * dropped unless ignoreBOM, and with {stream: true} an unfinished
 * sequence waits for the next call.  The other encodings are read by the
 * decoders of the base library (wb_decoder) with the same options.  The
 * labels "replacement" and those of an encoding the standard does not list
 * throw a RangeError.
 *
 * The input is an ArrayBuffer, a typed array or a DataView, or else any
 * array-like object (its length and its elements, each byte taken modulo
 * 256), such as an array.
 */

#include "bind/internal.h"
#include "base/encoding.h"
#include "js/builtin.h"

#include <errno.h>
#include <string.h>

/* The replacement character. */
#define ENCODING_REPLACEMENT	0xfffdU

/* The byte order mark. */
#define ENCODING_BOM		0xfeffU

/*
 * The state of a TextDecoder, the cell its object wraps: the encoding
 * its label named and whether the UTF-8 reader below reads its bytes, its
 * options, the state of the base library's decoder for the other encodings,
 * and the UTF-8 reader's state between calls of a stream (the bytes still
 * needed and seen for the sequence under way, the code point so far and
 * the range the next byte must be in), and whether the byte order mark was
 * looked for since the stream began.
 */
struct encoding_decoder {
	struct vm_cell cell;
	int encoding;
	int reads_utf8;
	struct wb_decoder legacy;
	int fatal;
	int ignore_bom;
	int bom_seen;
	unsigned needed;
	unsigned seen;
	uint32_t code_point;
	unsigned lower;
	unsigned upper;
};

static int encoding_decoder_of(struct vm_realm *realm, vm_value value, struct encoding_decoder **decoder);
static int encoding_encoder_check(struct vm_realm *realm, vm_value value);
static int encoding_decode_legacy(struct vm_realm *realm, struct encoding_decoder *decoder, const unsigned char *bytes, size_t length, int stream, struct wb_units *out);
static int encoding_bytes(struct vm_realm *realm, vm_value input, struct wb_buffer *bytes);
static int encoding_decode_bytes(struct vm_realm *realm, struct encoding_decoder *decoder, const unsigned char *bytes, size_t length, int stream, struct wb_units *out);
static int encoding_step(struct encoding_decoder *decoder, unsigned byte, struct wb_units *out, int *consumed, int *error);
static int encoding_error(struct vm_realm *realm, struct encoding_decoder *decoder, struct wb_units *out);
static int encoding_emit(struct encoding_decoder *decoder, uint32_t code_point, struct wb_units *out);
static void encoding_reset(struct encoding_decoder *decoder);
static size_t encoding_next_code_point(const struct vm_text *text, size_t index, uint32_t *code_point);
static int encoding_encoder_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_encoder_encoding(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_encode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_encode_into(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_decoder_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_decoder_encoding(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_decoder_fatal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_decoder_ignore_bom(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int encoding_decode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The state of a TextDecoder, which refers to nothing. */
static const struct vm_cell_type encoding_decoder_type = { "text-decoder", NULL, NULL, VM_CELL_FIXED | VM_CELL_LEAF };

/* The mark of a TextEncoder's object, which has no state. */
static const struct vm_cell_type encoding_encoder_type = { "text-encoder", NULL, NULL, VM_CELL_FIXED | VM_CELL_LEAF };

/*
 * The attributes of TextEncoder.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute encoding_encoder_attributes[] = {
	{ "encoding", encoding_encoder_encoding, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of TextEncoder.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation encoding_encoder_operations[] = {
	{ "encode", 0, encoding_encode },
	{ "encodeInto", 2, encoding_encode_into },
	{ NULL, 0, NULL }
};

/*
 * The TextEncoder interface.
 */
const struct bind_interface bind_text_encoder_interface = {
	"TextEncoder", BIND_NO_PARENT, 0, encoding_encoder_construct, encoding_encoder_attributes, encoding_encoder_operations, NULL
};

/*
 * The attributes of TextDecoder.  The table is constant for the life of
 * the program.
 */
static const struct bind_attribute encoding_decoder_attributes[] = {
	{ "encoding", encoding_decoder_encoding, NULL },
	{ "fatal", encoding_decoder_fatal, NULL },
	{ "ignoreBOM", encoding_decoder_ignore_bom, NULL },
	{ NULL, NULL, NULL }
};

/*
 * The operations of TextDecoder.  The table is constant for the life of
 * the program.
 */
static const struct bind_operation encoding_decoder_operations[] = {
	{ "decode", 0, encoding_decode },
	{ NULL, 0, NULL }
};

/*
 * The TextDecoder interface.
 */
const struct bind_interface bind_text_decoder_interface = {
	"TextDecoder", BIND_NO_PARENT, 0, encoding_decoder_construct, encoding_decoder_attributes, encoding_decoder_operations, NULL
};

/* Makes a TextEncoder (new TextEncoder()). */
static int
encoding_encoder_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_cell *mark;
	struct vm_object *made;
	vm_value object;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object with TextEncoder's prototype, pinned across the mark allocation. */
	window = bind_window_of(realm);
	vm_pin_local(realm->heap, &object);
	made = vm_object_create(realm->heap, window->prototypes[BIND_TEXT_ENCODER]);
	if (made == NULL)
		return ENOMEM;
	object = vm_value_cell(made);

	/* The mark that says what the object is. */
	mark = vm_heap_alloc(realm->heap, &encoding_encoder_type, sizeof(*mark));
	if (mark == NULL)
		return ENOMEM;
	made = vm_object_of(object);
	made->kind = VM_KIND_PLATFORM;
	vm_write(realm->heap, made, &made->internal, vm_value_cell(mark));

	/* Succeeded: the encoder. */
	*result = object;
	return 0;
}

/* Reports a TextEncoder's encoding, always "utf-8" (encoding). */
static int
encoding_encoder_encoding(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The this value must be an encoder. */
	status = encoding_encoder_check(realm, this_value);
	if (status != 0)
		return status;

	/* Succeeded: the name. */
	status = bind_string(realm, "utf-8", result);
	if (status != 0)
		return status;
	return 0;
}

/* Writes a string's UTF-8 as a new Uint8Array of its bytes (encode). */
static int
encoding_encode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned char bytes[4];
	const struct vm_text *text;
	struct wb_buffer out;
	vm_value input_value;
	vm_value input;
	uint32_t code_point;
	size_t index;
	size_t step;
	size_t length;
	int status;

	/* The encoder. */
	status = encoding_encoder_check(realm, this_value);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &input_value);

	/* The string; undefined is the empty string. */
	input_value = js_argument(args, count, 0);
	if (input_value == VM_VALUE_UNDEFINED) {
		status = bind_string(realm, "", &input_value);
		if (status != 0)
			return status;
	}

	/* Its characters. */
	vm_pin_local(realm->heap, &input);
	status = bind_value_to_string(realm, input_value, &input);
	if (status != 0)
		return status;

	/* Each code point's bytes, gathered outside the heap (nothing here collects, so that the string stays where it is). */
	wb_buffer_init(&out);
	status = 0;
	index = 0;
	text = vm_text_of(input);
	while (status == 0 && index < vm_text_length(text)) {
		step = encoding_next_code_point(text, index, &code_point);
		length = wb_utf8_encode(code_point, bytes);
		status = wb_buffer_append(&out, bytes, length);

		/* The next code point. */
		index += step;
	}

	/* The bytes as a Uint8Array. */
	if (status == 0)
		status = js_typed_uint8_from(realm, out.data, out.length, result);
	wb_buffer_release(&out);
	if (status != 0)
		return status;

	/* Succeeded: the bytes. */
	return 0;
}

/*
 * Writes as much of a string's UTF-8 as fits into an array-like object,
 * whole code points only, and reports {read, written}: the string's code
 * units read and the bytes written (encodeInto).
 */
static int
encoding_encode_into(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned char bytes[4];
	struct vm_string *length_atom;
	vm_value report;
	vm_value input;
	vm_value destination;
	vm_value length_value;
	uint32_t capacity;
	uint32_t written;
	uint32_t code_point;
	size_t read;
	size_t step;
	size_t length;
	size_t byte;
	int is_object;
	int status;

	/* The encoder, the string and the destination, which must be an object. */
	status = encoding_encoder_check(realm, this_value);
	if (status != 0)
		return status;
	vm_pin_local(realm->heap, &input);
	vm_pin_local(realm->heap, &destination);
	status = bind_value_to_string(realm, js_argument(args, count, 0), &input);
	if (status != 0)
		return status;
	destination = js_argument(args, count, 1);
	is_object = vm_value_is_object(destination);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Failed to execute 'encodeInto' on 'TextEncoder': parameter 2 is not of type 'Uint8Array'.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &length_value);
	vm_pin_local(realm->heap, &report);

	/* How many bytes it holds. */
	length_atom = vm_atom_from_ascii(realm->heap, "length");
	if (length_atom == NULL)
		return ENOMEM;
	status = vm_get(realm, destination, vm_value_cell(length_atom), &length_value);
	if (status != 0)
		return status;
	status = vm_to_uint32(realm, length_value, &capacity);
	if (status != 0)
		return status;

	/* Each whole code point that fits (a write may collect, so the string is found again for each). */
	read = 0;
	written = 0;
	while (read < vm_text_length(vm_text_of(input))) {
		step = encoding_next_code_point(vm_text_of(input), read, &code_point);
		length = wb_utf8_encode(code_point, bytes);
		if (written + length > capacity)
			break;

		/* Its bytes. */
		for (byte = 0; byte < length; byte++) {
			status = vm_set(realm, destination, vm_value_int32((int32_t)written), vm_value_int32(bytes[byte]), 1);
			if (status != 0)
				return status;
			written++;
		}

		/* The next code point. */
		read += step;
	}

	/* The report. */
	report = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (report == VM_VALUE_EMPTY)
		return ENOMEM;
	status = js_builtin_value(realm, vm_object_of(report), "read", vm_value_number((double)read), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;
	status = js_builtin_value(realm, vm_object_of(report), "written", vm_value_number((double)written), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the counts. */
	*result = report;
	return 0;
}

/*
 * Makes a TextDecoder (new TextDecoder(label, {fatal, ignoreBOM})); a label
 * that names no encoding, or "replacement", throws a RangeError.
 */
static int
encoding_decoder_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct encoding_decoder *decoder;
	struct vm_object *object;
	struct vm_string *label;
	struct wb_buffer message;
	struct wb_units units;
	vm_value option;
	int fatal;
	int ignore_bom;
	int present;
	int encoding;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The label, UTF-8's when none is given. */
	window = bind_window_of(realm);
	encoding = WB_ENCODING_UTF_8;
	label = NULL;
	if (count > 0 && args[0] != VM_VALUE_UNDEFINED) {
		status = bind_to_string(realm, args[0], &label);
		if (status != 0)
			return status;
		wb_units_init(&units);
		status = vm_string_append_units(label, &units);
		if (status == 0)
			encoding = wb_encoding_from_label(units.data, units.length);
		wb_units_release(&units);
		if (status != 0)
			return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &option);

	/* fatal and ignoreBOM, read before the label is judged. */
	fatal = 0;
	ignore_bom = 0;
	status = bind_get_option(realm, js_argument(args, count, 1), "fatal", &present, &option);
	if (status != 0)
		return status;
	if (present)
		fatal = vm_to_boolean(option);
	status = bind_get_option(realm, js_argument(args, count, 1), "ignoreBOM", &present, &option);
	if (status != 0)
		return status;
	if (present)
		ignore_bom = vm_to_boolean(option);

	/* A label that names no encoding, or "replacement", is refused. */
	if (encoding == WB_ENCODING_NONE || encoding == WB_ENCODING_REPLACEMENT) {
		wb_buffer_init(&message);
		status = wb_buffer_append_string(&message, "Failed to construct 'TextDecoder': The encoding label provided ('");
		if (status == 0)
			status = vm_string_to_utf8(label, &message);
		if (status == 0)
			status = wb_buffer_append_string(&message, "') is invalid.");
		if (status == 0)
			status = vm_throw_range_error(realm, wb_buffer_string(&message));
		wb_buffer_release(&message);
		return status;
	}

	/* The state, with the options. */
	decoder = vm_heap_alloc(realm->heap, &encoding_decoder_type, sizeof(*decoder));
	if (decoder == NULL)
		return ENOMEM;
	decoder->encoding = encoding;
	decoder->reads_utf8 = encoding == WB_ENCODING_UTF_8 || !wb_encoding_decodes(encoding);
	wb_decoder_init(&decoder->legacy, encoding);
	decoder->fatal = fatal;
	decoder->ignore_bom = ignore_bom;
	encoding_reset(decoder);
	decoder->bom_seen = 0;

	/* The object with TextDecoder's prototype. */
	object = vm_object_create(realm->heap, window->prototypes[BIND_TEXT_DECODER]);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(decoder);

	/* Succeeded: the decoder. */
	*result = vm_value_cell(object);
	return 0;
}

/* Reports the encoding a TextDecoder's label named, in the lower case of its standard name (encoding). */
static int
encoding_decoder_encoding(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct encoding_decoder *decoder;
	const char *standard;
	char name[32];
	size_t index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The decoder. */
	status = encoding_decoder_of(realm, this_value, &decoder);
	if (status != 0)
		return status;

	/* The standard's name in lower case (the longest is 14 characters). */
	standard = wb_encoding_name(decoder->encoding);
	for (index = 0; standard[index] != '\0' && index + 1U < sizeof(name); index++) {
		name[index] = standard[index];
		if (name[index] >= 'A' && name[index] <= 'Z')
			name[index] = (char)(name[index] + 0x20);
	}
	name[index] = '\0';

	/* Succeeded: the name. */
	status = bind_string(realm, name, result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports whether a TextDecoder throws on bytes that are not UTF-8 (fatal). */
static int
encoding_decoder_fatal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct encoding_decoder *decoder;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The decoder. */
	status = encoding_decoder_of(realm, this_value, &decoder);
	if (status != 0)
		return status;

	/* Succeeded: the option. */
	*result = vm_value_boolean(decoder->fatal);
	return 0;
}

/* Reports whether a TextDecoder keeps a leading byte order mark (ignoreBOM). */
static int
encoding_decoder_ignore_bom(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct encoding_decoder *decoder;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The decoder. */
	status = encoding_decoder_of(realm, this_value, &decoder);
	if (status != 0)
		return status;

	/* Succeeded: the option. */
	*result = vm_value_boolean(decoder->ignore_bom);
	return 0;
}

/*
 * Decodes bytes into a string (decode(input, {stream})); without input only
 * what a stream left waiting is finished.
 */
static int
encoding_decode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct encoding_decoder *decoder;
	struct vm_string *text;
	struct wb_buffer bytes;
	struct wb_units out;
	vm_value option;
	int present;
	int stream;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &option);

	/* The decoder and whether more bytes follow. */
	status = encoding_decoder_of(realm, this_value, &decoder);
	if (status != 0)
		return status;
	status = bind_get_option(realm, js_argument(args, count, 1), "stream", &present, &option);
	if (status != 0)
		return status;
	stream = 0;
	if (present)
		stream = vm_to_boolean(option);

	/* The bytes (none without input). */
	wb_buffer_init(&bytes);
	if (count > 0 && args[0] != VM_VALUE_UNDEFINED) {
		status = encoding_bytes(realm, args[0], &bytes);
		if (status != 0) {
			wb_buffer_release(&bytes);
			return status;
		}
	}

	/* The characters. */
	wb_units_init(&out);
	if (decoder->reads_utf8)
		status = encoding_decode_bytes(realm, decoder, (const unsigned char *)bytes.data, bytes.length, stream, &out);
	else
		status = encoding_decode_legacy(realm, decoder, (const unsigned char *)bytes.data, bytes.length, stream, &out);
	wb_buffer_release(&bytes);
	if (status != 0) {
		wb_units_release(&out);
		return status;
	}

	/* As a string. */
	text = vm_string_from_units(realm->heap, out.data, out.length);
	wb_units_release(&out);
	if (text == NULL)
		return ENOMEM;

	/* Succeeded: the string. */
	*result = vm_value_cell(text);
	return 0;
}

/* Finds the state of the TextDecoder a value is, throwing a TypeError otherwise. */
static int
encoding_decoder_of(
	struct vm_realm *realm,
	vm_value value,
	struct encoding_decoder **decoder)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is a decoder's. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A cell of the decoder's type. */
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &encoding_decoder_type) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the state. */
	*decoder = (struct encoding_decoder *)cell;
	return 0;
}

/* Checks that a value is a TextEncoder, throwing a TypeError otherwise. */
static int
encoding_encoder_check(
	struct vm_realm *realm,
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is an encoder's mark. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* A cell of the encoder's type. */
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &encoding_encoder_type) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: it is an encoder. */
	return 0;
}

/*
 * Reads the bytes of an input: those of an ArrayBuffer, a typed array or a
 * DataView, or else of an array-like object (its length, then each element
 * as a number modulo 256).  Anything but an object throws a TypeError.
 */
static int
encoding_bytes(
	struct vm_realm *realm,
	vm_value input,
	struct wb_buffer *bytes)
{
	struct vm_string *length_atom;
	vm_value length_value;
	vm_value element;
	uint32_t length;
	uint32_t index;
	uint32_t byte;
	unsigned char value;
	unsigned char *typed_data;
	size_t typed_length;
	int typed;
	int is_object;
	size_t mark;
	int status;

	/* An ArrayBuffer or a view of one is copied whole. */
	typed = js_typed_bytes(input, &typed_data, &typed_length);
	if (typed) {
		if (typed_length == 0)
			return 0;
		status = wb_buffer_append(bytes, typed_data, typed_length);
		return status;
	}

	/* Only an object holds bytes. */
	is_object = vm_value_is_object(input);
	if (!is_object) {
		status = vm_throw_type_error(realm, "Failed to execute 'decode' on 'TextDecoder': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &element);
	vm_pin_argument(realm->heap, &input);
	vm_pin_local(realm->heap, &length_value);

	/* How many. */
	length_atom = vm_atom_from_ascii(realm->heap, "length");
	if (length_atom == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, input, vm_value_cell(length_atom), &length_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_to_uint32(realm, length_value, &length);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Each byte. */
	for (index = 0; index < length; index++) {
		status = vm_get(realm, input, vm_value_int32((int32_t)index), &element);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = vm_to_uint32(realm, element, &byte);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Its low eight bits. */
		value = (unsigned char)(byte & 0xffU);
		status = wb_buffer_append(bytes, &value, 1);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the bytes. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Runs the Encoding Standard's UTF-8 decoder over bytes, appending the
 * characters; without stream the sequence under way ends with the bytes
 * (an unfinished one is an error) and the byte order mark is looked for
 * again at the next call.
 */
static int
encoding_decode_bytes(
	struct vm_realm *realm,
	struct encoding_decoder *decoder,
	const unsigned char *bytes,
	size_t length,
	int stream,
	struct wb_units *out)
{
	size_t index;
	int consumed;
	int error;
	int status;

	/* Each byte; one that ends a sequence as an error is read again as the start of the next. */
	index = 0;
	while (index < length) {
		status = encoding_step(decoder, bytes[index], out, &consumed, &error);
		if (status != 0)
			return status;
		if (consumed)
			index++;

		/* An error. */
		if (error) {
			status = encoding_error(realm, decoder, out);
			if (status != 0)
				return status;
		}
	}

	/* A stream waits for more bytes. */
	if (stream)
		return 0;

	/* Otherwise the stream ends here, and an unfinished sequence is an error. */
	error = 0;
	if (decoder->needed != 0)
		error = 1;
	encoding_reset(decoder);
	if (error) {
		status = encoding_error(realm, decoder, out);
		if (status != 0)
			return status;
	}

	/* Succeeded: the characters are appended, and the next call starts a new stream. */
	decoder->bom_seen = 0;
	return 0;
}

/*
 * Runs the base library's decoder of the label's encoding over bytes,
 * appending the characters.  A fatal decoder throws a TypeError when the
 * bytes made an error, and then starts over; a byte order mark is dropped
 * from UTF-16 unless ignoreBOM (for the others U+FEFF is a character).
 * Without stream the stream ends with the bytes and the next call starts a
 * new one.
 */
static int
encoding_decode_legacy(
	struct vm_realm *realm,
	struct encoding_decoder *decoder,
	const unsigned char *bytes,
	size_t length,
	int stream,
	struct wb_units *out)
{
	unsigned long errors;
	int status;

	/* The errors made before these bytes. */
	errors = decoder->legacy.errors;

	/* Reads the bytes. */
	status = wb_decoder_feed(&decoder->legacy, bytes, length, !stream, out);
	if (status != 0)
		return status;

	/* An error in a fatal decoder throws, and the stream starts over. */
	if (decoder->fatal && decoder->legacy.errors != errors) {
		wb_decoder_init(&decoder->legacy, decoder->encoding);
		decoder->bom_seen = 0;
		status = vm_throw_type_error(realm, "Failed to execute 'decode' on 'TextDecoder': The encoded data was not valid.");
		return status;
	}

	/* The first character of the stream is the byte order mark of UTF-16. */
	if (out->length > 0 && !decoder->bom_seen) {
		decoder->bom_seen = 1;
		if ((decoder->encoding == WB_ENCODING_UTF_16BE || decoder->encoding == WB_ENCODING_UTF_16LE)
		    && !decoder->ignore_bom && out->data[0] == ENCODING_BOM) {
			memmove(out->data, out->data + 1, (out->length - 1U) * sizeof(out->data[0]));
			out->length--;
		}
	}

	/* The end of the stream: the next call is a new one. */
	if (!stream) {
		wb_decoder_init(&decoder->legacy, decoder->encoding);
		decoder->bom_seen = 0;
	}

	/* Succeeded: the characters are at the end of out. */
	return 0;
}

/*
 * Feeds one byte to the UTF-8 decoder: reports whether the byte was used
 * (a byte that cannot continue the sequence under way ends it and is read
 * again) and whether it made an error, and appends a finished code point.
 */
static int
encoding_step(
	struct encoding_decoder *decoder,
	unsigned byte,
	struct wb_units *out,
	int *consumed,
	int *error)
{
	int status;

	/* A byte that continues the sequence under way. */
	*consumed = 1;
	*error = 0;
	if (decoder->needed != 0) {
		/* One out of the range the sequence allows ends it as an error, and is not used. */
		if (byte < decoder->lower || byte > decoder->upper) {
			encoding_reset(decoder);
			*consumed = 0;
			*error = 1;
			return 0;
		}

		/* It adds six bits; the last one finishes the code point. */
		decoder->lower = 0x80U;
		decoder->upper = 0xbfU;
		decoder->code_point = (decoder->code_point << 6) | (byte & 0x3fU);
		decoder->seen++;
		if (decoder->seen < decoder->needed)
			return 0;

		/* The code point is finished. */
		status = encoding_emit(decoder, decoder->code_point, out);
		encoding_reset(decoder);
		return status;
	}

	/* The first byte of a sequence: ASCII is a code point of its own. */
	if (byte <= 0x7fU) {
		status = encoding_emit(decoder, byte, out);
		return status;
	}

	/* The lead byte of a sequence of two, three or four; the narrower ranges keep out overlong and surrogate forms. */
	if (byte >= 0xc2U && byte <= 0xdfU) {
		decoder->needed = 1;
		decoder->code_point = byte & 0x1fU;
	} else if (byte >= 0xe0U && byte <= 0xefU) {
		decoder->needed = 2;
		decoder->code_point = byte & 0x0fU;
		if (byte == 0xe0U)
			decoder->lower = 0xa0U;
		if (byte == 0xedU)
			decoder->upper = 0x9fU;
	} else if (byte >= 0xf0U && byte <= 0xf4U) {
		decoder->needed = 3;
		decoder->code_point = byte & 0x07U;
		if (byte == 0xf0U)
			decoder->lower = 0x90U;
		if (byte == 0xf4U)
			decoder->upper = 0x8fU;
	} else {
		/* A byte that starts nothing. */
		*error = 1;
	}

	/* Succeeded: the byte is used. */
	return 0;
}

/*
 * Handles a decoding error: a fatal decoder throws a TypeError (and its
 * stream starts anew), any other appends the replacement character.
 */
static int
encoding_error(
	struct vm_realm *realm,
	struct encoding_decoder *decoder,
	struct wb_units *out)
{
	int status;

	/* A fatal decoder throws. */
	if (decoder->fatal) {
		encoding_reset(decoder);
		decoder->bom_seen = 0;
		status = vm_throw_type_error(realm, "Failed to execute 'decode' on 'TextDecoder': The encoded data was not valid.");
		return status;
	}

	/* Succeeded: the replacement character. */
	status = encoding_emit(decoder, ENCODING_REPLACEMENT, out);
	if (status != 0)
		return status;
	return 0;
}

/* Appends a decoded code point, dropping the stream's leading byte order mark unless ignoreBOM. */
static int
encoding_emit(
	struct encoding_decoder *decoder,
	uint32_t code_point,
	struct wb_units *out)
{
	int first;
	int status;

	/* The first code point of the stream is where the mark may be. */
	first = !decoder->bom_seen;
	decoder->bom_seen = 1;
	if (first && code_point == ENCODING_BOM && !decoder->ignore_bom)
		return 0;

	/* Succeeded: the code point. */
	status = wb_units_append_code_point(out, code_point);
	if (status != 0)
		return status;
	return 0;
}

/* Puts the decoder between sequences. */
static void
encoding_reset(
	struct encoding_decoder *decoder)
{
	/* Nothing under way, and any byte may continue the next sequence's first. */
	decoder->needed = 0;
	decoder->seen = 0;
	decoder->code_point = 0;
	decoder->lower = 0x80U;
	decoder->upper = 0xbfU;
}

/*
 * Reads the code point at a place of a string (a surrogate pair's, or
 * U+FFFD for a lone surrogate) and reports how many units it took.
 */
static size_t
encoding_next_code_point(
	const struct vm_text *text,
	size_t index,
	uint32_t *code_point)
{
	uint16_t unit;
	uint16_t next;

	/* A unit that is not a surrogate is itself. */
	unit = vm_text_at(text, index);
	if (unit < 0xd800U || unit > 0xdfffU) {
		*code_point = unit;
		return 1;
	}

	/* A trailing surrogate on its own, or a leading one at the end, is replaced. */
	*code_point = ENCODING_REPLACEMENT;
	if (unit > 0xdbffU || index + 1U >= vm_text_length(text))
		return 1;

	/* A leading surrogate needs a trailing one after it. */
	next = vm_text_at(text, index + 1U);
	if (next < 0xdc00U || next > 0xdfffU)
		return 1;

	/* Succeeded: the pair's code point. */
	*code_point = 0x10000U + (((uint32_t)unit - 0xd800U) << 10) + ((uint32_t)next - 0xdc00U);
	return 2;
}
