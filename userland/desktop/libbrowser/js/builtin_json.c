/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * JSON: parse (with a reviver) and stringify (with a replacer function or
 * property list, indentation, toJSON, and the error for a cycle).  The
 * parser is recursive descent over the string's code units; nesting deeper
 * than JSON_DEPTH_MAX is a RangeError rather than a C stack overflow.
 */

#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The deepest nesting JSON.parse and JSON.stringify follow. */
#define JSON_DEPTH_MAX 2000U

/* The longest numeral read. */
#define JSON_NUMERAL_MAX 400U

/*
 * One JSON.parse owns this stack state while following its coerced text.
 */
struct json_parser {
	struct vm_realm *realm;
	vm_value text;
	uint32_t position;
	unsigned depth;
	vm_value root_value;
	vm_value holder;
	vm_value root_key;
	vm_value reviver;

	/* With a reviver, what was read where: a record of each value, the last one's index and the last container's members. */
	int recording;
	struct wb_vector records;
	size_t record;
	vm_value shadow;
};

/*
 * What JSON.parse read at one place, for the reviver's third argument: the
 * value, its place in the text and, for an object or an array, an object
 * with no prototype that maps each member's key to the member's record.
 */
struct json_record {
	vm_value value;
	vm_value shadow;
	uint32_t start;
	uint32_t end;
};

/* One recursive parser container retains names and children before they are installed in its object. */
struct json_parse_roots {
 struct json_parser *parser;
 vm_value container;
 vm_value name;
 vm_value key;
 vm_value member;
 vm_value shadow;
};

/* One reviver operation retains its saved value independently of callback mutations to the holder. */
struct json_reviver_roots {
 struct vm_realm *realm;
 vm_value reviver;
 vm_value holder;
 vm_value key;
 vm_value value;
 vm_value name;
 vm_value key_value;
 struct json_parser *parser;
 size_t record;
};

/*
 * The state of one JSON.stringify: the replacer (a function or
 * undefined), the property list (an array or undefined), the indentation
 * unit and the current one, the objects being serialized (for cycles) and
 * the output. Its four C buffers are released before this call returns;
 * a registered tracer retains all managed state across reentrant callbacks.
 */
struct json_writer {
	struct vm_realm *realm;
	vm_value replacer;
	vm_value keys;
	vm_value holder;
	vm_value root_key;
	struct wb_units gap;
	struct wb_units indent;
	struct wb_vector stack;
	struct wb_units out;
};

/* One property operation retains its receiver, key and callback temporaries until every early return has retired. */
struct json_property_roots {
 struct json_writer *writer;
 vm_value holder;
 vm_value key;
 vm_value value;
 vm_value method;
 vm_value key_value;
 vm_value method_key;
};

