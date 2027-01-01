/*
 * Checks the table-driven conversion of a script's values
 * (bind/webgpu-dictionary.h), linked with the Linux host engine's objects.
 * One set of tables has every type of member, a nested dictionary, a
 * sequence of sequences, records and two levels of inheritance; read() reads
 * its argument by them and answers what the struct holds as one line, and
 * readValue() reads one value by one row, also by the custom rows of
 * bind/webgpu-value.c.  Each expected line is worked out from WebIDL's
 * conversions.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "vm/vm.h"
#include "vm/gc.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"
#include "bind/webgpu-internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest script of a case. */
#define SCRIPT_MAX	4096

/* A custom member: the object it accepted, kept by its number. */
struct test_thing {
	uint32_t number;
};

/* A custom element with a size of its own (the row's inner). */
struct test_color {
	double red;
	double twice;
};

/* The dictionaries of the test: a base, one that inherits it, and one that inherits that. */
struct test_base {
	struct gpu_text label;
};

struct test_object {
	struct test_base base;
	uint8_t flag;
};

struct test_inner {
	uint32_t x;
	uint8_t has_y;
	int32_t y;
};

struct test_primitive {
	float scale;
	uint32_t topology;
};

struct test_target {
	uint32_t format;
	uint8_t given;
};

struct test_descriptor {
	struct test_object object;
	struct gpu_sequence blends;
	struct gpu_sequence constants;
	uint32_t count;
	struct test_thing *custom;
	double depth;
	uint32_t kind;
	struct gpu_sequence limits;
	float lod_max;
	uint8_t has_nested;
	struct test_inner nested;
	struct gpu_sequence offsets;
	struct test_primitive primitive;
	struct gpu_sequence shapes;
	uint64_t size;
	struct gpu_sequence slots;
	struct gpu_sequence targets;
};

/* One value of readValue's rows. */
union test_value {
	uint8_t boolean;
	uint32_t u32;
	int32_t i32;
	uint64_t u64;
	float real;
	double number;
	struct gpu_text text;
	struct gpu_sequence sequence;
	struct webgpu_extent extent;
	double color[4];
};

static int test_thing_read(struct gpu_reading *reading, vm_value value, void *place);
static int test_color_read(struct gpu_reading *reading, vm_value value, void *place);

static const struct gpu_name kind_names[] = { { "alpha", 1U }, { "beta", 2U }, { NULL, 0U } };
static const struct gpu_name topology_names[] = { { "list", 4U }, { "strip", 5U }, { NULL, 0U } };
static const struct gpu_name format_names[] = { { "bgra", 1U }, { "rgba", 2U }, { NULL, 0U } };