static int json_parse(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int json_stringify(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int json_raw(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int json_is_raw(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int json_raw_inner(struct json_parser *parser, const vm_value *args, unsigned count, vm_value *result);
static int json_fail(struct json_parser *parser, const char *message);
static int json_fail_token(struct json_parser *parser);
static int json_append_units(const struct vm_text *text, uint32_t first, uint32_t end, struct wb_units *out);
static int json_append_ascii(struct wb_units *out, const char *ascii);
static void json_skip_space(struct json_parser *parser);
static uint16_t json_peek(const struct json_parser *parser);
static int json_value(struct json_parser *parser, vm_value *value);
static int json_object(struct json_parser *parser, vm_value *value);
static int json_array(struct json_parser *parser, vm_value *value);
static int json_string(struct json_parser *parser, vm_value *value);
static int json_number(struct json_parser *parser, vm_value *value);
static int json_word(struct json_parser *parser, const char *word, vm_value word_value, vm_value *value);
static int json_record_push(struct json_parser *parser, vm_value value, uint16_t first, uint32_t start);
static int json_record_member(struct json_parser *parser, vm_value shadow, vm_value key);
static size_t json_record_child(struct json_parser *parser, size_t record, vm_value key);
static void json_trace_records(struct vm_heap *heap, void *context);
static int json_internalize(struct json_parser *parser, vm_value holder, vm_value key, size_t record, vm_value *result, unsigned depth);
static int json_property(struct json_writer *writer, vm_value holder, vm_value key, int *written);
static int json_quote(struct json_writer *writer, const struct vm_string *string);
static int json_serialize_object(struct json_writer *writer, vm_value object);
static int json_serialize_array(struct json_writer *writer, vm_value array);
static int json_enter(struct json_writer *writer, vm_value object);
static int json_text(struct json_writer *writer, const char *text);
static int json_newline(struct json_writer *writer);
static int json_key_value(struct vm_realm *realm, vm_value key, vm_value *value);
static int json_property_list(struct json_writer *writer, vm_value replacer);
static int json_space(struct json_writer *writer, vm_value space);

static void json_trace_values(struct vm_heap *heap, void *context);
static int json_property_inner(struct json_property_roots *roots, int *written);
static int json_raw_write(struct json_writer *writer, vm_value raw);
static int json_property_list_inner(struct json_property_roots *roots);

static int json_parse_inner(struct json_parser *parser, const vm_value *args, unsigned count, vm_value *result);
static int json_parse_container(struct json_parser *parser, vm_value *value, int is_array);
static int json_object_inner(struct json_parse_roots *roots, vm_value *value);
static int json_array_inner(struct json_parse_roots *roots, vm_value *value);
static int json_internalize_inner(struct json_reviver_roots *roots, vm_value *result, unsigned depth);
static int json_context(struct json_reviver_roots *roots, vm_value *context);
static int json_enumerable_keys(struct vm_realm *realm, vm_value object, struct wb_vector *keys);

/*
 * Installs JSON.
 */
int
js_builtin_install_json(
	struct vm_realm *realm)
{
	vm_value json;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &json);

	/* The object, a global, with its two functions. */
	json = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (json == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Publishes the allocated object in the global namespace. */
	error = js_builtin_value(realm, realm->global, "JSON", json, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Publishes parsing only after the global object is installed. */
	error = js_builtin_method(realm, vm_object_of(json), "parse", 2, json_parse);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Adds serialization to the same published JSON object. */
	error = js_builtin_method(realm, vm_object_of(json), "stringify", 3, json_stringify);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* A text that stringify writes as it stands, and the test for one. */
	error = js_builtin_method(realm, vm_object_of(json), "rawJSON", 1, json_raw);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Tells an object that rawJSON made from any other value. */
	error = js_builtin_method(realm, vm_object_of(json), "isRawJSON", 1, json_is_raw);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: JSON is installed. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads a text as JSON.parse(text) reads it, with no reviver, whatever a
 * script has made of JSON.parse.
 *
 * Returns 0, VM_THROWN (the SyntaxError or RangeError is the realm's
 * exception) or an errno value.  Only the caller's slot holds the value: the
 * caller keeps it before anything else can collect.
 */
int
js_json_parse_units(
	struct vm_realm *realm,
	const uint16_t *units,
	size_t length,
	vm_value *result)
{
	struct vm_string *text;
	vm_value argument;
	size_t mark;
	int status;

	/* The text as a string of the heap, in a slot while it is parsed. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);
	text = vm_string_from_units(realm->heap, units, length);
	if (text == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}

	/* The parser of JSON.parse, given the text alone. */
	argument = vm_value_cell(text);
	status = vm_native_run(realm, json_parse, VM_VALUE_UNDEFINED, &argument, 1U, result);
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* Trace all initialized values copied into native vectors while callbacks run. */
static void
json_trace_values(
	struct vm_heap *heap,
	void *context)
{
	struct wb_vector *values;
	size_t index;
	vm_value *slot;

	/* Only published vector entries contain valid VM values. */
	values = context;
	for (index = 0; index < values->count; index++) {
		slot = wb_vector_at(values, index);
		vm_heap_visit_value(heap, slot);
	}
}

/* Retain the input conversion, parsed root and temporary reviver holder through every parser exit. */
static int
json_parse(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct json_parser parser;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Initializes and pins the parser state before input coercion or allocation. */
	memset(&parser, 0, sizeof(parser));
	vm_pin_local(realm->heap, &parser.holder);
	vm_pin_local(realm->heap, &parser.reviver);
	vm_pin_local(realm->heap, &parser.root_key);
	vm_pin_local(realm->heap, &parser.root_value);
	vm_pin_local(realm->heap, &parser.text);
	vm_pin_local(realm->heap, &parser.shadow);
	parser.realm = realm;
	parser.reviver = js_argument(args, count, 1);
	wb_vector_init(&parser.records, sizeof(struct json_record));

	/* Parses and optionally revives the JSON input using the pinned parser frame. */
	status = json_parse_inner(&parser, args, count, result);

	/* The records of a reviver's parse are dropped on every way out. */
	if (parser.recording)
		vm_heap_remove_tracer(realm->heap, json_trace_records, &parser.records);
	wb_vector_release(&parser.records);
	if (status != 0)
		return status;

	/* Succeeded: the caller owns the final parsed or revived value. */
	return 0;
}

/* JSON.parse(text, reviver). */
static int
json_parse_inner(
	struct json_parser *parser,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_realm *realm;
	struct vm_string *text;
	vm_value root;
	vm_value argument;
	size_t record;
	int callable;
	size_t mark;
	int status;

	/* The top-level pinned frame is already registered before input coercion. */
	realm = parser->realm;

	/* The text, then one value and nothing after it but blanks. */
	argument = js_argument(args, count, 0);
	status = vm_to_string(realm, argument, &text);
	if (status != 0)
		return status;

	/* Retain the coerced text in its pinned slot before the first container or string allocation. */
	parser->text = vm_value_cell(text);

	/* A reviver is told where each value was read, so the places are recorded from the start. */
	callable = vm_value_is_callable(parser->reviver);
	if (callable) {
		status = vm_heap_add_tracer(realm->heap, json_trace_records, &parser->records);
		if (status != 0)
			return status;
		parser->recording = 1;
	}

	/* The one value of the text. */
	json_skip_space(parser);
	status = json_value(parser, &parser->root_value);
	if (status != 0)
		return status;
	record = parser->record;

	/* Checks for text following the complete parsed value. */
	json_skip_space(parser);
	if (parser->position < vm_text_length(vm_text_of(parser->text))) {
		status = json_fail(parser, "Unexpected non-whitespace character after JSON");
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted the JSON exception report. */
		return 0;
	}

	/* Publish the parsed root before checking the optional callback. */
	*result = parser->root_value;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(parser->realm->heap);
	vm_pin_local(parser->realm->heap, &root);

	/* A reviver walks the result from a holder { "": result }. */
	if (!parser->recording)
		return vm_pin_return(parser->realm->heap, mark, 0);
	root = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (root == VM_VALUE_EMPTY)
		return vm_pin_return(parser->realm->heap, mark, ENOMEM);

	/* Retain the unpublished holder before allocating its root property key. */
	parser->holder = root;

	/* Allocates the empty root key before interning it. */
	status = js_builtin_string(realm, "", &parser->root_key);
	if (status != 0)
		return vm_pin_return(parser->realm->heap, mark, status);

	/* Interns the root holder key before defining the parsed result. */
	status = vm_key_from_string(realm->heap, (struct vm_string *)vm_value_as_cell(parser->root_key), &parser->root_key);
	if (status != 0)
		return vm_pin_return(parser->realm->heap, mark, status);

	/* The temporary holder supplies the reviver's root receiver. */
	status = vm_object_define(realm->heap, vm_object_of(root), parser->root_key, *result, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(parser->realm->heap, mark, status);

	/* Revives the already parsed root through the actual callback. */
	status = json_internalize(parser, parser->holder, parser->root_key, record, result, 0);
	if (status != 0)
		return vm_pin_return(parser->realm->heap, mark, status);

	/* Succeeded: the final revived root is available. */
	return vm_pin_return(parser->realm->heap, mark, 0);
}

/* Appends the rawJSON property of an object that rawJSON made to the output. */
static int
json_raw_write(
	struct json_writer *writer,
	vm_value raw)
{
	struct vm_property property;
	vm_value key;
	size_t mark;
	int found;
	int status;

	/* Keeps the object in a slot while its key is made. */
	mark = vm_pin_enter(writer->realm->heap);
	vm_pin_argument(writer->realm->heap, &raw);
	key = vm_key_from_ascii(writer->realm->heap, "rawJSON");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(writer->realm->heap, mark, ENOMEM);

	/* The object is frozen, so its own property is the text that was checked. */
	found = vm_object_get_own_ordinary(vm_object_of(raw), key, &property);
	if (!found)
		return vm_pin_return(writer->realm->heap, mark, EINVAL);
	status = vm_string_append_units((struct vm_string *)vm_value_as_cell(*property.value), &writer->out);
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Succeeded: the text is in the output. */
	return vm_pin_return(writer->realm->heap, mark, 0);
}

/*
 * JSON.rawJSON(text): an object that JSON.stringify writes as the text
 * itself.
 */
static int
json_raw(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct json_parser parser;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The parser's state is pinned before the argument becomes a string. */
	memset(&parser, 0, sizeof(parser));
	vm_pin_local(realm->heap, &parser.root_value);
	vm_pin_local(realm->heap, &parser.text);
	parser.realm = realm;

	/* Checks the text and makes the object. */
	status = json_raw_inner(&parser, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the object holds the checked text. */
	return 0;
}

/* Reads the text of rawJSON and makes its frozen object. */
static int
json_raw_inner(
	struct json_parser *parser,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_realm *realm;
	const struct vm_text *text;
	struct vm_string *string;
	struct vm_object *object;
	vm_value argument;
	vm_value made;
	vm_value key;
	uint32_t length;
	uint16_t first;
	uint16_t last;
	size_t mark;
	int done;
	int status;

	/* The text as a string, kept in its pinned slot. */
	realm = parser->realm;
	argument = js_argument(args, count, 0);
	status = vm_to_string(realm, argument, &string);
	if (status != 0)
		return status;
	parser->text = vm_value_cell(string);

	/* Neither end may be white space, and an empty text is no value. */
	text = vm_text_of(parser->text);
	length = (uint32_t)vm_text_length(text);
	first = json_peek(parser);
	if (first == 0x09U ||
	    first == 0x0AU ||
	    first == 0x0DU ||
	    first == 0x20U) {
		status = json_fail_token(parser);
		return status;
	}
	last = 0;
	if (length != 0U)
		last = vm_text_at(text, length - 1U);
	if (length == 0U ||
	    last == 0x09U ||
	    last == 0x0AU ||
	    last == 0x0DU ||
	    last == 0x20U) {
		status = vm_throw_error(realm, VM_ERROR_SYNTAX, "Invalid value for JSON.rawJSON");
		return status;
	}

	/* Only a primitive's text is allowed. */
	if (first == '{' || first == '[') {
		status = json_fail_token(parser);
		return status;
	}

	/* One value and nothing after it. */
	status = json_value(parser, &parser->root_value);
	if (status != 0)
		return status;
	if (parser->position < vm_text_length(vm_text_of(parser->text))) {
		status = json_fail(parser, "Unexpected non-whitespace character after JSON");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &key);

	/* An object with no prototype and one property, rawJSON, holding the text. */
	object = vm_object_create(realm->heap, NULL);
	if (object == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	made = vm_value_cell(object);
	key = vm_key_from_ascii(realm->heap, "rawJSON");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_object_define(realm->heap, vm_object_of(made), key, parser->text, VM_PROPERTY_ENUMERABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The mark that stringify reads, and the object frozen. */
	vm_object_now(vm_object_of(made))->kind = VM_KIND_RAW_JSON;
	status = vm_object_prevent_extensions(vm_object_of(made), &done);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the object is complete. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* JSON.isRawJSON(value). */
static int
json_is_raw(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;
	int is_object;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* An object that rawJSON made carries its kind. */
	value = js_argument(args, count, 0);
	*result = VM_VALUE_FALSE;
	is_object = vm_value_is_object(value);
	if (is_object && vm_object_of(value)->kind == VM_KIND_RAW_JSON)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer is a boolean. */
	return 0;
}

/* JSON.stringify(value, replacer, space). */
static int
json_stringify(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct json_writer writer;
	vm_value wrapper;
	struct vm_string *text;
	vm_value key;
	vm_value argument;
	vm_value replacer;
	int written;
	int callable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Initializes the writer storage before registering its slots and cycle stack. */
	memset(&writer, 0, sizeof(writer));
	writer.realm = realm;
	wb_units_init(&writer.gap);
	wb_units_init(&writer.indent);
	wb_units_init(&writer.out);
	wb_vector_init(&writer.stack, sizeof(vm_value));

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &key);
	vm_pin_local(realm->heap, &wrapper);
	vm_pin_local(realm->heap, &writer.holder);
	vm_pin_local(realm->heap, &writer.keys);
	vm_pin_local(realm->heap, &writer.replacer);
	vm_pin_local(realm->heap, &writer.root_key);
	vm_pin_wb_vector(realm->heap, &writer.stack);

	/* Choose callable replacement before considering a property-list array. */
	replacer = js_argument(args, count, 1);
	callable = vm_value_is_callable(replacer);
	status = 0;
	if (callable) {
		writer.replacer = replacer;
	} else {
		status = json_property_list(&writer, replacer);
		if (status != 0)
			goto cleanup;
	}

	/* The optional gap is prepared after the replacer list has settled. */
	argument = js_argument(args, count, 2);
	status = json_space(&writer, argument);
	if (status != 0)
		goto cleanup;

	/* The value, as the "" property of a wrapper object. */
	wrapper = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (wrapper == VM_VALUE_EMPTY) {
		status = ENOMEM;
		goto cleanup;
	}

	/* Retain the unpublished holder before allocating its empty key. */
	writer.holder = wrapper;

	/* The key "". */
	status = js_builtin_string(realm, "", &key);
	if (status != 0)
		goto cleanup;

	/* The key remains owned if interning or holder definition collects. */
	writer.root_key = key;

	/* Interns the key before publishing the original value in its holder. */
	status = vm_key_from_string(realm->heap, (struct vm_string *)vm_value_as_cell(key), &key);
	if (status != 0)
		goto cleanup;

	/* The key remains owned if interning or holder definition collects. */
	writer.root_key = key;

	/* The original argument remains unchanged until serialization starts. */
	argument = js_argument(args, count, 0);
	status = vm_object_define(realm->heap, vm_object_of(wrapper), key, argument, VM_PROPERTY_DEFAULT);
	if (status != 0)
		goto cleanup;

	/* Serializes the holder property with its root key. */
	written = 0;
	status = json_property(&writer, wrapper, key, &written);
	if (status != 0)
		goto cleanup;

	/* The text, or undefined when the value has none. */
	*result = VM_VALUE_UNDEFINED;
	if (written) {
		status = vm_units_string(realm, writer.out.data, writer.out.length, &text);
		if (status != 0)
			goto cleanup;

		/* Publishes the complete allocated serialization. */
		*result = vm_value_cell(text);
	}

	/* The writer's buffers are no longer needed. */
cleanup:
	wb_units_release(&writer.gap);
	wb_units_release(&writer.indent);
	wb_units_release(&writer.out);
	wb_vector_release(&writer.stack);
	if (status != 0) {
		*result = VM_VALUE_UNDEFINED;
		return status;
	}

	/* Succeeded: complete text or the original undefined outcome is available. */
	return 0;
}

/* The units of the text on each side of an unexpected token that its SyntaxError quotes, and the shortest text quoted with them (V8's). */
#define JSON_CONTEXT_UNITS	10U
#define JSON_CONTEXT_MIN	(JSON_CONTEXT_UNITS * 2U + 1U)

/*
 * Throws the SyntaxError of a text that is not JSON, with V8's words: the
 * message ("... in JSON"), then the position of the unit that is wrong and
 * its line and column (from 1; a line ends at a CR, an LF or a CR LF).
 */
static int
json_fail(
	struct json_parser *parser,
	const char *message)
{
	const struct vm_text *source;
	char text[200];
	uint32_t index;
	uint32_t line;
	uint32_t line_start;
	uint16_t unit;
	uint16_t next;
	int printed;
	int status;

	/* The line and the column of the position. */
	source = vm_text_of(parser->text);
	line = 1;
	line_start = 0;
	for (index = 0; index < parser->position && index < vm_text_length(source); index++) {
		unit = vm_text_at(source, index);
		if (unit == '\r' && index + 1U < parser->position) {
			/* A CR LF ends one line. */
			next = vm_text_at(source, index + 1U);
			if (next == '\n') {
				index++;
				unit = next;
			}
		}
		if (unit == '\r' || unit == '\n') {
			line++;
			line_start = index + 1U;
		}
	}

	/* The message with the place. */
	printed = snprintf(text, sizeof(text), "%s at position %u (line %u column %u)", message, (unsigned)parser->position, (unsigned)line,
	    (unsigned)(parser->position - line_start + 1U));
	if (printed < 0)
		return EIO;

	/* Raises the formatted syntax diagnostic through the existing VM. */
	status = vm_throw_error(parser->realm, VM_ERROR_SYNTAX, text);
	return status;
}

/*
 * Throws the SyntaxError of a unit that cannot stand where it is (V8's words
 * for an unexpected token): the end of the text, or the unit with the text
 * around it (the whole text when it is short, else up to ten units on each
 * side, with ... where it is cut); a text that is "undefined", "NaN",
 * "Infinity" or "[object Object]" (what a value that is no JSON text gives)
 * is named alone.  The units are the text's own, a surrogate alone too.
 */
static int
json_fail_token(
	struct json_parser *parser)
{
	static const char *const special[] = { "undefined", "NaN", "Infinity", "[object Object]" };
	struct wb_buffer named;
	struct wb_units out;
	struct vm_string *message;
	const struct vm_text *text;
	uint32_t position;
	uint32_t first;
	uint32_t end;
	size_t index;
	int same;
	int status;

	/* The end of the text. */
	text = vm_text_of(parser->text);
	position = parser->position;
	if (position >= vm_text_length(text)) {
		status = vm_throw_error(parser->realm, VM_ERROR_SYNTAX, "Unexpected end of JSON input");
		return status;
	}

	/* A text that a value which is no JSON text gives: named alone. */
	for (index = 0; index < sizeof(special) / sizeof(special[0]); index++) {
		same = vm_text_equal_ascii(text, special[index]);
		if (same) {
			wb_buffer_init(&named);
			status = wb_buffer_printf(&named, "\"%s\" is not valid JSON", special[index]);
			if (status == 0)
				status = vm_throw_error(parser->realm, VM_ERROR_SYNTAX, wb_buffer_string(&named));
			wb_buffer_release(&named);
			return status;
		}
	}

	/* The unit. */
	wb_units_init(&out);
	status = json_append_ascii(&out, "Unexpected token '");
	if (status == 0)
		status = json_append_units(text, position, position + 1U, &out);
	if (status == 0)
		status = json_append_ascii(&out, "', ");

	/* The text around it: all of a short one; else cut at the start, on both sides, or at the end. */
	first = 0;
	end = (uint32_t)vm_text_length(text);
	if (status == 0 && vm_text_length(text) >= JSON_CONTEXT_MIN) {
		if (position >= JSON_CONTEXT_UNITS) {
			first = position - JSON_CONTEXT_UNITS;
			status = json_append_ascii(&out, "...");
		}
		if (position < vm_text_length(text) - JSON_CONTEXT_UNITS)
			end = position + JSON_CONTEXT_UNITS;
	}
	if (status == 0)
		status = json_append_ascii(&out, "\"");
	if (status == 0)
		status = json_append_units(text, first, end, &out);
	if (status == 0)
		status = json_append_ascii(&out, "\"");
	if (status == 0 && end < vm_text_length(text))
		status = json_append_ascii(&out, "...");
	if (status == 0)
		status = json_append_ascii(&out, " is not valid JSON");

	/* The error. */
	if (status == 0) {
		status = vm_units_string(parser->realm, out.data, out.length, &message);
		if (status == 0)
			status = vm_throw_error_string(parser->realm, VM_ERROR_SYNTAX, vm_value_cell(message));
	}
	wb_units_release(&out);
	return status;
}

/* Appends the units of a part of a text as they are. Returns 0 or ENOMEM. */
static int
json_append_units(
	const struct vm_text *text,
	uint32_t first,
	uint32_t end,
	struct wb_units *out)
{
	uint32_t index;
	uint16_t unit;
	int status;

	/* Each unit. */
	for (index = first; index < end; index++) {
		unit = vm_text_at(text, index);
		status = wb_units_append(out, &unit, 1);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Appends ASCII text as units. Returns 0 or ENOMEM. */
static int
json_append_ascii(
	struct wb_units *out,
	const char *ascii)
{
	uint16_t unit;
	size_t index;
	int status;

	/* Each byte is one unit. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)ascii[index];
		status = wb_units_append(out, &unit, 1);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Skips JSON's white space. */
static void
json_skip_space(
	struct json_parser *parser)
{
	const struct vm_text *text;
	uint16_t unit;

	/* Tab, line feed, carriage return and space. */
	text = vm_text_of(parser->text);
	while (parser->position < vm_text_length(text)) {
		unit = vm_text_at(text, parser->position);
		if (unit != 0x09U &&
		    unit != 0x0AU &&
		    unit != 0x0DU &&
		    unit != 0x20U)
			break;
		parser->position++;
	}

	/* Succeeded: the cursor names the next non-whitespace unit or the end. */
	return;
}

/* Reports the next code unit (0 at the end). */
static uint16_t
json_peek(
	const struct json_parser *parser)
{
	const struct vm_text *text;

	/* The end. */
	text = vm_text_of(parser->text);
	if (parser->position >= vm_text_length(text))
		return 0;

	/* The unit. */
	return vm_text_at(text, parser->position);
}

/* Reads a value. */
static int
json_value(
	struct json_parser *parser,
	vm_value *value)
{
	uint32_t start;
	uint16_t unit;
	int status;

	/* A task asked to end stops a long text. */
	status = vm_heap_count_step(parser->realm->heap);
	if (status != 0)
		return status;

	/* By its first character. */
	start = parser->position;
	unit = json_peek(parser);
	switch (unit) {
	case '{':
		status = json_object(parser, value);
		if (status != 0)
			return status;
		break;
	case '[':
		status = json_array(parser, value);
		if (status != 0)
			return status;
		break;
	case '"':
		status = json_string(parser, value);
		if (status != 0)
			return status;
		break;
	case 't':
		status = json_word(parser, "true", VM_VALUE_TRUE, value);
		if (status != 0)
			return status;
		break;
	case 'f':
		status = json_word(parser, "false", VM_VALUE_FALSE, value);
		if (status != 0)
			return status;
		break;
	case 'n':
		status = json_word(parser, "null", VM_VALUE_NULL, value);
		if (status != 0)
			return status;
		break;
	default:
		if (unit == '-' ||
		    (unit >= '0' && unit <= '9')) {
			status = json_number(parser, value);
			if (status != 0)
				return status;
		} else {
			status = json_fail_token(parser);
			if (status != 0)
				return status;
		}

		/* The value is read. */
		break;
	}

	/* Reports whether it was read. */
	if (status != 0)
		return status;

	/* A reviver's parse records where the value was read. */
	if (parser->recording) {
		status = json_record_push(parser, *value, unit, start);
		if (status != 0)
			return status;
	}

	/* Succeeded: the VM accepted the JSON exception report. */
	return 0;
}

/* Records a value just read, which starts with the given unit at the given place. */
static int
json_record_push(
	struct json_parser *parser,
	vm_value value,
	uint16_t first,
	uint32_t start)
{
	struct json_record record;
	int status;

	/* Only an object or an array has members to map. */
	record.value = value;
	record.shadow = VM_VALUE_UNDEFINED;
	if (first == '{' || first == '[')
		record.shadow = parser->shadow;
	record.start = start;
	record.end = parser->position;

	/* The record's index is what its container maps the key to. */
	parser->record = parser->records.count;
	status = wb_vector_push(&parser->records, &record);
	if (status != 0)
		return status;

	/* Succeeded: the record is kept. */
	return 0;
}

/* Maps a member's key in a container's shadow to the record of the value just read. */
static int
json_record_member(
	struct json_parser *parser,
	vm_value shadow,
	vm_value key)
{
	int status;

	/* A later member of the same key replaces the earlier one, as in the object. */
	status = vm_object_define(parser->realm->heap, vm_object_of(shadow), key, vm_value_number((double)parser->record), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the key names the record. */
	return 0;
}

/* Reports the record of a member of a recorded container; SIZE_MAX when there is none. */
static size_t
json_record_child(
	struct json_parser *parser,
	size_t record,
	vm_value key)
{
	struct json_record *entry;
	struct vm_property property;
	int is_object;
	int found;

	/* A primitive has no member. */
	if (record == SIZE_MAX)
		return SIZE_MAX;
	entry = wb_vector_at(&parser->records, record);
	is_object = vm_value_is_object(entry->shadow);
	if (!is_object)
		return SIZE_MAX;

	/* A key the text did not have. */
	found = vm_object_get_own_ordinary(vm_object_of(entry->shadow), key, &property);
	if (!found)
		return SIZE_MAX;
	return (size_t)vm_value_as_number(*property.value);
}

/* Trace the values and the shadows of the records while a reviver runs. */
static void
json_trace_records(
	struct vm_heap *heap,
	void *context)
{
	struct wb_vector *records;
	struct json_record *entry;
	size_t index;

	/* Only pushed records hold values. */
	records = context;
	for (index = 0; index < records->count; index++) {
		entry = wb_vector_at(records, index);
		vm_heap_visit_value(heap, &entry->value);
		vm_heap_visit_value(heap, &entry->shadow);
	}
}

/* Own recursive parser temporaries before allocating an unpublished object or array. */
static int
json_parse_container(
	struct json_parser *parser,
	vm_value *value,
	int is_array)
{
	struct json_parse_roots roots;
	size_t mark;
	int status;

	/* Pins container parsing temporaries before any recursive allocation. */
	mark = vm_pin_enter(parser->realm->heap);
	vm_pin_local(parser->realm->heap, &roots.container);
	vm_pin_local(parser->realm->heap, &roots.name);
	vm_pin_local(parser->realm->heap, &roots.key);
	vm_pin_local(parser->realm->heap, &roots.member);
	vm_pin_local(parser->realm->heap, &roots.shadow);
	roots.parser = parser;

	/* Every syntax failure and depth-limit exit passes through the same wrapper. */
	if (is_array) {
		status = json_array_inner(&roots, value);
	} else {
		status = json_object_inner(&roots, value);
	}
	if (status != 0)
		return vm_pin_return(parser->realm->heap, mark, status);

	/* The container's record takes the map of its members. */
	parser->shadow = roots.shadow;

	/* Succeeded: the completed container has transferred to its caller's slot. */
	return vm_pin_return(parser->realm->heap, mark, 0);
}

/* Reads an object. */
static int
json_object(
	struct json_parser *parser,
	vm_value *value)
{
	int status;

	/* Keep the container and unfinished property values alive until this recursive parse returns. */
	status = json_parse_container(parser, value, 0);
	if (status != 0)
		return status;

	/* Succeeded: the enclosing frame now owns the completed container. */
	return 0;
}

/* Parse the container while its wrapper retains unpublished children and property names. */
static int
json_object_inner(
	struct json_parse_roots *roots,
	vm_value *value)
{
	struct json_parser *parser;
	vm_value object;
	const char *missing;
	uint16_t unit;
	size_t mark;
	int status;

	/* The active container frame owns every recursive temporary. */
	parser = roots->parser;

	/* Too deep. */
	if (parser->depth >= JSON_DEPTH_MAX) {
		status = vm_throw_range_error(parser->realm, "JSON nested too deeply");
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted the JSON exception report. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(parser->realm->heap);
	vm_pin_local(parser->realm->heap, &object);

	/* The object. */
	object = vm_value_cell(vm_object_create(parser->realm->heap, parser->realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(parser->realm->heap, mark, ENOMEM);

	/* Publishes the container before reading its recursive children. */
	roots->container = object;
	*value = roots->container;
	if (parser->recording) {
		roots->shadow = vm_value_cell(vm_object_create(parser->realm->heap, NULL));
		if (roots->shadow == VM_VALUE_EMPTY)
			return vm_pin_return(parser->realm->heap, mark, ENOMEM);
	}
	parser->position++;
	parser->depth++;
	json_skip_space(parser);
	unit = json_peek(parser);
	if (unit == '}') {
		parser->position++;
		parser->depth--;
		return vm_pin_return(parser->realm->heap, mark, 0);
	}

	/* Each "name": value, separated by commas (after one, the words for a missing name are others). */
	missing = "Expected property name or '}' in JSON";
	for (;;) {
		json_skip_space(parser);
		unit = json_peek(parser);
		if (unit != '"') {
			status = json_fail(parser, missing);
			if (status != 0)
				return vm_pin_return(parser->realm->heap, mark, status);

			/* Succeeded: the invalid input was reported through the VM. */
			return vm_pin_return(parser->realm->heap, mark, 0);
		}

		/* Reads the checked quoted property name. */
		status = json_string(parser, &roots->name);
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);
		json_skip_space(parser);
		unit = json_peek(parser);
		if (unit != ':') {
			status = json_fail(parser, "Expected ':' after property name in JSON");
			if (status != 0)
				return vm_pin_return(parser->realm->heap, mark, status);

			/* Succeeded: the invalid input was reported through the VM. */
			return vm_pin_return(parser->realm->heap, mark, 0);
		}

		/* Advances beyond the checked syntax token. */
		parser->position++;
		json_skip_space(parser);
		status = json_value(parser, &roots->member);
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);

		/* Interns the parsed name as an object property key. */
		status = vm_key_from_string(parser->realm->heap, (struct vm_string *)vm_value_as_cell(roots->name), &roots->key);
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);

		/* Defines the completed value using its resolved key. */
		status = vm_object_define(parser->realm->heap, vm_object_of(object), roots->key, roots->member, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);
		if (parser->recording) {
			status = json_record_member(parser, roots->shadow, roots->key);
			if (status != 0)
				return vm_pin_return(parser->realm->heap, mark, status);
		}
		json_skip_space(parser);
		unit = json_peek(parser);
		if (unit == ',') {
			parser->position++;
			missing = "Expected double-quoted property name in JSON";
			continue;
		}

		/* The end of the object. */
		unit = json_peek(parser);
		if (unit == '}') {
			parser->position++;
			parser->depth--;
			return vm_pin_return(parser->realm->heap, mark, 0);
		}

		/* Anything else is not JSON. */
		status = json_fail(parser, "Expected ',' or '}' after property value in JSON");
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);

		/* Succeeded: the invalid input was reported through the VM. */
		return vm_pin_return(parser->realm->heap, mark, 0);
	}
}

/* Reads an array. */
static int
json_array(
	struct json_parser *parser,
	vm_value *value)
{
	int status;

	/* Keep the container and unfinished property values alive until this recursive parse returns. */
	status = json_parse_container(parser, value, 1);
	if (status != 0)
		return status;

	/* Succeeded: the enclosing frame now owns the completed container. */
	return 0;
}

/* Parse the container while its wrapper retains unpublished children and property names. */
static int
json_array_inner(
	struct json_parse_roots *roots,
	vm_value *value)
{
	struct json_parser *parser;
	vm_value array;
	uint16_t unit;
	size_t mark;
	int status;

	/* The active container frame owns every recursive temporary. */
	parser = roots->parser;

	/* Too deep. */
	if (parser->depth >= JSON_DEPTH_MAX) {
		status = vm_throw_range_error(parser->realm, "JSON nested too deeply");
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted the JSON exception report. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(parser->realm->heap);
	vm_pin_local(parser->realm->heap, &array);

	/* The array. */
	array = vm_value_cell(vm_array_create(parser->realm->heap, parser->realm->array_prototype));
	if (array == VM_VALUE_EMPTY)
		return vm_pin_return(parser->realm->heap, mark, ENOMEM);

	/* Publishes the container before reading its recursive children. */
	roots->container = array;
	*value = roots->container;
	if (parser->recording) {
		roots->shadow = vm_value_cell(vm_array_create(parser->realm->heap, NULL));
		if (roots->shadow == VM_VALUE_EMPTY)
			return vm_pin_return(parser->realm->heap, mark, ENOMEM);
	}
	parser->position++;
	parser->depth++;
	json_skip_space(parser);
	unit = json_peek(parser);
	if (unit == ']') {
		parser->position++;
		parser->depth--;
		return vm_pin_return(parser->realm->heap, mark, 0);
	}

	/* Each value, separated by commas. */
	for (;;) {
		json_skip_space(parser);
		status = json_value(parser, &roots->member);
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);

		/* Defines the completed value using its resolved key. */
		roots->key = vm_value_int32((int32_t)vm_object_now(vm_object_of(array))->length);
		status = vm_object_define(parser->realm->heap, vm_object_of(array), roots->key, roots->member, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);
		if (parser->recording) {
			status = json_record_member(parser, roots->shadow, roots->key);
			if (status != 0)
				return vm_pin_return(parser->realm->heap, mark, status);
		}
		json_skip_space(parser);
		unit = json_peek(parser);
		if (unit == ',') {
			parser->position++;
			continue;
		}

		/* The end of the array. */
		unit = json_peek(parser);
		if (unit == ']') {
			parser->position++;
			parser->depth--;
			return vm_pin_return(parser->realm->heap, mark, 0);
		}

		/* Anything else is not JSON. */
		status = json_fail(parser, "Expected ',' or ']' after array element in JSON");
		if (status != 0)
			return vm_pin_return(parser->realm->heap, mark, status);

		/* Succeeded: the invalid input was reported through the VM. */
		return vm_pin_return(parser->realm->heap, mark, 0);
	}
}

/* Reads a string with its escapes. */
static int
json_string(
	struct json_parser *parser,
	vm_value *value)
{
	struct wb_units units;
	struct vm_string *string;
	uint16_t unit;
	uint16_t decoded;
	unsigned digit;
	int hex;
	int status;

	/* Past the quote, each unit up to the closing one. */
	parser->position++;
	wb_units_init(&units);
	status = 0;
	for (;;) {
		if (parser->position >= vm_text_length(vm_text_of(parser->text))) {
			status = json_fail(parser, "Unterminated string in JSON");
			if (status != 0)
				goto cleanup;
			break;
		}

		/* The next unit. */
		unit = vm_text_at(vm_text_of(parser->text), parser->position);
		parser->position++;
		if (unit == '"')
			break;
		if (unit < 0x20U) {
			parser->position--;
			status = json_fail(parser, "Bad control character in string literal in JSON");
			if (status != 0)
				goto cleanup;
			break;
		}

		/* A plain unit. */
		if (unit != '\\') {
			status = wb_units_append(&units, &unit, 1);
			if (status != 0)
				goto cleanup;
			continue;
		}

		/* An escape. */
		unit = json_peek(parser);
		parser->position++;
		decoded = 0;
		switch (unit) {
		case '"':
		case '\\':
		case '/':
			decoded = unit;
			break;
		case 'b':
			decoded = 0x08U;
			break;
		case 'f':
			decoded = 0x0CU;
			break;
		case 'n':
			decoded = 0x0AU;
			break;
		case 'r':
			decoded = 0x0DU;
			break;
		case 't':
			decoded = 0x09U;
			break;
		case 'u':
			for (digit = 0; digit < 4U; digit++) {
				unit = json_peek(parser);
				hex = -1;
				if (unit >= '0' && unit <= '9')
					hex = unit - '0';
				if ((unit | 0x20U) >= 'a' && (unit | 0x20U) <= 'f')
					hex = (int)((unit | 0x20U) - 'a') + 10;
				if (hex < 0)
					break;
				decoded = (uint16_t)(decoded * 16U + (unsigned)hex);
				parser->position++;
			}

			/* Four hex digits are needed. */
			if (digit < 4U) {
				status = json_fail(parser, "Bad Unicode escape in JSON");
				if (status != 0)
					goto cleanup;
			}

			break;
		default:
			/* The unit after the backslash is the one that is wrong; the end of the text there is an unexpected end. */
			parser->position--;
			if (parser->position >= vm_text_length(vm_text_of(parser->text)))
				status = json_fail_token(parser);
			else
				status = json_fail(parser, "Bad escaped character in JSON");
			if (status != 0)
				goto cleanup;
			break;
		}

		/* The decoded unit. */
		if (status != 0)
			goto cleanup;

		/* Appends only a completely decoded escape. */
		status = wb_units_append(&units, &decoded, 1);
		if (status != 0)
			goto cleanup;
	}

	/* The string. */
	if (status == 0) {
		string = vm_string_from_units(parser->realm->heap, units.data, units.length);
		if (string == NULL) {
			status = ENOMEM;
			goto cleanup;
		}

		/* Publishes only the complete allocated string. */
		*value = vm_value_cell(string);
	}

	/* The list is no longer needed. */
cleanup:
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the decoded string is available and conversion storage is released. */
	return 0;
}

/* Reads a number: -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?. */
static int
json_number(
	struct json_parser *parser,
	vm_value *value)
{
	char numeral[JSON_NUMERAL_MAX + 1U];
	size_t length;
	uint16_t unit;
	uint32_t digits;
	int negative;
	double number;
	int status;

	/* The sign. */
	length = 0;
	negative = 0;
	unit = json_peek(parser);
	if (unit == '-') {
		negative = 1;
		parser->position++;
	}

	/* The integer part: 0, or a digit other than 0 and more digits. */
	unit = json_peek(parser);
	if (unit < '0' || unit > '9') {
		status = json_fail(parser, "No number after minus sign in JSON");
		if (status != 0)
			return status;

		/* Succeeded: the invalid input was reported through the VM. */
		return 0;
	}

	/* Reads integer digits after the valid first character. */
	digits = 0;
	while (unit >= '0' && unit <= '9') {
		if (length < JSON_NUMERAL_MAX)
			numeral[length++] = (char)unit;
		parser->position++;
		digits++;
		if (unit == '0' && digits == 1U)
			break;
		unit = json_peek(parser);
	}

	/* A leading 0 is alone. */
	unit = json_peek(parser);
	if (digits == 1U &&
	    numeral[0] == '0' &&
	    unit >= '0' &&
	    unit <= '9') {
		status = json_fail(parser, "Unexpected number in JSON");
		if (status != 0)
			return status;

		/* Succeeded: the invalid input was reported through the VM. */
		return 0;
	}

	/* The fraction. */
	if (unit == '.') {
		parser->position++;
		if (length < JSON_NUMERAL_MAX)
			numeral[length++] = '.';
		unit = json_peek(parser);
		if (unit < '0' || unit > '9') {
			status = json_fail(parser, "Unterminated fractional number in JSON");
			if (status != 0)
				return status;

			/* Succeeded: the invalid input was reported through the VM. */
			return 0;
		}
		while (unit >= '0' && unit <= '9') {
			if (length < JSON_NUMERAL_MAX)
				numeral[length++] = (char)unit;
			parser->position++;
			unit = json_peek(parser);
		}
	}

	/* The exponent. */
	if (unit == 'e' || unit == 'E') {
		parser->position++;
		if (length < JSON_NUMERAL_MAX)
			numeral[length++] = 'e';
		unit = json_peek(parser);
		if (unit == '+' || unit == '-') {
			if (length < JSON_NUMERAL_MAX)
				numeral[length++] = (char)unit;
			parser->position++;
			unit = json_peek(parser);
		}

		/* The exponent needs digits. */
		if (unit < '0' || unit > '9') {
			status = json_fail(parser, "Exponent part is missing a number in JSON");
			if (status != 0)
				return status;

			/* Succeeded: the invalid input was reported through the VM. */
			return 0;
		}
		while (unit >= '0' && unit <= '9') {
			if (length < JSON_NUMERAL_MAX)
				numeral[length++] = (char)unit;
			parser->position++;
			unit = json_peek(parser);
		}
	}

	/* The number, read exactly. */
	number = vm_number_parse(numeral, length);
	if (negative)
		number = -number;
	*value = vm_value_number(number);
	return 0;
}

/* Reads true, false or null. */
static int
json_word(
	struct json_parser *parser,
	const char *word,
	vm_value word_value,
	vm_value *value)
{
	size_t index;
	uint16_t unit;
	int status;

	/* Each letter. */
	for (index = 0; word[index] != '\0'; index++) {
		unit = json_peek(parser);
		if (unit != (uint16_t)word[index]) {
			status = json_fail_token(parser);
			if (status != 0)
				return status;

			/* Succeeded: the invalid input was reported through the VM. */
			return 0;
		}

		/* Advances beyond the checked syntax token. */
		parser->position++;
	}

	/* The value. */
	*value = word_value;
	return 0;
}

/* Snapshot enumerable string names completely before the first child reviver can alter later descriptors. */
static int
json_enumerable_keys(
	struct vm_realm *realm,
	vm_value object,
	struct wb_vector *keys)
{
	uint32_t attributes;
	vm_value key;
	size_t item;
	size_t selected;
	int is_index;
	int is_string;
	int found;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &key);
	vm_pin_argument(realm->heap, &object);

	/* The caller's vector tracer retains original and selected names through all descriptor callbacks. */
	status = vm_own_property_keys(realm, vm_object_of(object), keys);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Symbols are omitted before GetOwnProperty, including Symbols invented by a Proxy trap. */
	selected = 0;
	for (item = 0; item < keys->count; item++) {
		key = *(vm_value *)wb_vector_at(keys, item);
		is_index = vm_value_is_int32(key);
		is_string = vm_value_is_string(key);
		if (!is_index && !is_string)
			continue;

		/* A missing or nonenumerable own property contributes no name to this snapshot. */
		status = vm_get_own_attributes(realm, vm_object_of(object), key, &attributes, &found);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (!found)
			continue;
		if ((attributes & VM_PROPERTY_ENUMERABLE) == 0U)
			continue;

		/* Compaction replaces only entries whose descriptor has already been inspected. */
		*(vm_value *)wb_vector_at(keys, selected) = key;
		selected++;
	}

	/* Publish the immutable name sequence before any child value is read. */
	keys->count = selected;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Keep one saved holder value alive even if a child callback deletes or replaces the original property. */
static int
json_internalize(
	struct json_parser *parser,
	vm_value holder,
	vm_value key,
	size_t record,
	vm_value *result,
	unsigned depth)
{
	struct json_reviver_roots roots;
	struct vm_realm *realm;
	size_t mark;
	int status;

	/* Pins reviver arguments and callback temporaries across recursive calls. */
	realm = parser->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &roots.reviver);
	vm_pin_local(realm->heap, &roots.holder);
	vm_pin_local(realm->heap, &roots.key);
	vm_pin_local(realm->heap, &roots.value);
	vm_pin_local(realm->heap, &roots.name);
	vm_pin_local(realm->heap, &roots.key_value);
	roots.realm = realm;
	roots.reviver = parser->reviver;
	roots.holder = holder;
	roots.key = key;
	roots.parser = parser;
	roots.record = record;

	/* All recursive, property-policy and callback failures retire their pinned frame here. */
	status = json_internalize_inner(&roots, result, depth);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the parent owns the returned reviver value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Walks a parsed value with a reviver (InternalizeJSONProperty). */
static int
json_internalize_inner(
	struct json_reviver_roots *roots,
	vm_value *result,
	unsigned depth)
{
	struct vm_realm *realm;
	struct wb_vector keys;
	struct vm_descriptor descriptor;
	struct json_record *entry;
	vm_value object;
	vm_value element;
	vm_value call_args[3];
	vm_value ignored;
	size_t child;
	uint32_t length;
	uint32_t index;
	size_t item;
	int traced;
	int is_array;
	int is_object;
	int done;
	int same;
	size_t mark;
	int status;

	/* The active reviver frame retains saved values before any callback or depth error. */
	realm = roots->realm;

	/* The value at the key. */
	if (depth > JSON_DEPTH_MAX) {
		status = vm_throw_range_error(realm, "JSON nested too deeply");
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted the JSON exception report. */
		return 0;
	}

	/* The value at the key. */
	status = vm_get(realm, roots->holder, roots->key, &roots->value);
	if (status != 0)
		return status;

	/* A value the reviver has put in place of the one read has no record, nor do its members. */
	if (roots->record != SIZE_MAX) {
		entry = wb_vector_at(&roots->parser->records, roots->record);
		same = vm_same_value(entry->value, roots->value);
		if (!same)
			roots->record = SIZE_MAX;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	call_args[0] = VM_VALUE_UNDEFINED;
	call_args[1] = VM_VALUE_UNDEFINED;
	call_args[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, call_args, 3U);
	vm_pin_local(realm->heap, &descriptor.value);
	vm_pin_local(realm->heap, &element);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_local(realm->heap, &object);

	/* Prepares the one owned key list before any recursive member work. */
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);
	traced = 0;
	status = vm_heap_add_tracer(realm->heap, json_trace_values, &keys);
	if (status != 0)
		goto cleanup;
	traced = 1;

	/* An object's (or an array's) members first, each revived, removed when the reviver answers undefined. */
	is_object = vm_value_is_object(roots->value);
	if (is_object) {
		object = vm_value_cell(vm_object_of(roots->value));
		status = 0;

		/* Classification observes actual Proxy targets without consulting an ordinary brand field. */
		status = vm_is_array(realm, roots->value, &is_array);
		if (status != 0)
			goto cleanup;
		if (is_array) {
			status = js_builtin_length(realm, roots->value, &length);
			if (status != 0)
				goto cleanup;

			/* Snapshots each array index before callbacks start. */
			for (index = 0; index < length; index++) {
				element = vm_value_int32((int32_t)index);
				status = wb_vector_push(&keys, &element);
				if (status != 0)
					goto cleanup;
			}
		} else {
			status = json_enumerable_keys(realm, roots->value, &keys);
			if (status != 0)
				goto cleanup;
		}

		/* Each member revived. */
		for (item = 0; item < keys.count; item++) {
			element = *(vm_value *)wb_vector_at(&keys, item);

			/* The member revived. */
			child = json_record_child(roots->parser, roots->record, element);
			status = json_internalize(roots->parser, roots->value, element, child, &roots->name, depth + 1U);
			if (status != 0)
				goto cleanup;
			if (roots->name == VM_VALUE_UNDEFINED) {
				status = vm_delete(realm, roots->value, element, 0, &ignored);
				if (status != 0)
					goto cleanup;
			} else {
				memset(&descriptor, 0, sizeof(descriptor));
				descriptor.has = VM_HAS_VALUE | VM_HAS_WRITABLE | VM_HAS_ENUMERABLE | VM_HAS_CONFIGURABLE;
				descriptor.attributes = VM_PROPERTY_DEFAULT;
				descriptor.value = roots->name;
				status = vm_define_own_property(realm, vm_object_of(object), element, &descriptor, &done);
				if (status != 0)
					goto cleanup;
			}
		}
	}

	/* The snapshot is released before the enclosing value callback. */
cleanup:
	if (traced)
		vm_heap_remove_tracer(realm->heap, json_trace_values, &keys);
	wb_vector_release(&keys);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The reviver on the value, with the key as a string. */
	status = json_key_value(realm, roots->key, &roots->key_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	/* Keep the callback key independently rooted until vm_call has acquired its arguments. */
	call_args[0] = roots->key_value;
	call_args[1] = roots->value;
	status = json_context(roots, &call_args[2]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_call(realm, roots->reviver, roots->holder, call_args, 3, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the reviver returned the enclosing value. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes the reviver's third argument: a new object, with the source text of an unchanged primitive. */
static int
json_context(
	struct json_reviver_roots *roots,
	vm_value *context)
{
	struct vm_realm *realm;
	struct json_record *entry;
	struct vm_string *source;
	struct vm_object *object;
	struct wb_units units;
	vm_value text;
	vm_value key;
	uint32_t start;
	uint32_t end;
	size_t mark;
	int is_object;
	int status;

	/* The object, in the caller's slot. */
	realm = roots->realm;
	object = vm_object_create(realm->heap, realm->object_prototype);
	if (object == NULL)
		return ENOMEM;
	*context = vm_value_cell(object);

	/* Only a primitive still as it was read has a source. */
	if (roots->record == SIZE_MAX)
		return 0;
	entry = wb_vector_at(&roots->parser->records, roots->record);
	is_object = vm_value_is_object(entry->value);
	if (is_object)
		return 0;
	start = entry->start;
	end = entry->end;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &text);
	vm_pin_local(realm->heap, &key);

	/* The units of the text read, quotes and escapes and all, as a string. */
	wb_units_init(&units);
	status = json_append_units(vm_text_of(roots->parser->text), start, end, &units);
	if (status == 0) {
		status = vm_units_string(realm, units.data, units.length, &source);
		if (status == 0)
			text = vm_value_cell(source);
	}
	wb_units_release(&units);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The property source of the new object. */
	key = vm_key_from_ascii(realm->heap, "source");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_object_define(realm->heap, vm_object_of(*context), key, text, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the context names the source. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Retain one holder operation until its callback and recursive serialization finish. */
static int
json_property(
	struct json_writer *writer,
	vm_value holder,
	vm_value key,
	int *written)
{
	struct json_property_roots roots;
	size_t mark;
	int status;

	/* A task asked to end stops a long serialization. */
	status = vm_heap_count_step(writer->realm->heap);
	if (status != 0)
		return status;

	/* Pins holder, key and callback temporaries across recursive serialization. */
	mark = vm_pin_enter(writer->realm->heap);
	vm_pin_local(writer->realm->heap, &roots.holder);
	vm_pin_local(writer->realm->heap, &roots.key);
	vm_pin_local(writer->realm->heap, &roots.value);
	vm_pin_local(writer->realm->heap, &roots.method);
	vm_pin_local(writer->realm->heap, &roots.key_value);
	vm_pin_local(writer->realm->heap, &roots.method_key);
	roots.writer = writer;
	roots.holder = holder;
	roots.key = key;

	/* All early exits from the property algorithm pass through this ownership boundary. */
	status = json_property_inner(&roots, written);
	if (status == 0)
		status = vm_string_room(writer->realm, writer->out.length, 0);
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Succeeded: the completed property no longer owns callback temporaries. */
	return vm_pin_return(writer->realm->heap, mark, 0);
}

/* Writes one property of a holder (SerializeJSONProperty); written says whether it had a text. */
static int
json_property_inner(
	struct json_property_roots *roots,
	int *written)
{
	struct json_writer *writer;
	struct vm_realm *realm;
	struct vm_bigint *bigint;
	struct vm_object *object;
	struct vm_string *string;
	vm_value call_args[2];
	double number;
	int is_array;
	int has_tojson;
	int is_object;
	int is_string;
	int is_number;
	int infinite;
	int callable;
	size_t mark;
	int status;

	/* Load the actual holder property into the traced value slot. */
	writer = roots->writer;
	realm = writer->realm;
	*written = 0;
	status = vm_get(realm, roots->holder, roots->key, &roots->value);
	if (status != 0)
		return status;

	/* Objects and primitive BigInts consult toJSON before the replacer. */
	is_object = vm_value_is_object(roots->value);
	bigint = vm_value_as_bigint(roots->value);
	has_tojson = is_object;
	if (bigint != NULL)
		has_tojson = 1;
	if (has_tojson) {
		roots->method_key = vm_key_from_ascii(realm->heap, "toJSON");
		if (roots->method_key == VM_VALUE_EMPTY)
			return ENOMEM;

		/* Reads the callback only after its key allocation is checked. */
		status = vm_get(realm, roots->value, roots->method_key, &roots->method);
		if (status != 0)
			return status;
		callable = vm_value_is_callable(roots->method);
		if (callable) {
			status = json_key_value(realm, roots->key, &roots->key_value);
			if (status != 0)
				return status;

			/* Invokes the actual callback after its arguments are ready. */
			status = vm_call(realm, roots->method, roots->value, &roots->key_value, 1, &roots->value);
			if (status != 0)
				return status;
		}
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	call_args[0] = VM_VALUE_UNDEFINED;
	call_args[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, call_args, 2U);

	/* The replacer receives the original holder and a string key. */
	if (writer->replacer != VM_VALUE_UNDEFINED) {
		status = json_key_value(realm, roots->key, &roots->key_value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Calls the replacer after its string key is ready. */
		call_args[0] = roots->key_value;
		call_args[1] = roots->value;

		/* Invokes the actual callback after its arguments are ready. */
		status = vm_call(realm, writer->replacer, roots->holder, call_args, 2, &roots->value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The text of a rawJSON object is written as it stands. */
	is_object = vm_value_is_object(roots->value);
	if (is_object && vm_object_of(roots->value)->kind == VM_KIND_RAW_JSON) {
		status = json_raw_write(writer, roots->value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		*written = 1;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A wrapper stands for its primitive. */
	is_object = vm_value_is_object(roots->value);
	if (is_object) {
		object = vm_object_of(roots->value);
		if (object->kind == VM_KIND_NUMBER) {
			status = vm_to_number(realm, roots->value, &number);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			roots->value = vm_value_number(number);
		} else if (vm_object_now(object)->kind == VM_KIND_STRING) {
			status = vm_to_string(realm, roots->value, &string);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			roots->value = vm_value_cell(string);
		} else if (vm_object_now(object)->kind == VM_KIND_BOOLEAN) {
			roots->value = vm_object_now(object)->internal;
		}
	}

	/* Boxed BigInts expose their stored primitive only after toJSON and replacement. */
	is_object = vm_value_is_object(roots->value);
	if (is_object) {
		object = vm_object_of(roots->value);
		if (object->kind == VM_KIND_BIGINT)
			roots->value = object->internal;
	}

	/* A remaining primitive BigInt has no JSON form. */
	bigint = vm_value_as_bigint(roots->value);
	if (bigint != NULL) {
		status = vm_throw_type_error(realm, "JSON has no way to write a BigInt, so it cannot be serialized");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the VM accepted the exception report. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The kinds of value. */
	*written = 1;
	if (roots->value == VM_VALUE_NULL) {
		status = json_text(writer, "null");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* true and false. */
	if (roots->value == VM_VALUE_TRUE) {
		status = json_text(writer, "true");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* false. */
	if (roots->value == VM_VALUE_FALSE) {
		status = json_text(writer, "false");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A string. */
	is_string = vm_value_is_string(roots->value);
	if (is_string) {
		status = json_quote(writer, (struct vm_string *)vm_value_as_cell(roots->value));
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A number. */
	is_number = vm_value_is_number(roots->value);
	if (is_number) {
		number = vm_value_as_number(roots->value);
		infinite = isinf(number);
		if (number != number || infinite) {
			status = json_text(writer, "null");
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);

			/* Succeeded: the value has its complete JSON text. */
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* Its numeral. */
		status = vm_to_string(realm, roots->value, &string);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Appends the completed number representation to the output. */
		status = vm_string_append_units(string, &writer->out);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* An object that is not a function. */
	is_object = vm_value_is_object(roots->value);
	callable = vm_value_is_callable(roots->value);
	if (is_object && !callable) {
		/* Classify actual Proxy target chains and propagate revoked-array failures. */
		status = vm_is_array(realm, roots->value, &is_array);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (is_array)
			status = json_serialize_array(writer, roots->value);
		else
			status = json_serialize_object(writer, roots->value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* Succeeded: the value has its complete JSON text. */
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* undefined, a function, a symbol: no text. */
	*written = 0;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes a string in quotes with JSON's escapes (a lone surrogate as \u). */
static int
json_quote(
	struct json_writer *writer,
	const struct vm_string *string)
{
	char escape[8];
	uint32_t index;
	uint16_t unit;
	uint16_t next;
	int lone;
	int printed;
	int status;

	/* A result too long is the script's error, before the text grows. */
	status = vm_string_room(writer->realm, writer->out.length, (size_t)string->length + 2U);
	if (status != 0)
		return status;

	/* The opening quote. */
	status = json_text(writer, "\"");
	if (status != 0)
		return status;

	/* Each unit. */
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		escape[0] = '\0';
		if (unit == '"') {
			strcpy(escape, "\\\"");
		} else if (unit == '\\') {
			strcpy(escape, "\\\\");
		} else if (unit == 0x08U) {
			strcpy(escape, "\\b");
		} else if (unit == 0x0CU) {
			strcpy(escape, "\\f");
		} else if (unit == 0x0AU) {
			strcpy(escape, "\\n");
		} else if (unit == 0x0DU) {
			strcpy(escape, "\\r");
		} else if (unit == 0x09U) {
			strcpy(escape, "\\t");
		} else if (unit < 0x20U) {
			printed = snprintf(escape, sizeof(escape), "\\u%04x", unit);
			if (printed < 0)
				return EIO;
		}

		/* A surrogate without its partner. */
		lone = 0;
		if (unit >= 0xD800U && unit <= 0xDBFFU) {
			next = 0;
			if (index + 1U < string->length)
				next = vm_string_at(string, index + 1U);
			if (next < 0xDC00U || next > 0xDFFFU) {
				lone = 1;
			} else {
				status = wb_units_append(&writer->out, &unit, 1);
				if (status != 0)
					return status;

				/* Writes the paired low surrogate after its lead unit succeeds. */
				status = wb_units_append(&writer->out, &next, 1);
				if (status != 0)
					return status;

				/* Both original units have now been consumed. */
				index++;
				continue;
			}
		} else if (unit >= 0xDC00U && unit <= 0xDFFFU) {
			lone = 1;
		}

		/* A lone surrogate's escape. */
		if (lone) {
			printed = snprintf(escape, sizeof(escape), "\\u%04x", unit);
			if (printed < 0)
				return EIO;
		}

		/* The escape, or the unit itself. */
		if (escape[0] != '\0') {
			status = json_text(writer, escape);
			if (status != 0)
				return status;
		} else {
			status = wb_units_append(&writer->out, &unit, 1);
			if (status != 0)
				return status;
		}
	}

	/* The closing quote. */
	status = json_text(writer, "\"");
	if (status != 0)
		return status;

	/* Succeeded: the quoted string and all escapes are written. */
	return 0;
}

/* Writes an object's properties (the property list's, or its own enumerable string keys). */
static int
json_serialize_object(
	struct json_writer *writer,
	vm_value object)
{
	struct wb_vector keys;
	uint32_t attributes;
	size_t mark;
	size_t selected;
	size_t item;
	size_t indent_length;
	uint32_t length;
	uint32_t index;
	vm_value key;
	vm_value name;
	const char *colon;
	int traced;
	int first;
	int found;
	int written;
	int is_index;
	int is_string;
	size_t height;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(writer->realm->heap);
	vm_pin_local(writer->realm->heap, &key);
	vm_pin_local(writer->realm->heap, &name);
	vm_pin_argument(writer->realm->heap, &object);

	/* A cycle is an error. */
	status = json_enter(writer, object);
	if (status != 0)
		return vm_pin_return(writer->realm->heap, height, status);

	/* The keys. */
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(writer->realm->heap, &keys);
	indent_length = writer->indent.length;
	traced = 0;
	status = vm_heap_add_tracer(writer->realm->heap, json_trace_values, &keys);
	if (status != 0)
		goto cleanup;
	traced = 1;
	if (writer->keys != VM_VALUE_UNDEFINED) {
		status = js_builtin_length(writer->realm, writer->keys, &length);
		if (status != 0)
			goto cleanup;

		/* Snapshots each requested replacer property before output starts. */
		for (index = 0; index < length; index++) {
			status = vm_get(writer->realm, writer->keys, vm_value_int32((int32_t)index), &name);
			if (status != 0)
				goto cleanup;

			/* Resolves the replacer name as a native property key. */
			status = vm_to_key(writer->realm, name, &key);
			if (status != 0)
				goto cleanup;

			/* Adds the resolved key to the owned snapshot. */
			status = wb_vector_push(&keys, &key);
			if (status != 0)
				goto cleanup;
		}
	} else {
		status = vm_own_property_keys(writer->realm, vm_object_of(object), &keys);
		if (status != 0)
			goto cleanup;

		/* Snapshot every enumerable string key before the first value getter can change another descriptor. */
		selected = 0;
		for (item = 0; item < keys.count; item++) {
			key = *(vm_value *)wb_vector_at(&keys, item);
			is_index = vm_value_is_int32(key);
			is_string = vm_value_is_string(key);
			if (!is_index && !is_string)
				continue;

			/* Symbols never invoke GetOwnProperty during string-key enumeration. */
			status = vm_get_own_attributes(writer->realm, vm_object_of(object), key, &attributes, &found);
			if (status != 0)
				goto cleanup;
			if (!found)
				continue;
			if ((attributes & VM_PROPERTY_ENUMERABLE) == 0U)
				continue;

			/* Retain unvisited keys until classification ends, then expose only selected names. */
			*(vm_value *)wb_vector_at(&keys, selected) = key;
			selected++;
		}

		/* Publish the complete enumerable-string snapshot before reading any value. */
		keys.count = selected;
	}

	/* Each property with a text: "key": value (a space after the colon when indenting). */
	colon = ":";
	if (writer->gap.length > 0)
		colon = ": ";

	/* Extends indentation by the configured gap. */
	status = wb_units_append(&writer->indent, writer->gap.data, writer->gap.length);
	if (status != 0)
		goto cleanup;

	/* Writes the opening object delimiter. */
	status = json_text(writer, "{");
	if (status != 0)
		goto cleanup;

	/* The first written member omits its leading separator. */
	first = 1;
	for (item = 0; item < keys.count; item++) {
		key = *(vm_value *)wb_vector_at(&keys, item);
		is_index = vm_value_is_int32(key);
		is_string = vm_value_is_string(key);
		if (!is_index && !is_string)
			continue;

		/* Where the member starts, to take it back when it has no text. */
		mark = writer->out.length;
		if (!first)
			status = json_text(writer, ",");
		if (status != 0)
			goto cleanup;

		/* Starts the member at the current indentation. */
		status = json_newline(writer);
		if (status != 0)
			goto cleanup;

		/* Converts the property key to its JSON name. */
		status = json_key_value(writer->realm, key, &name);
		if (status != 0)
			goto cleanup;

		/* Quotes the completed property name. */
		status = json_quote(writer, (struct vm_string *)vm_value_as_cell(name));
		if (status != 0)
			goto cleanup;

		/* Separates the property name from its serialized value. */
		status = json_text(writer, colon);
		if (status != 0)
			goto cleanup;

		/* Serializes the actual holder property. */
		status = json_property(writer, object, key, &written);
		if (status != 0)
			goto cleanup;

		/* Removes speculative key text only when the value has no JSON text. */
		if (!written) {
			writer->out.length = mark;
			continue;
		}

		/* The next member follows a comma. */
		first = 0;
	}

	/* The indentation back, and the end. */
	writer->indent.length = indent_length;
	if (!first) {
		status = json_newline(writer);
		if (status != 0)
			goto cleanup;
	}

	/* Writes the closing object delimiter. */
	status = json_text(writer, "}");
	if (status != 0)
		goto cleanup;

	/* Restores indentation and releases the one key snapshot on either outcome. */
cleanup:
	writer->indent.length = indent_length;
	if (traced)
		vm_heap_remove_tracer(writer->realm->heap, json_trace_values, &keys);
	wb_vector_release(&keys);
	if (status == 0)
		writer->stack.count--;
	if (status != 0)
		return vm_pin_return(writer->realm->heap, height, status);

	/* Succeeded: the object output is closed and its key snapshot released. */
	return vm_pin_return(writer->realm->heap, height, 0);
}

/* Writes an array's elements (a missing text is null). */
static int
json_serialize_array(
	struct json_writer *writer,
	vm_value array)
{
	size_t indent_length;
	uint32_t length;
	uint32_t index;
	int written;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(writer->realm->heap);
	vm_pin_argument(writer->realm->heap, &array);

	/* A cycle is an error. */
	status = json_enter(writer, array);
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Each element on its line. */
	indent_length = writer->indent.length;
	status = js_builtin_length(writer->realm, array, &length);
	if (status != 0)
		goto cleanup;

	/* Extends indentation by the configured gap. */
	status = wb_units_append(&writer->indent, writer->gap.data, writer->gap.length);
	if (status != 0)
		goto cleanup;

	/* Writes the opening array delimiter. */
	status = json_text(writer, "[");
	if (status != 0)
		goto cleanup;

	/* Writes each snapshotted array position in order. */
	for (index = 0; index < length; index++) {
		if (index > 0)
			status = json_text(writer, ",");
		if (status != 0)
			goto cleanup;

		/* Starts the member at the current indentation. */
		status = json_newline(writer);
		if (status != 0)
			goto cleanup;

		/* Serializes the actual holder property. */
		status = json_property(writer, array, vm_value_int32((int32_t)index), &written);
		if (status != 0)
			goto cleanup;

		/* Array positions without JSON text retain their null placeholder. */
		if (!written) {
			status = json_text(writer, "null");
			if (status != 0)
				goto cleanup;
		}
	}

	/* The indentation back, and the end. */
	writer->indent.length = indent_length;
	if (length > 0) {
		status = json_newline(writer);
		if (status != 0)
			goto cleanup;
	}

	/* Writes the closing array delimiter. */
	status = json_text(writer, "]");
	if (status != 0)
		goto cleanup;

	/* Restores caller indentation; only successful objects leave the cycle stack. */
cleanup:
	writer->indent.length = indent_length;
	if (status == 0)
		writer->stack.count--;
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Succeeded: all array positions and its closing delimiter are written. */
	return vm_pin_return(writer->realm->heap, mark, 0);
}

/* Enters an object, throwing a TypeError when it is already being written (a cycle). */
static int
json_enter(
	struct json_writer *writer,
	vm_value object)
{
	vm_value entered;
	size_t index;
	int status;

	/* The objects being written. */
	for (index = 0; index < writer->stack.count; index++) {
		entered = *(vm_value *)wb_vector_at(&writer->stack, index);
		if (vm_same_object(entered, object)) {
			status = vm_throw_type_error(writer->realm, "A circular structure cannot be written as JSON: an object holds itself");
			if (status != 0)
				return status;

			/* Succeeded: the VM accepted the JSON exception report. */
			return 0;
		}
	}

	/* Too deep. */
	if (writer->stack.count >= JSON_DEPTH_MAX) {
		status = vm_throw_range_error(writer->realm, "JSON nested too deeply");
		if (status != 0)
			return status;

		/* Succeeded: the VM accepted the JSON exception report. */
		return 0;
	}

	/* This one too. */
	status = wb_vector_push(&writer->stack, &object);
	if (status != 0)
		return status;

	/* Succeeded: the current object is registered for cycle detection. */
	return 0;
}

/* Appends ASCII text to the output. */
static int
json_text(
	struct json_writer *writer,
	const char *text)
{
	uint16_t unit;
	int status;

	/* Each character. */
	status = 0;
	for (; *text != '\0'; text++) {
		unit = (uint16_t)(unsigned char)*text;
		status = wb_units_append(&writer->out, &unit, 1);
		if (status != 0)
			return status;
	}

	/* Reports whether it was pushed. */
	if (status != 0)
		return status;

	/* Succeeded: all ASCII units are appended. */
	return 0;
}

/* Starts a new line at the current indentation (nothing without a gap). */
static int
json_newline(
	struct json_writer *writer)
{
	int status;

	/* Without a gap, the text stays on one line. */
	if (writer->gap.length == 0)
		return 0;

	/* The line feed and the indentation. */
	status = json_text(writer, "\n");
	if (status != 0)
		return status;

	/* Appends the current indentation to the new line. */
	status = wb_units_append(&writer->out, writer->indent.data, writer->indent.length);
	if (status != 0)
		return status;

	/* Succeeded: the new line and current indentation are appended. */
	return 0;
}

/* Makes the string of a property key (an index as its numeral). */
static int
json_key_value(
	struct vm_realm *realm,
	vm_value key,
	vm_value *value)
{
	struct vm_string *string;
	int is_index;
	int status;

	/* A string is itself; an index its numeral. */
	is_index = vm_value_is_int32(key);
	if (!is_index) {
		*value = key;
		return 0;
	}

	/* An index's numeral. */
	status = vm_to_string(realm, key, &string);
	if (status != 0)
		return status;
	*value = vm_value_cell(string);
	return 0;
}

/* Retain freshly returned list elements while their String or Number conversion runs script. */
static int
json_property_list(
	struct json_writer *writer,
	vm_value replacer)
{
	struct json_property_roots roots;
	size_t mark;
	int status;

	/* Pins the replacer and current converted element across coercion callbacks. */
	mark = vm_pin_enter(writer->realm->heap);
	vm_pin_local(writer->realm->heap, &roots.holder);
	vm_pin_local(writer->realm->heap, &roots.key);
	vm_pin_local(writer->realm->heap, &roots.value);
	vm_pin_local(writer->realm->heap, &roots.method);
	vm_pin_local(writer->realm->heap, &roots.key_value);
	vm_pin_local(writer->realm->heap, &roots.method_key);
	roots.writer = writer;
	roots.holder = replacer;

	/* Release the element frame after success or any abrupt coercion. */
	status = json_property_list_inner(&roots);
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Succeeded: the writer retains the completed deduplicated list. */
	return vm_pin_return(writer->realm->heap, mark, 0);
}

/* Makes the property list from an array replacer (strings and numbers, and their wrappers, each once). */
static int
json_property_list_inner(
	struct json_property_roots *roots)
{
	struct json_writer *writer;
	struct vm_object *object;
	vm_value list;
	struct vm_string *string;
	vm_value key;
	vm_value listed;
	uint32_t length;
	uint32_t index;
	uint32_t other;
	int is_array;
	int is_object;
	int is_string;
	int is_number;
	int duplicate;
	int same;
	size_t mark;
	int status;

	/* Actual array classification follows nested targets and rejects revoked replacers. */
	writer = roots->writer;
	status = vm_is_array(writer->realm, roots->holder, &is_array);
	if (status != 0)
		return status;
	if (!is_array)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(writer->realm->heap);
	vm_pin_local(writer->realm->heap, &list);

	/* Each usable element as a string, once. */
	list = vm_value_cell(vm_array_create(writer->realm->heap, writer->realm->array_prototype));
	if (list == VM_VALUE_EMPTY)
		return vm_pin_return(writer->realm->heap, mark, ENOMEM);

	/* Retains the native property list in the active writer. */
	writer->keys = list;
	status = js_builtin_length(writer->realm, roots->holder, &length);
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Coerces and deduplicates the snapshot of requested indices. */
	for (index = 0; index < length; index++) {
		status = vm_get(writer->realm, roots->holder, vm_value_int32((int32_t)index), &roots->value);
		if (status != 0)
			return vm_pin_return(writer->realm->heap, mark, status);
		is_object = vm_value_is_object(roots->value);
		if (is_object) {
			object = vm_object_of(roots->value);
			if (object->kind != VM_KIND_STRING && object->kind != VM_KIND_NUMBER)
				continue;
		} else {
			is_string = vm_value_is_string(roots->value);
			is_number = vm_value_is_number(roots->value);
			if (!is_string && !is_number)
				continue;
		}

		/* As a string. */
		status = vm_to_string(writer->realm, roots->value, &string);
		if (status != 0)
			return vm_pin_return(writer->realm->heap, mark, status);
		roots->key_value = vm_value_cell(string);

		/* Compare only normalized names while retaining the converted string through definition. */
		duplicate = 0;
		for (other = 0; other < vm_object_now(vm_object_of(list))->length; other++) {
			listed = vm_object_elements(vm_object_now(vm_object_of(list)))[other];
			same = vm_string_equal((struct vm_string *)vm_value_as_cell(listed), string);
			if (same)
				duplicate = 1;
		}

		/* A name listed already is skipped. */
		if (duplicate)
			continue;
		key = vm_value_cell(string);
		status = vm_object_define(writer->realm->heap, vm_object_of(list), vm_value_int32((int32_t)vm_object_now(vm_object_of(list))->length), key, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(writer->realm->heap, mark, status);
	}

	/* Reports whether the list was made. */
	if (status != 0)
		return vm_pin_return(writer->realm->heap, mark, status);

	/* Succeeded: the deduplicated property list is retained in the writer. */
	return vm_pin_return(writer->realm->heap, mark, 0);
}

/* Makes the gap from the space argument: up to 10 spaces for a number, the first 10 units of a string. */
static int
json_space(
	struct json_writer *writer,
	vm_value space)
{
	struct vm_object *object;
	struct vm_string *string;
	double number;
	uint32_t index;
	uint16_t unit;
	int is_object;
	int is_number;
	int is_string;
	int status;

	/* A wrapper stands for its primitive. */
	is_object = vm_value_is_object(space);
	if (is_object) {
		object = vm_object_of(space);
		if (object->kind == VM_KIND_NUMBER) {
			status = vm_to_number(writer->realm, space, &number);
			if (status != 0)
				return status;
			space = vm_value_number(number);
		} else if (vm_object_now(object)->kind == VM_KIND_STRING) {
			status = vm_to_string(writer->realm, space, &string);
			if (status != 0)
				return status;
			space = vm_value_cell(string);
		}
	}

	/* A number: that many spaces (at most 10). */
	is_number = vm_value_is_number(space);
	if (is_number) {
		status = js_builtin_integer(writer->realm, space, &number);
		if (status != 0)
			return status;
		if (number > 10.0)
			number = 10.0;
		unit = ' ';
		for (index = 0; (double)index < number; index++) {
			status = wb_units_append(&writer->gap, &unit, 1);
			if (status != 0)
				return status;
		}

		/* The spaces. */
		return 0;
	}

	/* A string: its first 10 units. */
	is_string = vm_value_is_string(space);
	if (is_string) {
		string = (struct vm_string *)vm_value_as_cell(space);
		for (index = 0; index < string->length && index < 10U; index++) {
			unit = vm_string_at(string, index);
			status = wb_units_append(&writer->gap, &unit, 1);
			if (status != 0)
				return status;
		}
	}

	/* Anything else: no gap. */
	return 0;
}