static const struct gpu_member base_members[] = {
	{ "label", GPU_MEMBER_TEXT, 0, 0, offsetof(struct test_base, label), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};
static const struct gpu_dictionary base_dictionary = { "TestBase", base_members, sizeof(struct test_base), NULL };

static const struct gpu_member object_members[] = {
	{ "flag", GPU_MEMBER_BOOLEAN, 0, 0, offsetof(struct test_object, flag), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};
static const struct gpu_dictionary object_dictionary = { "TestObject", object_members, sizeof(struct test_object), &base_dictionary };

static const struct gpu_member inner_members[] = {
	{ "x", GPU_MEMBER_U32, 1, 0, offsetof(struct test_inner, x), 0, 0U, NULL, NULL, NULL, NULL },
	{ "y", GPU_MEMBER_I32, 0, 0, offsetof(struct test_inner, y), offsetof(struct test_inner, has_y), 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};
static const struct gpu_dictionary inner_dictionary = { "TestInner", inner_members, sizeof(struct test_inner), NULL };

static const struct gpu_member primitive_members[] = {
	{ "scale", GPU_MEMBER_FLOAT, 0, 0, offsetof(struct test_primitive, scale), 0, 1U, NULL, NULL, NULL, NULL },
	{ "topology", GPU_MEMBER_ENUM, 0, 0, offsetof(struct test_primitive, topology), 0, 4U, topology_names, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};
static const struct gpu_dictionary primitive_dictionary = { "TestPrimitive", primitive_members, sizeof(struct test_primitive), NULL };

static const struct gpu_member target_members[] = {
	{ "format", GPU_MEMBER_ENUM, 1, 0, offsetof(struct test_target, format), 0, 0U, format_names, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};
static const struct gpu_dictionary target_dictionary = { "TestTarget", target_members, sizeof(struct test_target), NULL };

/* The size of a color element, which the custom row says by its inner. */
static const struct gpu_dictionary color_size = { "TestColor", NULL, sizeof(struct test_color), NULL };

static const struct gpu_member color_element = { NULL, GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, &color_size, NULL, test_color_read };
static const struct gpu_member double_element = { NULL, GPU_MEMBER_DOUBLE, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member limit_element = { NULL, GPU_MEMBER_U64, 0, 1, 0, 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member u32_element = { NULL, GPU_MEMBER_U32, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member shape_element = { NULL, GPU_MEMBER_SEQUENCE, 0, 0, 0, 0, 0U, NULL, NULL, &u32_element, NULL };
static const struct gpu_member slot_element = { NULL, GPU_MEMBER_CUSTOM, 0, 1, 0, 0, 0U, NULL, NULL, NULL, test_thing_read };
static const struct gpu_member target_element = { NULL, GPU_MEMBER_DICTIONARY, 0, 1, 0, offsetof(struct test_target, given), 0U, NULL, &target_dictionary, NULL, NULL };

#define AT(member)	offsetof(struct test_descriptor, member)

static const struct gpu_member descriptor_members[] = {
	{ "blends", GPU_MEMBER_SEQUENCE, 0, 0, AT(blends), 0, 0U, NULL, NULL, &color_element, NULL },
	{ "constants", GPU_MEMBER_RECORD, 0, 0, AT(constants), 0, 0U, NULL, NULL, &double_element, NULL },
	{ "count", GPU_MEMBER_U32, 1, 0, AT(count), 0, 0U, NULL, NULL, NULL, NULL },
	{ "custom", GPU_MEMBER_CUSTOM, 0, 0, AT(custom), 0, 0U, NULL, NULL, NULL, test_thing_read },
	{ "depth", GPU_MEMBER_DOUBLE, 0, 0, AT(depth), 0, 0U, NULL, NULL, NULL, NULL },
	{ "kind", GPU_MEMBER_ENUM, 0, 0, AT(kind), 0, 1U, kind_names, NULL, NULL, NULL },
	{ "limits", GPU_MEMBER_RECORD, 0, 0, AT(limits), 0, 0U, NULL, NULL, &limit_element, NULL },
	{ "lodMax", GPU_MEMBER_FLOAT, 0, 0, AT(lod_max), 0, 32U, NULL, NULL, NULL, NULL },
	{ "nested", GPU_MEMBER_DICTIONARY, 0, 0, AT(nested), AT(has_nested), 0U, NULL, &inner_dictionary, NULL, NULL },
	{ "offsets", GPU_MEMBER_SEQUENCE, 0, 0, AT(offsets), 0, 0U, NULL, NULL, &u32_element, NULL },
	{ "primitive", GPU_MEMBER_DICTIONARY, 0, 0, AT(primitive), 0, 0U, NULL, &primitive_dictionary, NULL, NULL },
	{ "shapes", GPU_MEMBER_SEQUENCE, 0, 0, AT(shapes), 0, 0U, NULL, NULL, &shape_element, NULL },
	{ "size", GPU_MEMBER_U64, 0, 0, AT(size), 0, 7U, NULL, NULL, NULL, NULL },
	{ "slots", GPU_MEMBER_SEQUENCE, 0, 0, AT(slots), 0, 0U, NULL, NULL, &slot_element, NULL },
	{ "targets", GPU_MEMBER_SEQUENCE, 0, 0, AT(targets), 0, 0U, NULL, NULL, &target_element, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};
static const struct gpu_dictionary descriptor_dictionary = { "TestDescriptor", descriptor_members, sizeof(struct test_descriptor), &object_dictionary };

/* readValue's rows, chosen by their names' index in value_kinds. */
static const struct gpu_member value_rows[] = {
	{ "value", GPU_MEMBER_U32, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_I32, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_U64, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_FLOAT, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_DOUBLE, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 1U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_ENUM, 0, 0, 0, 0, 0U, kind_names, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_TEXT, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_U32, 0, 1, 0, 0, 99U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_U32, 1, 0, 0, 0, 0U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_U64, 0, 0, 0, 0, 7U, NULL, NULL, NULL, NULL },
	{ "value", GPU_MEMBER_SEQUENCE, 0, 0, 0, 0, 0U, NULL, NULL, &u32_element, NULL },
	{ "value", GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, NULL, NULL, gpu_read_extent },
	{ "value", GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, NULL, NULL, gpu_read_origin },
	{ "value", GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, NULL, NULL, gpu_read_origin2 },
	{ "value", GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, NULL, NULL, gpu_read_color },
	{ "value", GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, NULL, NULL, gpu_read_format }
};
static const char *const value_kinds[] = { "u32", "i32", "u64", "float", "double", "boolean", "enum", "text", "maybe", "needed", "offset", "count",
	"extent", "origin", "origin2", "color", "format" };

/* The checks that failed. */
static unsigned failures;

static void check(int ok, const char *what);
static void need(int ok, const char *what);
static void open_realm(struct vm_heap **heap, struct vm_realm **realm);
static void run(struct vm_heap *heap, struct vm_realm *realm, const char *source);
static void says(struct vm_heap *heap, struct vm_realm *realm, const char *source, const char *expected, const char *what);
static int native_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int native_read_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int native_collect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int describe(struct gpu_reading *reading, const struct test_descriptor *descriptor, struct wb_buffer *out);
static int describe_thing(struct gpu_reading *reading, const struct test_thing *thing, struct wb_buffer *out);
static void describe_text(const struct gpu_text *text, struct wb_buffer *out);
static void describe_record(const struct gpu_sequence *record, int whole, struct wb_buffer *out);
static void describe_numbers(const struct gpu_sequence *sequence, struct wb_buffer *out);
static void append(struct wb_buffer *out, const char *format, ...) PORTABLE_PRINTF(2, 3);
static int answer(struct vm_realm *realm, const struct wb_buffer *out, vm_value *result);
static void case_values(void);
static void case_unions(void);
static void case_dictionary(void);
static void case_sequences(void);
static void case_records(void);
static void case_held(void);
static void case_reading(void);

/*
 * Runs every case.
 */
int
main(
	void)
{
	case_values();
	case_unions();
	case_dictionary();
	case_sequences();
	case_records();
	case_held();
	case_reading();

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("%u checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Prints one check and counts a failure. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Ends the test where it cannot go on. */
static void
need(
	int ok,
	const char *what)
{
	if (!ok) {
		printf("FAIL cannot %s\n", what);
		exit(1);
	}
}

/* Makes a heap and a realm with the builtins, the test's natives and helpers. */
static void
open_realm(
	struct vm_heap **heap,
	struct vm_realm **realm)
{
	int error;

	error = vm_heap_create(heap, 0U);
	need(error == 0, "make a heap");
	vm_heap_set_stack_base(*heap, PORTABLE_FRAME_ADDRESS());
	error = vm_realm_create(*heap, realm);
	need(error == 0, "make a realm");
	error = js_install_builtins(*realm);
	need(error == 0, "install the builtins");
	error = js_builtin_method(*realm, (*realm)->global, "read", 1, native_read);
	need(error == 0, "define read");
	error = js_builtin_method(*realm, (*realm)->global, "readValue", 2, native_read_value);
	need(error == 0, "define readValue");
	error = js_builtin_method(*realm, (*realm)->global, "gc", 0, native_collect);
	need(error == 0, "define gc");
	vm_heap_set_stack_base(*heap, NULL);

	/* t() answers a call's result or the error it threw; thing() makes an accepted object. */
	run(*heap, *realm,
	    "function t(f) { try { return String(f()); } catch (e) { return e.name + ': ' + e.message; } }\n"
	    "function thing(n) { return { tag: n }; }\n"
	    "function one(o) { o.count = 1; return read(o); }\n"
	    "'ready'");
}

/* Runs a script that must complete. */
static void
run(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *source)
{
	static uint16_t units[SCRIPT_MAX];
	struct js_syntax_error syntax;
	vm_value result;
	size_t length;
	size_t index;
	int status;

	length = strlen(source);
	need(length <= SCRIPT_MAX, "hold the script");
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)source[index];
	(void)vm_heap_task_begin(heap);
	status = js_run_script(realm, units, length, 0, &result, &syntax);
	vm_heap_task_end(heap);
	need(status == 0, "run a script");
}

/* Runs a script and checks its completion is the string expected; a different one is printed. */
static void
says(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *source,
	const char *expected,
	const char *what)
{
	static uint16_t units[SCRIPT_MAX];
	struct js_syntax_error syntax;
	struct wb_buffer text;
	vm_value result;
	size_t length;
	size_t index;
	int status;
	int matches;
	int is_string;
	int error;

	length = strlen(source);
	need(length <= SCRIPT_MAX, "hold the script");
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)source[index];
	(void)vm_heap_task_begin(heap);
	status = js_run_script(realm, units, length, 0, &result, &syntax);
	vm_heap_task_end(heap);
	is_string = status == 0 && vm_value_is_string(result);
	if (!is_string) {
		printf("     script status %d\n", status);
		check(0, what);
		return;
	}
	matches = vm_string_equal_ascii((struct vm_string *)vm_value_as_cell(result), expected);
	if (!matches) {
		wb_buffer_init(&text);
		error = vm_string_to_utf8((struct vm_string *)vm_value_as_cell(result), &text);
		if (error == 0)
			printf("     answered \"%s\"\n     expected \"%s\"\n", wb_buffer_string(&text), expected);
		wb_buffer_release(&text);
	}
	check(matches, what);
}

/* read(value): reads a TestDescriptor and answers what it holds. */
static int
native_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_reading reading;
	struct test_descriptor descriptor;
	struct wb_buffer out;
	int status;

	UNUSED_PARAMETER(this_value);

	wb_buffer_init(&out);
	gpu_reading_begin(&reading, realm, "read");
	status = gpu_reading_dictionary(&reading, &descriptor_dictionary, js_argument(args, count, 0), &descriptor);
	if (status == 0)
		status = describe(&reading, &descriptor, &out);
	if (status == 0)
		status = answer(realm, &out, result);
	gpu_reading_end(&reading);
	wb_buffer_release(&out);
	return status;
}

/* readValue(kind, value): reads one argument by the row of the kind. */
static int
native_read_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_reading reading;
	union test_value value;
	struct vm_string *kind;
	struct wb_buffer out;
	size_t index;
	int equal;
	int status;

	UNUSED_PARAMETER(this_value);

	kind = NULL;
	status = vm_to_string(realm, js_argument(args, count, 0), &kind);
	need(status == 0 && kind != NULL, "read the kind");
	for (index = 0; index < sizeof(value_kinds) / sizeof(value_kinds[0]); index++) {
		equal = vm_string_equal_ascii(kind, value_kinds[index]);
		if (equal)
			break;
	}
	need(index < sizeof(value_kinds) / sizeof(value_kinds[0]), "find the kind");

	memset(&value, 0, sizeof(value));
	wb_buffer_init(&out);
	gpu_reading_begin(&reading, realm, "readValue");
	status = gpu_reading_value(&reading, &value_rows[index], js_argument(args, count, 1), &value);
	if (status == 0) {
		switch (value_rows[index].type) {
		case GPU_MEMBER_U32:
		case GPU_MEMBER_ENUM:
			append(&out, "%lu", (unsigned long)value.u32);
			break;
		case GPU_MEMBER_I32:
			append(&out, "%ld", (long)value.i32);
			break;
		case GPU_MEMBER_U64:
			append(&out, "%llu", (unsigned long long)value.u64);
			break;
		case GPU_MEMBER_FLOAT:
			append(&out, "%.9g", (double)value.real);
			break;
		case GPU_MEMBER_DOUBLE:
			append(&out, "%.17g", value.number);
			break;
		case GPU_MEMBER_BOOLEAN:
			append(&out, "%u", (unsigned)value.boolean);
			break;
		case GPU_MEMBER_TEXT:
			describe_text(&value.text, &out);
			break;
		case GPU_MEMBER_CUSTOM:
			if (value_rows[index].custom == gpu_read_color)
				append(&out, "%g/%g/%g/%g", value.color[0], value.color[1], value.color[2], value.color[3]);
			else if (value_rows[index].custom == gpu_read_format)
				append(&out, "%lu", (unsigned long)value.u32);
			else
				append(&out, "%lu/%lu/%lu", (unsigned long)value.extent.width, (unsigned long)value.extent.height, (unsigned long)value.extent.layers);
			break;
		default:
			append(&out, "%lu", (unsigned long)value.sequence.count);
			break;
		}
		status = answer(realm, &out, result);
	}
	gpu_reading_end(&reading);
	wb_buffer_release(&out);
	return status;
}

/* gc(): collects, and makes enough young objects for copies to run. */
static int
native_collect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	vm_heap_collect(realm->heap);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Writes what a descriptor holds as one line. */
static int
describe(
	struct gpu_reading *reading,
	const struct test_descriptor *descriptor,
	struct wb_buffer *out)
{
	const struct test_color *colors;
	const struct gpu_sequence *shapes;
	struct test_thing *const *slots;
	const struct test_target *targets;
	uint32_t index;
	int status;

	append(out, "label=");
	describe_text(&descriptor->object.base.label, out);
	append(out, " flag=%u blends=[", (unsigned)descriptor->object.flag);
	colors = descriptor->blends.items;
	for (index = 0; index < descriptor->blends.count; index++)
		append(out, "%s%g/%g", index == 0U ? "" : ",", colors[index].red, colors[index].twice);
	append(out, "] constants=");
	describe_record(&descriptor->constants, 0, out);
	append(out, " count=%lu custom=", (unsigned long)descriptor->count);
	status = describe_thing(reading, descriptor->custom, out);
	if (status != 0)
		return status;
	append(out, " depth=%g kind=%lu limits=", descriptor->depth, (unsigned long)descriptor->kind);
	describe_record(&descriptor->limits, 1, out);
	append(out, " lodMax=%g nested=", (double)descriptor->lod_max);
	if (descriptor->has_nested)
		append(out, "%lu/%ld/%u", (unsigned long)descriptor->nested.x, (long)descriptor->nested.y, (unsigned)descriptor->nested.has_y);
	else
		append(out, "-");
	append(out, " offsets=");
	describe_numbers(&descriptor->offsets, out);
	append(out, " primitive=%lu/%g shapes=[", (unsigned long)descriptor->primitive.topology, (double)descriptor->primitive.scale);
	shapes = descriptor->shapes.items;
	for (index = 0; index < descriptor->shapes.count; index++) {
		if (index != 0U)
			append(out, ",");
		describe_numbers(&shapes[index], out);
	}
	append(out, "] size=%llu slots=[", (unsigned long long)descriptor->size);
	slots = descriptor->slots.items;
	for (index = 0; index < descriptor->slots.count; index++) {
		if (index != 0U)
			append(out, ",");
		status = describe_thing(reading, slots[index], out);
		if (status != 0)
			return status;
	}
	append(out, "] targets=[");
	targets = descriptor->targets.items;
	for (index = 0; index < descriptor->targets.count; index++) {
		if (index != 0U)
			append(out, ",");
		if (targets[index].given)
			append(out, "%lu", (unsigned long)targets[index].format);
		else
			append(out, "-");
	}
	append(out, "]");
	return 0;
}

/* Writes the tag of a kept object, read from the object where it is now; "-" for none. */
static int
describe_thing(
	struct gpu_reading *reading,
	const struct test_thing *thing,
	struct wb_buffer *out)
{
	struct vm_heap *heap;
	vm_value object;
	vm_value tag;
	vm_value key;
	double number;
	size_t mark;
	int status;

	if (thing == NULL) {
		append(out, "-");
		return 0;
	}
	heap = reading->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &object);
	vm_pin_local(heap, &tag);
	object = gpu_reading_kept(reading, thing->number);
	key = vm_key_from_ascii(heap, "tag");
	status = vm_get(reading->realm, object, key, &tag);
	if (status == 0)
		status = vm_to_number(reading->realm, tag, &number);
	if (status == 0)
		append(out, "%g", number);
	return vm_pin_return(heap, mark, status);
}

/* Writes a text as its length and its bytes, those not printable ASCII as \xNN. */
static void
describe_text(
	const struct gpu_text *text,
	struct wb_buffer *out)
{
	unsigned char byte;
	size_t index;

	append(out, "%lu:", (unsigned long)text->length);
	for (index = 0; index < text->length; index++) {
		byte = (unsigned char)text->bytes[index];
		if (byte >= 0x20U && byte < 0x7fU)
			append(out, "%c", byte);
		else
			append(out, "\\x%02x", byte);
	}

	/* A text read has a NUL after its length. */
	if (text->bytes != NULL && text->bytes[text->length] != '\0')
		append(out, "?");
}

/* Writes a record as its keys and values. */
static void
describe_record(
	const struct gpu_sequence *record,
	int whole,
	struct wb_buffer *out)
{
	const struct gpu_entry *entries;
	uint32_t index;
	size_t at;
	unsigned char byte;

	entries = record->items;
	append(out, "{");
	for (index = 0; index < record->count; index++) {
		if (index != 0U)
			append(out, ",");
		for (at = 0; at < entries[index].key.length; at++) {
			byte = (unsigned char)entries[index].key.bytes[at];
			if (byte >= 0x20U && byte < 0x7fU)
				append(out, "%c", byte);
			else
				append(out, "\\x%02x", byte);
		}
		if (entries[index].value == NULL)
			append(out, ":-");
		else if (whole)
			append(out, ":%llu", (unsigned long long)*(const uint64_t *)entries[index].value);
		else
			append(out, ":%g", *(const double *)entries[index].value);
	}
	append(out, "}");
}

/* Writes a sequence of u32. */
static void
describe_numbers(
	const struct gpu_sequence *sequence,
	struct wb_buffer *out)
{
	const uint32_t *numbers;
	uint32_t index;

	numbers = sequence->items;
	append(out, "[");
	for (index = 0; index < sequence->count; index++)
		append(out, "%s%lu", index == 0U ? "" : ",", (unsigned long)numbers[index]);
	append(out, "]");
}

/* Appends formatted text. */
static void
append(
	struct wb_buffer *out,
	const char *format,
	...)
{
	char text[256];
	va_list arguments;
	int length;
	int error;

	va_start(arguments, format);
	length = vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	need(length >= 0 && (size_t)length < sizeof(text), "format a field");
	error = wb_buffer_append(out, text, (size_t)length);
	need(error == 0, "grow the line");
}

/* Gives a line as a script's string. */
static int
answer(
	struct vm_realm *realm,
	const struct wb_buffer *out,
	vm_value *result)
{
	struct vm_string *string;

	string = vm_string_from_utf8(realm->heap, wb_buffer_string(out), out->length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/* Accepts an object with a tag, keeps it, and writes where it is kept. */
static int
test_thing_read(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct test_thing *thing;
	struct vm_heap *heap;
	vm_value tag;
	vm_value key;
	size_t mark;
	int is_object;
	int status;

	is_object = vm_value_is_object(value);
	if (!is_object)
		return gpu_reading_refuse(reading, "is not a TestThing");
	heap = reading->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &value);
	vm_pin_local(heap, &tag);
	key = vm_key_from_ascii(heap, "tag");
	status = vm_get(reading->realm, value, key, &tag);
	if (status == 0 && tag == VM_VALUE_UNDEFINED)
		status = gpu_reading_refuse(reading, "is not a TestThing");
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	thing = gpu_reading_memory(reading, sizeof(*thing));
	if (thing == NULL)
		return vm_pin_return(heap, mark, ENOMEM);
	status = gpu_reading_keep(reading, value, &thing->number);
	if (status == 0)
		*(struct test_thing **)place = thing;
	return vm_pin_return(heap, mark, status);
}

/* Reads a number into a color and its double, the custom element of a size of its own. */
static int
test_color_read(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct test_color *color;
	double number;
	int status;

	status = vm_to_number(reading->realm, value, &number);
	if (status != 0)
		return status;
	color = place;
	color->red = number;
	color->twice = number * 2.0;
	return 0;
}

/* The numbers, strings and enumerations of one argument. */
static void
case_values(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;

	open_realm(&heap, &realm);

	/* [EnforceRange] unsigned long: truncated toward zero, refused outside 0..2^32-1. */
	says(heap, realm, "[-0.5, 4294967295, 1.9, '12', null, true].map(v => readValue('u32', v)).join()", "0,4294967295,1,12,0,1", "u32: the values in range");
	says(heap, realm, "t(() => readValue('u32', -1))", "TypeError: readValue: value is out of range.", "u32: -1");
	says(heap, realm, "t(() => readValue('u32', 4294967296))", "TypeError: readValue: value is out of range.", "u32: 2^32");
	says(heap, realm, "t(() => readValue('u32', NaN))", "TypeError: readValue: value is not a finite number.", "u32: NaN");
	says(heap, realm, "t(() => readValue('u32', -Infinity))", "TypeError: readValue: value is not a finite number.", "u32: -Infinity");
	says(heap, realm, "t(() => readValue('u32', 5n)).split(':')[0]", "TypeError", "u32: a BigInt");
	says(heap, realm, "t(() => readValue('u32', Symbol())).split(':')[0]", "TypeError", "u32: a Symbol");
	says(heap, realm, "t(() => readValue('u32', { valueOf() { throw new RangeError('mine'); } }))", "RangeError: mine", "u32: valueOf's throw is the page's");

	/* [EnforceRange] long and unsigned long long. */
	says(heap, realm, "[-2147483648, 2147483647, -1.9].map(v => readValue('i32', v)).join()", "-2147483648,2147483647,-1", "i32: the values in range");
	says(heap, realm, "t(() => readValue('i32', -2147483649))", "TypeError: readValue: value is out of range.", "i32: below");
	says(heap, realm, "t(() => readValue('i32', 2147483648))", "TypeError: readValue: value is out of range.", "i32: above");
	says(heap, realm, "[9007199254740991, -0.5].map(v => readValue('u64', v)).join()", "9007199254740991,0", "u64: the values in range");
	says(heap, realm, "t(() => readValue('u64', 9007199254740992))", "TypeError: readValue: value is out of range.", "u64: 2^53");

	/* float: finite, and finite once rounded to 32 bits (2^128 - 2^103 rounds to 2^128). */
	says(heap, realm, "[1.5, 0.1, 3.4028235677973362e38].map(v => readValue('float', v)).join()", "1.5,0.100000001,3.40282347e+38", "float: rounded to 32 bits");
	says(heap, realm, "t(() => readValue('float', 3.4028235677973366e38))", "TypeError: readValue: value is out of the range of a float.", "float: halfway to 2^128");
	says(heap, realm, "t(() => readValue('float', -1e39))", "TypeError: readValue: value is out of the range of a float.", "float: far past");
	says(heap, realm, "t(() => readValue('float', Infinity))", "TypeError: readValue: value is not a finite number.", "float: Infinity");
	says(heap, realm, "readValue('double', 1e308)", "1e+308", "double: a large number");
	says(heap, realm, "t(() => readValue('double', NaN))", "TypeError: readValue: value is not a finite number.", "double: NaN");

	/* boolean never throws; undefined takes the row's default of 1. */
	says(heap, realm, "['', '0', {}, null, 0, undefined].map(v => readValue('boolean', v)).join()", "0,1,1,0,0,1", "boolean: ToBoolean and the default");

	/* enum: ToString, exact case. */
	says(heap, realm, "[ 'alpha', 'beta', { toString() { return 'beta'; } } ].map(v => readValue('enum', v)).join()", "1,2,2", "enum: the names");
	says(heap, realm, "t(() => readValue('enum', 'Alpha'))", "TypeError: readValue: value is not one of its values.", "enum: another case");
	says(heap, realm, "t(() => readValue('enum', null))", "TypeError: readValue: value is not one of its values.", "enum: null is 'null'");
	says(heap, realm, "t(() => readValue('enum', Symbol())).split(':')[0]", "TypeError", "enum: a Symbol");

	/* USVString: a lone surrogate is U+FFFD, a pair and a NUL stay. */
	says(heap, realm, "readValue('text', 'a\\ud800b')", "5:a\\xef\\xbf\\xbdb", "text: a lone surrogate");
	says(heap, realm, "readValue('text', '\\ud83d\\ude00')", "4:\\xf0\\x9f\\x98\\x80", "text: a surrogate pair");
	says(heap, realm, "readValue('text', 'a\\u0000b')", "3:a\\x00b", "text: a NUL inside");
	says(heap, realm, "[42, null].map(v => readValue('text', v)).join()", "2:42,4:null", "text: ToString");

	/* An argument's row: undefined leaves it out, null too where it is nullable. */
	says(heap, realm, "[null, undefined, 3].map(v => readValue('maybe', v)).join()", "99,99,3", "value: a nullable row");
	says(heap, realm, "t(() => readValue('needed', undefined))", "TypeError: readValue: value is required.", "value: a required row");
	says(heap, realm, "readValue('needed', null)", "0", "value: null of a row that is not nullable converts");
	says(heap, realm, "[undefined, 3].map(v => readValue('offset', v)).join()", "7,3", "value: the default of a row");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* The custom rows of bind/webgpu-value.c: a size, an origin and a color as a sequence or a dictionary, and a format's name. */
static void
case_unions(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;

	open_realm(&heap, &realm);

	/* GPUExtent3D: one to three sizes, the missing ones 1; the dictionary's width is required. */
	says(heap, realm, "[[5], [5, 6], [5, 6, 7], new Set([8, 9]), [1.9]].map(v => readValue('extent', v)).join()", "5/1/1,5/6/1,5/6/7,8/9/1,1/1/1", "extent: sequences");
	says(heap, realm, "[{ width: 2 }, { width: 2, height: 3, depthOrArrayLayers: 4 }, undefined].map(v => readValue('extent', v)).join()", "2/1/1,2/3/4,0/0/0", "extent: dictionaries, and left out");
	says(heap, realm, "t(() => readValue('extent', []))", "TypeError: readValue: value does not have 1 to 3 elements.", "extent: no size");
	says(heap, realm, "t(() => readValue('extent', [1, 2, 3, 4]))", "TypeError: readValue: value does not have 1 to 3 elements.", "extent: four sizes");
	says(heap, realm, "t(() => readValue('extent', [-1]))", "TypeError: readValue: value is out of range.", "extent: a negative size");
	says(heap, realm, "t(() => readValue('extent', {}))", "TypeError: readValue: GPUExtent3DDict.width is required.", "extent: no width");
	says(heap, realm, "t(() => readValue('extent', null))", "TypeError: readValue: GPUExtent3DDict.width is required.", "extent: null is the empty dictionary");
	says(heap, realm, "t(() => readValue('extent', 5))", "TypeError: readValue: value is not an object.", "extent: a number");
	says(heap, realm, "t(() => readValue('extent', 'abc'))", "TypeError: readValue: value is not an object.", "extent: a string");
	says(heap, realm, "var order = []; var seen = {}; for (const n of ['width', 'height', 'depthOrArrayLayers']) Object.defineProperty(seen, n, { get() { order.push(n); return 1; } }); readValue('extent', seen); order.join()", "depthOrArrayLayers,height,width", "extent: the order the members are read");
	says(heap, realm, "t(() => readValue('extent', { [Symbol.iterator]() { throw new RangeError('mine'); } }))", "RangeError: mine", "extent: the iterator's throw is the page's");

	/* GPUOrigin3D and GPUOrigin2D: what is left out is 0. */
	says(heap, realm, "[[], [1, 2, 3], {}, { z: 3 }, null].map(v => readValue('origin', v)).join()", "0/0/0,1/2/3,0/0/0,0/0/3,0/0/0", "origin: sequences and dictionaries");
	says(heap, realm, "t(() => readValue('origin', [1, 2, 3, 4]))", "TypeError: readValue: value has more than 3 elements.", "origin: four");
	says(heap, realm, "[[1, 2], { x: 4 }].map(v => readValue('origin2', v)).join()", "1/2/0,4/0/0", "origin2: two at the most");
	says(heap, realm, "t(() => readValue('origin2', [1, 2, 3]))", "TypeError: readValue: value has more than 2 elements.", "origin2: three");

	/* GPUColor: four channels, each finite. */
	says(heap, realm, "[[1, 2, 3, 4], { r: 1, g: 0.5, b: 0, a: 1 }].map(v => readValue('color', v)).join()", "1/2/3/4,1/0.5/0/1", "color: a sequence and a dictionary");
	says(heap, realm, "t(() => readValue('color', [1, 2, 3]))", "TypeError: readValue: value does not have 4 elements.", "color: three");
	says(heap, realm, "t(() => readValue('color', { r: 1, g: 2, b: 3 }))", "TypeError: readValue: GPUColorDict.a is required.", "color: no alpha");
	says(heap, realm, "t(() => readValue('color', [1, 2, 3, Infinity]))", "TypeError: readValue: value is not a finite number.", "color: Infinity");

	/* GPUTextureFormat: rgba8unorm is the tenth of the layer's formats, none being the first. */
	says(heap, realm, "readValue('format', 'rgba8unorm')", "9", "format: a name");
	says(heap, realm, "t(() => readValue('format', 'xyz'))", "TypeError: readValue: value is not a texture format this device has.", "format: an unknown name");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* The whole dictionary, its defaults, its order and its refusals. */
static void
case_dictionary(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;

	open_realm(&heap, &realm);

	/* What was left out holds its default; a member "= {}" holds its own members' defaults. */
	says(heap, realm, "read({ count: 1 })",
	     "label=0: flag=0 blends=[] constants={} count=1 custom=- depth=0 kind=1 limits={} lodMax=32 nested=- offsets=[] primitive=4/1 shapes=[] size=7 slots=[] targets=[]",
	     "dictionary: the defaults");

	/* Every type, given. */
	says(heap, realm,
	     "read({ label: 'a\\u0000b', flag: 1, blends: [1.5, '2'], constants: { b: 1.5, a: -2 }, count: '12', custom: thing(7), depth: -0.25, kind: 'beta',"
	     " limits: { m: undefined, n: 9007199254740991 }, lodMax: 1.5, nested: { x: 3, y: -4 }, offsets: [-0.5, 4294967295, 1.9, null],"
	     " primitive: { topology: 'strip', scale: 2 }, shapes: [[1, 2], [], [3]], size: 0, slots: [null, thing(9), undefined],"
	     " targets: [null, { format: 'rgba' }, undefined] })",
	     "label=3:a\\x00b flag=1 blends=[1.5/3,2/4] constants={b:1.5,a:-2} count=12 custom=7 depth=-0.25 kind=2 limits={m:-,n:9007199254740991} lodMax=1.5 nested=3/-4/1"
	     " offsets=[0,4294967295,1,0] primitive=5/2 shapes=[[1,2],[],[3]] size=0 slots=[-,9,-] targets=[-,2,-]",
	     "dictionary: every member");

	/* The inherited dictionary first, then each in the order of its names. */
	says(heap, realm,
	     "var log = []; read(new Proxy({ count: 1 }, { get(o, k) { log.push(String(k)); return o[k]; } })); log.join()",
	     "label,flag,blends,constants,count,custom,depth,kind,limits,lodMax,nested,offsets,primitive,shapes,size,slots,targets",
	     "dictionary: the order of reading");

	/* undefined and null are a dictionary with nothing in it. */
	says(heap, realm, "t(() => read(undefined))", "TypeError: read: TestDescriptor.count is required.", "dictionary: undefined");
	says(heap, realm, "t(() => read(null))", "TypeError: read: TestDescriptor.count is required.", "dictionary: null");
	says(heap, realm, "t(() => read(5))", "TypeError: read: TestDescriptor is not an object.", "dictionary: a number");
	says(heap, realm, "t(() => read('x'))", "TypeError: read: TestDescriptor is not an object.", "dictionary: a string");
	says(heap, realm, "t(() => read({ count: undefined }))", "TypeError: read: TestDescriptor.count is required.", "dictionary: a required member left undefined");
	says(heap, realm, "read({ count: null }).split(' ')[4]", "count=0", "dictionary: null of a member that is not nullable converts");
	says(heap, realm, "t(() => one({ nested: 5 }))", "TypeError: read: TestDescriptor.nested is not an object.", "nested: a number");
	says(heap, realm, "t(() => one({ nested: {} }))", "TypeError: read: TestInner.x is required.", "nested: its required member");
	says(heap, realm, "one({ nested: { x: 1 } }).split(' ')[10]", "nested=1/0/0", "nested: a member left out of it");

	/* Refusals of custom rows name the member. */
	says(heap, realm, "t(() => one({ custom: 5 }))", "TypeError: read: TestDescriptor.custom is not a TestThing.", "custom: a number");
	says(heap, realm, "t(() => one({ custom: null }))", "TypeError: read: TestDescriptor.custom is not a TestThing.", "custom: null of one that is not nullable");
	says(heap, realm, "t(() => one({ slots: [{}] }))", "TypeError: read: TestDescriptor.slots is not a TestThing.", "custom: an element");

	/* A throw of the page's code midway is the page's. */
	says(heap, realm, "t(() => one({ offsets: [1], get primitive() { throw new RangeError('stop'); } }))", "RangeError: stop", "dictionary: a getter's throw");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* Sequences: what they take, how they end, what throws close. */
static void
case_sequences(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;

	open_realm(&heap, &realm);

	says(heap, realm, "t(() => one({ offsets: 'abc' }))", "TypeError: read: TestDescriptor.offsets is not an object.", "sequence: a string");
	says(heap, realm, "t(() => one({ offsets: {} }))", "TypeError: read: TestDescriptor.offsets is not iterable.", "sequence: no iterator");
	says(heap, realm, "t(() => one({ offsets: { [Symbol.iterator]: 5 } })).split(':')[0]", "TypeError", "sequence: an iterator method that is no function");
	says(heap, realm, "t(() => one({ offsets: [undefined] }))", "TypeError: read: TestDescriptor.offsets is not a finite number.", "sequence: undefined is converted");
	says(heap, realm, "one({ shapes: [new Set([4, 5])] }).split(' ')[13]", "shapes=[[4,5]]", "sequence: of a Set");
	says(heap, realm, "readValue('count', new Array(65536).fill(1))", "65536", "sequence: 65536 elements");

	/* One that does not end stops at 65536 and is closed once. */
	run(heap, realm,
	    "var returned = 0; function endless(v) { return { [Symbol.iterator]() { return {\n"
	    "  next() { return { value: v, done: false }; }, return() { returned++; return {}; } }; } }; } ''");
	says(heap, realm, "t(() => readValue('count', endless(1)))", "TypeError: readValue: value has more than 65536 elements.", "sequence: one that does not end");
	says(heap, realm, "String(returned)", "1", "sequence: it is closed once at the limit");

	/* As WebIDL has it, an element that does not convert leaves the iteration open. */
	run(heap, realm, "returned = 0; ''");
	says(heap, realm, "t(() => readValue('count', endless(-1)))", "TypeError: readValue: value is out of range.", "sequence: an element out of range");
	says(heap, realm, "String(returned)", "0", "sequence: not closed after an element");
	says(heap, realm,
	     "t(() => readValue('count', { [Symbol.iterator]() { return { next() { throw new RangeError('next'); }, return() { returned++; return {}; } }; } }))",
	     "RangeError: next", "sequence: next's throw");
	says(heap, realm, "String(returned)", "0", "sequence: not closed after next's throw");

	says(heap, realm, "t(() => one({ targets: [{}] }))", "TypeError: read: TestTarget.format is required.", "sequence: a dictionary element");
	says(heap, realm, "t(() => one({ targets: [5] }))", "TypeError: read: TestDescriptor.targets is not an object.", "sequence: an element that is no dictionary");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* Records: the own enumerable keys in order, symbols refused. */
static void
case_records(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;

	open_realm(&heap, &realm);

	says(heap, realm, "one({ constants: { b: 1, a: 2, 10: 3, 2: 4 } }).split(' ')[3]", "constants={2:4,10:3,b:1,a:2}", "record: the order of the own keys");
	says(heap, realm,
	     "var r = Object.create({ inherited: 1 }); r.a = 1; Object.defineProperty(r, 'h', { value: 2, enumerable: false });"
	     " Object.defineProperty(r, Symbol('s'), { value: 3, enumerable: false }); one({ constants: r }).split(' ')[3]",
	     "constants={a:1}", "record: own and enumerable alone");
	says(heap, realm, "t(() => one({ constants: { a: 1, [Symbol('s')]: 2 } }))", "TypeError: read: TestDescriptor.constants has a symbol key.", "record: an enumerable symbol");
	says(heap, realm,
	     "var log = []; var p = new Proxy({ a: 1, b: 2 }, { ownKeys() { log.push('keys'); return ['b', 'a']; },"
	     " getOwnPropertyDescriptor(o, k) { log.push('d:' + k); return Reflect.getOwnPropertyDescriptor(o, k); },"
	     " get(o, k) { log.push('get:' + k); return o[k]; } }); one({ constants: p }).split(' ')[3] + ' ' + log.join()",
	     "constants={b:2,a:1} keys,d:b,get:b,d:a,get:a", "record: a Proxy's traps in order");
	says(heap, realm, "t(() => one({ constants: { a: undefined } }))", "TypeError: read: TestDescriptor.constants is not a finite number.", "record: an undefined value converts");
	says(heap, realm, "t(() => one({ constants: 5 }))", "TypeError: read: TestDescriptor.constants is not an object.", "record: a number");
	says(heap, realm, "one({ constants: { '\\ud800': 1, 'x\\u0000y': 2 } }).split(' ')[3]", "constants={\\xef\\xbf\\xbd:1,x\\x00y:2}", "record: keys as USVString");
	says(heap, realm, "one({ limits: { a: null, b: 5 } }).split(' ')[8]", "limits={a:-,b:5}", "record: nullable values");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* What was read stays, whatever later getters destroy and however much is collected. */
static void
case_held(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;

	open_realm(&heap, &realm);

	says(heap, realm,
	     "var items = [1, 2, 3]; var gone = { count: 1, offsets: items, custom: thing(42), label: 'kept',"
	     " get primitive() { items.length = 0; delete gone.custom; delete gone.offsets; gone.label = ''; for (var i = 0; i < 2000; i++) ({ i }); gc(); return undefined; } };"
	     " read(gone)",
	     "label=4:kept flag=0 blends=[] constants={} count=1 custom=42 depth=0 kind=1 limits={} lodMax=32 nested=- offsets=[1,2,3] primitive=4/1 shapes=[] size=7 slots=[] targets=[]",
	     "held: a later getter destroys what was read");
	says(heap, realm,
	     "var list = [thing(1), thing(2)]; var keep = one({ slots: list, targets: [ { get format() { list.length = 0; gc(); return 'rgba'; } }, { format: 'bgra' } ] });"
	     " keep.split(' slots=')[1]",
	     "[1,2] targets=[2,1]", "held: an element's getter empties an earlier sequence");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* The reading's own calls outside a script. */
static void
case_reading(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct gpu_reading reading;
	vm_value kept;
	uint32_t first;
	uint32_t second;
	unsigned char *memory;
	int status;

	open_realm(&heap, &realm);
	gpu_reading_begin(&reading, realm, "test");

	status = gpu_reading_keep(&reading, vm_value_int32(5), &first);
	check(status == 0 && first == 1U, "reading: the first kept value is number 1");
	status = gpu_reading_keep(&reading, vm_value_int32(6), &second);
	check(status == 0 && second == 2U, "reading: the next is 2");
	vm_heap_collect(heap);
	kept = gpu_reading_kept(&reading, 2U);
	check(kept == vm_value_int32(6), "reading: a kept value by its number");
	kept = gpu_reading_kept(&reading, 3U);
	check(kept == VM_VALUE_UNDEFINED, "reading: a number nothing was given");
	kept = gpu_reading_kept(&reading, 0U);
	check(kept == VM_VALUE_UNDEFINED, "reading: 0 names nothing");
	memory = gpu_reading_memory(&reading, 100U);
	check(memory != NULL && memory[0] == 0 && memory[99] == 0, "reading: zeroed memory");

	gpu_reading_end(&reading);
	gpu_reading_end(&reading);
	vm_heap_collect(heap);
	check(1, "reading: ended twice, and collected after");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}
