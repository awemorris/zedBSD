/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SPIR-V module parser and validator for the OpenCL compute frontend.
 *
 * Checks the binary header, capabilities, memory model, extended instruction
 * imports, entry points, execution modes, decorations, types, constants,
 * built-in global variables and function spans before lowering begins.
 */

#define OCL_FRONT_INTERNAL

#include "ocl-front.h"

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

/* SPIR-V header word indices and version field masks. */
#define MODULE_WORD_MAGIC		0U
#define MODULE_WORD_VERSION		1U
#define MODULE_WORD_BOUND		3U
#define MODULE_WORD_SCHEMA		4U
#define MODULE_VERSION_MAJOR_SHIFT	16U
#define MODULE_VERSION_MINOR_SHIFT	8U
#define MODULE_VERSION_BYTE_MASK	0xFFU
#define MODULE_VERSION_RESERVED_MASK	0xFF0000FFU
#define MODULE_VERSION_MAX_MINOR	6U

/* Initial table growth capacities for dynamic module lists. */
#define MODULE_INIT_ENTRIES		8U
#define MODULE_INIT_FUNCS		8U
#define MODULE_INIT_FN_PARAMS		32U

/* Forward declarations of internal parsing helpers. */
static int validate_header(const uint32_t *words, size_t word_count, uint32_t *out_bound, struct ocl_front_diagnostic *diag);
static int read_spv_string(const uint32_t *words, size_t start_word, size_t end_word, char *out_buf, size_t out_size, size_t *out_words);
static int strings_equal(const char *left, const char *right);
static void copy_string(char *dst, size_t dst_size, const char *src);
static int builtin_supported(uint32_t builtin);
static int ensure_entries_cap(struct ocl_module *mod, uint32_t needed);
static int ensure_funcs_cap(struct ocl_module *mod, uint32_t needed);
static int ensure_fn_params_cap(struct ocl_module *mod, uint32_t needed);
static int parse_capability(const uint32_t *words, size_t pos, uint32_t wc, int *has_kernel, int *has_addresses, struct ocl_front_diagnostic *diag);
static int parse_memory_model(const uint32_t *words, size_t pos, uint32_t wc, uint32_t address_bits, int *has_memory_model, struct ocl_front_diagnostic *diag);
static int parse_ext_inst_import(struct ocl_module *mod, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_entry_point(struct ocl_module *mod, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_execution_mode(struct ocl_module *mod, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_name(struct ocl_module *mod, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_decorate(struct ocl_module *mod, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_type(struct ocl_module *mod, uint32_t op, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_constant(struct ocl_module *mod, uint32_t op, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_global_variable(struct ocl_module *mod, size_t pos, uint32_t wc, struct ocl_front_diagnostic *diag);
static int parse_function_span(struct ocl_module *mod, size_t *pos_io, struct ocl_front_diagnostic *diag);

/*
 * Enumerates Kernel entry point names declared in a SPIR-V module.
 *
 * Validates the SPIR-V header and instruction framing, then copies up to
 * max_names entry point names into names[] and reports the total number of
 * Kernel entry points in *out_count.
 */
int
ocl_front_list_kernels(
	const uint32_t *words,
	size_t word_count,
	char names[][OCL_FRONT_NAME_MAX],
	uint32_t max_names,
	uint32_t *out_count,
	struct ocl_front_diagnostic *out_diag)
{
	char entry_name[OCL_FRONT_NAME_MAX];
	uint32_t bound;
	uint32_t count;
	uint32_t op;
	uint32_t wc;
	uint32_t exec_model;
	size_t pos;
	size_t consumed;
	int error;

	/* Clears any prior diagnostic state before validation begins. */
	if (out_diag != NULL)
		kern_memset(out_diag, 0, sizeof(*out_diag));

	/* Rejects null output count pointers. */
	if (out_count == NULL) {
		ocl_diag_set(out_diag, 0U, 0U, "output kernel count pointer is null");
		return EINVAL;
	}

	/* Validates the binary header words and ID bound. */
	*out_count = 0U;
	error = validate_header(words, word_count, &bound, out_diag);
	if (error != 0)
		return error;

	/* Walks every instruction in the stream to verify framing and gather entry names. */
	count = 0U;
	pos = OCL_SPV_HEADER_WORDS;
	while (pos < word_count) {
		wc = words[pos] >> 16;
		op = words[pos] & 0xFFFFU;
		if (wc == 0U || pos + wc > word_count) {
			ocl_diag_set(out_diag, op, (uint32_t)pos, "malformed SPIR-V instruction length");
			return EINVAL;
		}

		/* Records Kernel entry points while rejecting non-Kernel entry models. */
		if (op == OCL_OP_ENTRY_POINT) {
			if (wc < 4U) {
				ocl_diag_set(out_diag, op, (uint32_t)pos, "malformed OpEntryPoint instruction");
				return EINVAL;
			}

			exec_model = words[pos + 1U];
			if (exec_model != OCL_EXEC_KERNEL) {
				ocl_diag_set(out_diag, op, (uint32_t)pos, "unsupported SPIR-V execution model");
				return ENOTSUP;
			}

			error = read_spv_string(words,
						pos + 3U,
						pos + wc,
						entry_name,
						sizeof(entry_name),
						&consumed);
			if (error != 0) {
				ocl_diag_set(out_diag, op, (uint32_t)pos, "malformed OpEntryPoint name");
				return EINVAL;
			}

			if (names != NULL && count < max_names)
				copy_string(names[count], OCL_FRONT_NAME_MAX, entry_name);
			count++;
		}

		pos += wc;
	}

	/* Succeeded: reports the total number of Kernel entry points found. */
	*out_count = count;
	return 0;
}

/*
 * Records a refusal opcode, word offset and diagnostic message.
 *
 * Safely ignores a null diagnostic pointer so callers may opt out of
 * detailed reporting.
 */
void
ocl_diag_set(
	struct ocl_front_diagnostic *diag,
	uint32_t opcode,
	uint32_t word_offset,
	const char *message)
{
	/* Skips recording when the caller did not request a diagnostic buffer. */
	if (diag == NULL)
		return;

	/* Populates the structured diagnostic fields. */
	diag->opcode = opcode;
	diag->word_offset = word_offset;
	copy_string(diag->message, sizeof(diag->message), message);
}

/*
 * Parses and validates an OpenCL SPIR-V module up to function boundaries.
 *
 * Populates mod with types, constants, decorations, built-in variables,
 * entry points and function spans.  Caller must release mod with
 * ocl_module_free() on success.
 */
int
ocl_module_parse(
	const uint32_t *words,
	size_t word_count,
	uint32_t address_bits,
	struct ocl_module *mod,
	struct ocl_front_diagnostic *diag)
{
	uint32_t bound;
	uint32_t op;
	uint32_t wc;
	uint32_t idx;
	size_t pos;
	int has_kernel;
	int has_addresses;
	int has_memory_model;
	int error;

	/* Initializes the output module record before any allocation. */
	kern_memset(mod, 0, sizeof(*mod));

	/* Validates the binary header and extracts the ID bound. */
	error = validate_header(words, word_count, &bound, diag);
	if (error != 0)
		return error;

	/* Records immutable module properties. */
	mod->words = words;
	mod->word_count = word_count;
	mod->bound = bound;
	mod->address_bits = address_bits;

	/* Allocates the per-ID type table. */
	mod->types = kern_calloc(bound, sizeof(*mod->types));
	if (mod->types == NULL) {
		ocl_diag_set(diag, 0U, 0U, "out of memory allocating SPIR-V type table");
		ocl_module_free(mod);
		return ENOMEM;
	}

	/* Allocates the per-ID constant table. */
	mod->consts = kern_calloc(bound, sizeof(*mod->consts));
	if (mod->consts == NULL) {
		ocl_diag_set(diag, 0U, 0U, "out of memory allocating SPIR-V constant table");
		ocl_module_free(mod);
		return ENOMEM;
	}

	/* Allocates the per-ID global variable table. */
	mod->vars = kern_calloc(bound, sizeof(*mod->vars));
	if (mod->vars == NULL) {
		ocl_diag_set(diag, 0U, 0U, "out of memory allocating SPIR-V variable table");
		ocl_module_free(mod);
		return ENOMEM;
	}

	/* Allocates the per-ID decoration and name table. */
	mod->decors = kern_calloc(bound, sizeof(*mod->decors));
	if (mod->decors == NULL) {
		ocl_diag_set(diag, 0U, 0U, "out of memory allocating SPIR-V decoration table");
		ocl_module_free(mod);
		return ENOMEM;
	}

	/* Allocates the function ID lookup map initialized to OCL_SPV_NO_INDEX. */
	mod->func_by_id = kern_calloc(bound, sizeof(*mod->func_by_id));
	if (mod->func_by_id == NULL) {
		ocl_diag_set(diag, 0U, 0U, "out of memory allocating SPIR-V function index");
		ocl_module_free(mod);
		return ENOMEM;
	}

	/* Marks every ID as not yet mapped to a parsed function span. */
	for (idx = 0U; idx < bound; idx++)
		mod->func_by_id[idx] = OCL_SPV_NO_INDEX;

	/* Scans every top-level instruction in module order. */
	has_kernel = 0;
	has_addresses = 0;
	has_memory_model = 0;
	pos = OCL_SPV_HEADER_WORDS;
	while (pos < word_count) {
		wc = words[pos] >> 16;
		op = words[pos] & 0xFFFFU;
		if (wc == 0U || pos + wc > word_count) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed SPIR-V instruction length");
			ocl_module_free(mod);
			return EINVAL;
		}

		/* Dispatches top-level declarations, annotations and function spans. */
		switch (op) {
		case OCL_OP_NOP:
		case OCL_OP_SOURCE:
		case OCL_OP_SOURCE_CONTINUED:
		case OCL_OP_SOURCE_EXTENSION:
		case OCL_OP_MEMBER_NAME:
		case OCL_OP_STRING:
		case OCL_OP_LINE:
		case OCL_OP_NO_LINE:
			pos += wc;
			break;

		case OCL_OP_CAPABILITY:
			error = parse_capability(words, pos, wc, &has_kernel, &has_addresses, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_EXTENSION:
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported SPIR-V extension");
			ocl_module_free(mod);
			return ENOTSUP;

		case OCL_OP_EXT_INST_IMPORT:
			error = parse_ext_inst_import(mod, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_MEMORY_MODEL:
			error = parse_memory_model(words, pos, wc, address_bits, &has_memory_model, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_ENTRY_POINT:
			error = parse_entry_point(mod, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_EXECUTION_MODE:
			error = parse_execution_mode(mod, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_NAME:
			error = parse_name(mod, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_DECORATE:
			error = parse_decorate(mod, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_MEMBER_DECORATE:
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported SPIR-V decoration");
			ocl_module_free(mod);
			return ENOTSUP;

		case OCL_OP_TYPE_VOID:
		case OCL_OP_TYPE_BOOL:
		case OCL_OP_TYPE_INT:
		case OCL_OP_TYPE_FLOAT:
		case OCL_OP_TYPE_VECTOR:
		case OCL_OP_TYPE_POINTER:
		case OCL_OP_TYPE_FUNCTION:
		case OCL_OP_TYPE_IMAGE:
		case OCL_OP_TYPE_SAMPLER:
		case OCL_OP_TYPE_SAMPLED_IMAGE:
		case OCL_OP_TYPE_MATRIX:
		case OCL_OP_TYPE_ARRAY:
		case OCL_OP_TYPE_RUNTIME_ARRAY:
		case OCL_OP_TYPE_STRUCT:
		case OCL_OP_TYPE_OPAQUE:
			error = parse_type(mod, op, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_CONSTANT_TRUE:
		case OCL_OP_CONSTANT_FALSE:
		case OCL_OP_CONSTANT:
		case OCL_OP_CONSTANT_COMPOSITE:
		case OCL_OP_CONSTANT_NULL:
		case OCL_OP_UNDEF:
			error = parse_constant(mod, op, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_VARIABLE:
			error = parse_global_variable(mod, pos, wc, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			pos += wc;
			break;

		case OCL_OP_FUNCTION:
			error = parse_function_span(mod, &pos, diag);
			if (error != 0) {
				ocl_module_free(mod);
				return error;
			}
			break;

		default:
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported top-level SPIR-V instruction");
			ocl_module_free(mod);
			return ENOTSUP;
		}
	}

	/* Requires Kernel and Addresses capabilities for an OpenCL module. */
	if (has_kernel == 0 || has_addresses == 0) {
		ocl_diag_set(diag, OCL_OP_CAPABILITY, 0U, "unsupported SPIR-V capability");
		ocl_module_free(mod);
		return ENOTSUP;
	}

	/* Requires a validated OpenCL memory model declaration. */
	if (has_memory_model == 0) {
		ocl_diag_set(diag, OCL_OP_MEMORY_MODEL, 0U, "missing SPIR-V memory model");
		ocl_module_free(mod);
		return EINVAL;
	}

	/* Succeeded: the module metadata is ready for entry point lowering. */
	return 0;
}

/*
 * Releases all heap tables owned by a parsed OpenCL SPIR-V module.
 *
 * Safe to call on a partially initialized or zeroed struct ocl_module.
 */
void
ocl_module_free(
	struct ocl_module *mod)
{
	/* Ignores a null module pointer. */
	if (mod == NULL)
		return;

	/* Frees each dynamically allocated metadata table. */
	if (mod->types != NULL)
		kern_free(mod->types);
	if (mod->consts != NULL)
		kern_free(mod->consts);
	if (mod->vars != NULL)
		kern_free(mod->vars);
	if (mod->decors != NULL)
		kern_free(mod->decors);
	if (mod->fn_param_types != NULL)
		kern_free(mod->fn_param_types);
	if (mod->entries != NULL)
		kern_free(mod->entries);
	if (mod->funcs != NULL)
		kern_free(mod->funcs);
	if (mod->func_by_id != NULL)
		kern_free(mod->func_by_id);

	/* Clears the record so accidental reuse observes an empty state. */
	kern_memset(mod, 0, sizeof(*mod));
}

/*
 * Computes the storage stride in bytes of a supported scalar, pointer or
 * vector type.
 *
 * Follows OpenCL memory layout where 3-element vectors occupy the stride of
 * four elements.
 */
int
ocl_module_type_bytes(
	const struct ocl_module *mod,
	uint32_t type_id,
	uint32_t *out_bytes)
{
	const struct ocl_type *type;
	const struct ocl_type *elem;
	uint32_t elem_bytes;
	uint32_t slots;

	/* Rejects out-of-range type IDs. */
	if (type_id == 0U || type_id >= mod->bound)
		return EINVAL;

	/* Computes storage size according to the parsed type kind. */
	type = &mod->types[type_id];
	if (type->kind == OCL_TYPE_INT) {
		*out_bytes = type->width / 8U;
		return 0;
	}

	if (type->kind == OCL_TYPE_FLOAT) {
		*out_bytes = type->width / 8U;
		return 0;
	}

	if (type->kind == OCL_TYPE_POINTER) {
		*out_bytes = mod->address_bits / 8U;
		return 0;
	}

	if (type->kind == OCL_TYPE_VECTOR) {
		if (type->elem_type == 0U || type->elem_type >= mod->bound)
			return EINVAL;
		elem = &mod->types[type->elem_type];
		if (elem->kind != OCL_TYPE_INT && elem->kind != OCL_TYPE_FLOAT)
			return ENOTSUP;
		elem_bytes = elem->width / 8U;
		slots = type->count;
		if (slots == 3U)
			slots = 4U;
		*out_bytes = elem_bytes * slots;
		return 0;
	}

	/* Refuses void, bool and function types that have no raw memory layout. */
	return ENOTSUP;
}

/*
 * Reports the element type kind, bit width and component count of a scalar,
 * pointer or vector type.
 *
 * Scalars and pointers report component count 1; pointers report the target
 * address width (32 or 64).
 */
int
ocl_module_type_elem_info(
	const struct ocl_module *mod,
	uint32_t type_id,
	enum ocl_type_kind *out_elem_kind,
	uint32_t *out_width,
	uint32_t *out_count)
{
	const struct ocl_type *type;
	const struct ocl_type *elem;

	/* Rejects out-of-range type IDs. */
	if (type_id == 0U || type_id >= mod->bound)
		return EINVAL;

	/* Unpacks scalar, pointer or vector element shape. */
	type = &mod->types[type_id];
	if (type->kind == OCL_TYPE_BOOL) {
		*out_elem_kind = OCL_TYPE_BOOL;
		*out_width = 32U;
		*out_count = 1U;
		return 0;
	}

	if (type->kind == OCL_TYPE_INT || type->kind == OCL_TYPE_FLOAT) {
		*out_elem_kind = type->kind;
		*out_width = type->width;
		*out_count = 1U;
		return 0;
	}

	if (type->kind == OCL_TYPE_POINTER) {
		*out_elem_kind = OCL_TYPE_POINTER;
		*out_width = mod->address_bits;
		*out_count = 1U;
		return 0;
	}

	if (type->kind == OCL_TYPE_VECTOR) {
		if (type->elem_type == 0U || type->elem_type >= mod->bound)
			return EINVAL;
		elem = &mod->types[type->elem_type];
		*out_elem_kind = elem->kind;
		if (elem->kind == OCL_TYPE_BOOL)
			*out_width = 32U;
		else
			*out_width = elem->width;
		*out_count = type->count;
		return 0;
	}

	/* Rejects non-value types such as void or function signatures. */
	return EINVAL;
}

/* Validates the 5-word SPIR-V binary header and extracts the ID bound. */
static int
validate_header(
	const uint32_t *words,
	size_t word_count,
	uint32_t *out_bound,
	struct ocl_front_diagnostic *diag)
{
	uint32_t version;
	uint32_t major;
	uint32_t minor;
	uint32_t bound;

	/* Rejects null buffers and modules shorter than the 5-word header. */
	if (words == NULL || word_count < OCL_SPV_HEADER_WORDS) {
		ocl_diag_set(diag, 0U, 0U, "SPIR-V module is truncated");
		return EINVAL;
	}

	/* Checks the Khronos SPIR-V magic number. */
	if (words[MODULE_WORD_MAGIC] != OCL_SPV_MAGIC) {
		ocl_diag_set(diag, 0U, MODULE_WORD_MAGIC, "invalid SPIR-V magic number");
		return EINVAL;
	}

	/* Checks that the version falls within SPIR-V 1.0 through 1.6. */
	version = words[MODULE_WORD_VERSION];
	major = (version >> MODULE_VERSION_MAJOR_SHIFT) & MODULE_VERSION_BYTE_MASK;
	minor = (version >> MODULE_VERSION_MINOR_SHIFT) & MODULE_VERSION_BYTE_MASK;
	if ((version & MODULE_VERSION_RESERVED_MASK) != 0U || major != 1U || minor > MODULE_VERSION_MAX_MINOR) {
		ocl_diag_set(diag, 0U, MODULE_WORD_VERSION, "unsupported SPIR-V version");
		return ENOTSUP;
	}

	/* Rejects zero or excessively large ID bounds. */
	bound = words[MODULE_WORD_BOUND];
	if (bound == 0U) {
		ocl_diag_set(diag, 0U, MODULE_WORD_BOUND, "invalid SPIR-V id bound");
		return EINVAL;
	}

	if (bound > OCL_SPV_MAX_BOUND) {
		ocl_diag_set(diag, 0U, MODULE_WORD_BOUND, "SPIR-V id bound exceeds limit");
		return ENOTSUP;
	}

	/* Rejects non-zero instruction schemas. */
	if (words[MODULE_WORD_SCHEMA] != 0U) {
		ocl_diag_set(diag, 0U, MODULE_WORD_SCHEMA, "unsupported SPIR-V schema");
		return EINVAL;
	}

	/* Succeeded: returns the validated ID bound. */
	*out_bound = bound;
	return 0;
}

/* Decodes a null-terminated little-endian SPIR-V literal string operand. */
static int
read_spv_string(
	const uint32_t *words,
	size_t start_word,
	size_t end_word,
	char *out_buf,
	size_t out_size,
	size_t *out_words)
{
	size_t word_idx;
	size_t written;
	uint32_t word;
	uint32_t byte_idx;
	uint8_t ch;
	int terminated;

	/* Requires at least one word for the literal string. */
	if (start_word >= end_word || out_size == 0)
		return EINVAL;

	/* Unpacks bytes from consecutive little-endian words until NUL. */
	written = 0;
	terminated = 0;
	for (word_idx = start_word; word_idx < end_word; word_idx++) {
		word = words[word_idx];
		for (byte_idx = 0U; byte_idx < 4U; byte_idx++) {
			ch = (uint8_t)((word >> (byte_idx * 8U)) & 0xFFU);
			if (ch == 0U) {
				terminated = 1;
				break;
			}
			if (written + 1 < out_size) {
				out_buf[written] = (char)ch;
				written++;
			}
		}

		if (terminated != 0)
			break;
	}

	/* Rejects unterminated string literals that run past the instruction end. */
	if (terminated == 0)
		return EINVAL;

	/* Terminates the output buffer and reports the word count consumed. */
	out_buf[written] = '\0';
	*out_words = (word_idx - start_word) + 1;

	/* Succeeded: decoded the SPIR-V literal string. */
	return 0;
}

/* Compares two NUL-terminated ASCII strings for exact equality. */
static int
strings_equal(
	const char *left,
	const char *right)
{
	size_t idx;

	/* Compares characters until a mismatch or simultaneous terminator. */
	idx = 0;
	while (left[idx] != '\0' && right[idx] != '\0') {
		if (left[idx] != right[idx])
			return 0;
		idx++;
	}

	/* Equal only when both strings ended at the same position. */
	if (left[idx] != right[idx])
		return 0;

	/* Succeeded: both strings match identically. */
	return 1;
}

/* Copies a NUL-terminated string into a bounded destination buffer. */
static void
copy_string(
	char *dst,
	size_t dst_size,
	const char *src)
{
	size_t idx;

	/* Guards against zero-sized output buffers. */
	if (dst_size == 0)
		return;

	/* Treats a null source pointer as an empty string. */
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}

	/* Copies characters up to one byte before the end of dst. */
	idx = 0;
	while (idx + 1 < dst_size && src[idx] != '\0') {
		dst[idx] = src[idx];
		idx++;
	}
	dst[idx] = '\0';
}

/* Reports whether a BuiltIn enumerant is one of the supported compute built-ins. */
static int
builtin_supported(
	uint32_t builtin)
{
	/* Checks against the supported OpenCL compute built-in set. */
	switch (builtin) {
	case OCL_BUILTIN_NUM_WORKGROUPS:
	case OCL_BUILTIN_WORKGROUP_SIZE:
	case OCL_BUILTIN_WORKGROUP_ID:
	case OCL_BUILTIN_LOCAL_INVOCATION_ID:
	case OCL_BUILTIN_GLOBAL_INVOCATION_ID:
	case OCL_BUILTIN_LOCAL_INVOCATION_INDEX:
	case OCL_BUILTIN_GLOBAL_SIZE:
	case OCL_BUILTIN_GLOBAL_OFFSET:
		return 1;
	default:
		return 0;
	}
}

/* Ensures mod->entries has room for at least needed entry points. */
static int
ensure_entries_cap(
	struct ocl_module *mod,
	uint32_t needed)
{
	struct ocl_entry *grown;
	uint32_t new_cap;

	/* Keeps the existing buffer when it is already large enough. */
	if (needed <= mod->entry_cap)
		return 0;

	/* Doubles capacity starting from the initial entry allocation. */
	new_cap = mod->entry_cap;
	if (new_cap == 0U)
		new_cap = MODULE_INIT_ENTRIES;
	while (new_cap < needed)
		new_cap *= 2U;

	/* Allocates the larger entry table and migrates existing entries. */
	grown = kern_calloc(new_cap, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	if (mod->entries != NULL) {
		kern_memcpy(grown, mod->entries, mod->entry_count * sizeof(*grown));
		kern_free(mod->entries);
	}

	mod->entries = grown;
	mod->entry_cap = new_cap;

	/* Succeeded: entry table now has room for needed items. */
	return 0;
}

/* Ensures mod->funcs has room for at least needed function spans. */
static int
ensure_funcs_cap(
	struct ocl_module *mod,
	uint32_t needed)
{
	struct ocl_func_span *grown;
	uint32_t new_cap;

	/* Keeps the existing buffer when it is already large enough. */
	if (needed <= mod->func_cap)
		return 0;

	/* Doubles capacity starting from the initial function allocation. */
	new_cap = mod->func_cap;
	if (new_cap == 0U)
		new_cap = MODULE_INIT_FUNCS;
	while (new_cap < needed)
		new_cap *= 2U;

	/* Allocates the larger function span table and migrates existing spans. */
	grown = kern_calloc(new_cap, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	if (mod->funcs != NULL) {
		kern_memcpy(grown, mod->funcs, mod->func_count * sizeof(*grown));
		kern_free(mod->funcs);
	}

	mod->funcs = grown;
	mod->func_cap = new_cap;

	/* Succeeded: function span table now has room for needed items. */
	return 0;
}

/* Ensures mod->fn_param_types has room for at least needed parameter type IDs. */
static int
ensure_fn_params_cap(
	struct ocl_module *mod,
	uint32_t needed)
{
	uint32_t *grown;
	uint32_t new_cap;

	/* Keeps the existing buffer when it is already large enough. */
	if (needed <= mod->fn_param_cap)
		return 0;

	/* Doubles capacity starting from the initial parameter list allocation. */
	new_cap = mod->fn_param_cap;
	if (new_cap == 0U)
		new_cap = MODULE_INIT_FN_PARAMS;
	while (new_cap < needed)
		new_cap *= 2U;

	/* Allocates the larger parameter type array and migrates existing entries. */
	grown = kern_calloc(new_cap, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	if (mod->fn_param_types != NULL) {
		kern_memcpy(grown, mod->fn_param_types, mod->fn_param_count * sizeof(*grown));
		kern_free(mod->fn_param_types);
	}

	mod->fn_param_types = grown;
	mod->fn_param_cap = new_cap;

	/* Succeeded: parameter type array now has room for needed items. */
	return 0;
}

/* Validates one OpCapability instruction against the supported OpenCL profile. */
static int
parse_capability(
	const uint32_t *words,
	size_t pos,
	uint32_t wc,
	int *has_kernel,
	int *has_addresses,
	struct ocl_front_diagnostic *diag)
{
	uint32_t cap;

	/* OpCapability always carries one capability operand. */
	if (wc != 2U) {
		ocl_diag_set(diag, OCL_OP_CAPABILITY, (uint32_t)pos, "malformed OpCapability instruction");
		return EINVAL;
	}

	/* Admits only the OpenCL compute capabilities lowered by this frontend. */
	cap = words[pos + 1U];
	switch (cap) {
	case OCL_CAP_ADDRESSES:
		*has_addresses = 1;
		break;
	case OCL_CAP_KERNEL:
		*has_kernel = 1;
		break;
	case OCL_CAP_LINKAGE:
	case OCL_CAP_INT64:
		break;
	default:
		ocl_diag_set(diag, OCL_OP_CAPABILITY, (uint32_t)pos, "unsupported SPIR-V capability");
		return ENOTSUP;
	}

	/* Succeeded: the capability is permitted. */
	return 0;
}

/* Validates OpMemoryModel against the target device address width and OpenCL model. */
static int
parse_memory_model(
	const uint32_t *words,
	size_t pos,
	uint32_t wc,
	uint32_t address_bits,
	int *has_memory_model,
	struct ocl_front_diagnostic *diag)
{
	uint32_t addr_model;
	uint32_t mem_model;
	uint32_t expected_addr;

	/* Rejects malformed or duplicate OpMemoryModel instructions. */
	if (wc != 3U || *has_memory_model != 0) {
		ocl_diag_set(diag, OCL_OP_MEMORY_MODEL, (uint32_t)pos, "malformed OpMemoryModel instruction");
		return EINVAL;
	}

	/* Requires the OpenCL memory model. */
	addr_model = words[pos + 1U];
	mem_model = words[pos + 2U];
	if (mem_model != OCL_MEM_OPENCL) {
		ocl_diag_set(diag, OCL_OP_MEMORY_MODEL, (uint32_t)pos, "unsupported SPIR-V memory model");
		return ENOTSUP;
	}

	/* Requires the addressing model to match the target device's pointer width. */
	expected_addr = OCL_ADDR_PHYSICAL32;
	if (address_bits == 64U)
		expected_addr = OCL_ADDR_PHYSICAL64;
	if (addr_model != expected_addr) {
		ocl_diag_set(diag, OCL_OP_MEMORY_MODEL, (uint32_t)pos, "addressing model does not match device");
		return EINVAL;
	}

	/* Marks the module's memory model as validated. */
	*has_memory_model = 1;

	/* Succeeded: addressing and memory models match the target. */
	return 0;
}

/* Validates OpExtInstImport and records the OpenCL.std import ID. */
static int
parse_ext_inst_import(
	struct ocl_module *mod,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	char import_name[OCL_FRONT_NAME_MAX];
	uint32_t id;
	size_t consumed;
	int is_opencl;
	int error;

	/* Requires a result ID and at least one name word. */
	if (wc < 3U) {
		ocl_diag_set(diag, OCL_OP_EXT_INST_IMPORT, (uint32_t)pos, "malformed OpExtInstImport instruction");
		return EINVAL;
	}

	/* Validates the import result ID against the module bound. */
	id = mod->words[pos + 1U];
	if (id == 0U || id >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_EXT_INST_IMPORT, (uint32_t)pos, "invalid SPIR-V result id");
		return EINVAL;
	}

	/* Decodes the imported extended instruction set name. */
	error = read_spv_string(mod->words,
				pos + 2U,
				pos + wc,
				import_name,
				sizeof(import_name),
				&consumed);
	if (error != 0) {
		ocl_diag_set(diag, OCL_OP_EXT_INST_IMPORT, (uint32_t)pos, "malformed OpExtInstImport name");
		return EINVAL;
	}

	/* Permits only the OpenCL.std extended instruction set. */
	is_opencl = strings_equal(import_name, "OpenCL.std");
	if (is_opencl == 0) {
		ocl_diag_set(diag, OCL_OP_EXT_INST_IMPORT, (uint32_t)pos, "unsupported extended instruction set");
		return ENOTSUP;
	}

	/* Records the import ID for OpExtInst dispatch during lowering. */
	mod->opencl_std_id = id;

	/* Succeeded: recorded OpenCL.std import. */
	return 0;
}

/* Parses one Kernel OpEntryPoint and appends it to mod->entries. */
static int
parse_entry_point(
	struct ocl_module *mod,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_entry *entry;
	char name_buf[OCL_FRONT_NAME_MAX];
	uint32_t exec_model;
	uint32_t func_id;
	size_t consumed;
	int error;

	/* Requires execution model, function ID and entry name. */
	if (wc < 4U) {
		ocl_diag_set(diag, OCL_OP_ENTRY_POINT, (uint32_t)pos, "malformed OpEntryPoint instruction");
		return EINVAL;
	}

	/* Admits only the Kernel execution model. */
	exec_model = mod->words[pos + 1U];
	if (exec_model != OCL_EXEC_KERNEL) {
		ocl_diag_set(diag, OCL_OP_ENTRY_POINT, (uint32_t)pos, "unsupported SPIR-V execution model");
		return ENOTSUP;
	}

	/* Validates the target function ID. */
	func_id = mod->words[pos + 2U];
	if (func_id == 0U || func_id >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_ENTRY_POINT, (uint32_t)pos, "invalid OpEntryPoint function id");
		return EINVAL;
	}

	/* Decodes the kernel entry point name. */
	error = read_spv_string(mod->words,
				pos + 3U,
				pos + wc,
				name_buf,
				sizeof(name_buf),
				&consumed);
	if (error != 0) {
		ocl_diag_set(diag, OCL_OP_ENTRY_POINT, (uint32_t)pos, "malformed OpEntryPoint name");
		return EINVAL;
	}

	/* Grows the entry point table to accommodate the new kernel entry. */
	error = ensure_entries_cap(mod, mod->entry_count + 1U);
	if (error != 0) {
		ocl_diag_set(diag, OCL_OP_ENTRY_POINT, (uint32_t)pos, "out of memory recording entry point");
		return error;
	}

	/* Stores the entry point function ID and kernel name. */
	entry = &mod->entries[mod->entry_count];
	kern_memset(entry, 0, sizeof(*entry));
	entry->func_id = func_id;
	copy_string(entry->name, sizeof(entry->name), name_buf);
	mod->entry_count++;

	/* Succeeded: recorded the Kernel entry point. */
	return 0;
}

/* Validates one OpExecutionMode instruction and attaches it to its entry point. */
static int
parse_execution_mode(
	struct ocl_module *mod,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_entry *entry;
	uint32_t func_id;
	uint32_t mode;
	uint32_t lx;
	uint32_t ly;
	uint32_t lz;
	uint32_t idx;

	/* Requires entry point ID and execution mode enumerant. */
	if (wc < 3U) {
		ocl_diag_set(diag, OCL_OP_EXECUTION_MODE, (uint32_t)pos, "malformed OpExecutionMode instruction");
		return EINVAL;
	}

	/* Locates the matching Kernel entry point. */
	func_id = mod->words[pos + 1U];
	mode = mod->words[pos + 2U];
	entry = NULL;
	for (idx = 0U; idx < mod->entry_count; idx++) {
		if (mod->entries[idx].func_id == func_id) {
			entry = &mod->entries[idx];
			break;
		}
	}

	if (entry == NULL) {
		ocl_diag_set(diag, OCL_OP_EXECUTION_MODE, (uint32_t)pos, "OpExecutionMode references unknown entry point");
		return EINVAL;
	}

	/* Records LocalSize or ContractionOff and rejects unsupported modes. */
	if (mode == OCL_MODE_LOCAL_SIZE) {
		if (wc != 6U) {
			ocl_diag_set(diag, OCL_OP_EXECUTION_MODE, (uint32_t)pos, "malformed LocalSize execution mode");
			return EINVAL;
		}

		lx = mod->words[pos + 3U];
		ly = mod->words[pos + 4U];
		lz = mod->words[pos + 5U];
		if (lx == 0U || ly == 0U || lz == 0U) {
			ocl_diag_set(diag, OCL_OP_EXECUTION_MODE, (uint32_t)pos, "LocalSize dimension must be nonzero");
			return EINVAL;
		}

		entry->has_local_size = 1U;
		entry->required_local_size[0] = lx;
		entry->required_local_size[1] = ly;
		entry->required_local_size[2] = lz;
		return 0;
	}

	if (mode == OCL_MODE_CONTRACTION_OFF) {
		entry->contraction_off = 1U;
		return 0;
	}

	/* Refuses execution modes not implemented by this frontend. */
	ocl_diag_set(diag, OCL_OP_EXECUTION_MODE, (uint32_t)pos, "unsupported SPIR-V execution mode");
	return ENOTSUP;
}

/* Records a debug OpName string for kernel parameter and symbol metadata. */
static int
parse_name(
	struct ocl_module *mod,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	char name_buf[OCL_FRONT_NAME_MAX];
	uint32_t target;
	size_t consumed;
	int error;

	/* Requires a target ID and a string literal. */
	if (wc < 3U) {
		ocl_diag_set(diag, OCL_OP_NAME, (uint32_t)pos, "malformed OpName instruction");
		return EINVAL;
	}

	/* Validates the target ID against the module bound. */
	target = mod->words[pos + 1U];
	if (target == 0U || target >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_NAME, (uint32_t)pos, "invalid OpName target id");
		return EINVAL;
	}

	/* Decodes and stores the debug symbol name on the target ID. */
	error = read_spv_string(mod->words,
				pos + 2U,
				pos + wc,
				name_buf,
				sizeof(name_buf),
				&consumed);
	if (error != 0) {
		ocl_diag_set(diag, OCL_OP_NAME, (uint32_t)pos, "malformed OpName string");
		return EINVAL;
	}

	copy_string(mod->decors[target].name, sizeof(mod->decors[target].name), name_buf);

	/* Succeeded: stored the debug name on target. */
	return 0;
}

/* Parses one OpDecorate instruction and rejects unknown semantic decorations. */
static int
parse_decorate(
	struct ocl_module *mod,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_decor *decor;
	uint32_t target;
	uint32_t kind;
	uint32_t attr;

	/* Requires target ID and decoration kind. */
	if (wc < 3U) {
		ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "malformed OpDecorate instruction");
		return EINVAL;
	}

	/* Validates the target ID against the module bound. */
	target = mod->words[pos + 1U];
	if (target == 0U || target >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "invalid OpDecorate target id");
		return EINVAL;
	}

	/* Interprets recognized OpenCL decorations and refuses unknown ones. */
	decor = &mod->decors[target];
	kind = mod->words[pos + 2U];
	switch (kind) {
	case OCL_DEC_BUILTIN:
		if (wc != 4U) {
			ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "malformed BuiltIn decoration");
			return EINVAL;
		}
		decor->has_builtin = 1U;
		decor->builtin = mod->words[pos + 3U];
		break;

	case OCL_DEC_ALIGNMENT:
		if (wc != 4U) {
			ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "malformed Alignment decoration");
			return EINVAL;
		}
		decor->alignment = mod->words[pos + 3U];
		break;

	case OCL_DEC_FUNC_PARAM_ATTR:
		if (wc != 4U) {
			ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "malformed FuncParamAttr decoration");
			return EINVAL;
		}
		attr = mod->words[pos + 3U];
		if (attr == OCL_FPA_NOWRITE || attr == OCL_FPA_NOREADWRITE) {
			decor->no_write = 1U;
		} else if (attr != OCL_FPA_NOCAPTURE &&
		    attr != OCL_FPA_NOALIAS &&
		    attr != OCL_FPA_ZEXT &&
		    attr != OCL_FPA_SEXT &&
		    attr != OCL_FPA_BYVAL &&
		    attr != OCL_FPA_SRET) {
			ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "unsupported SPIR-V function parameter attribute");
			return ENOTSUP;
		}
		break;

	case OCL_DEC_LINKAGE_ATTRIBUTES:
	case OCL_DEC_FP_FAST_MATH_MODE:
	case OCL_DEC_MAX_BYTE_OFFSET:
	case OCL_DEC_NO_SIGNED_WRAP:
	case OCL_DEC_NO_UNSIGNED_WRAP:
		break;

	case OCL_DEC_CONSTANT:
		decor->is_const = 1U;
		break;

	case OCL_DEC_VOLATILE:
		decor->is_volatile = 1U;
		break;

	case OCL_DEC_RESTRICT:
		decor->is_restrict = 1U;
		break;

	case OCL_DEC_NO_CONTRACTION:
		decor->no_contraction = 1U;
		break;

	default:
		ocl_diag_set(diag, OCL_OP_DECORATE, (uint32_t)pos, "unsupported SPIR-V decoration");
		return ENOTSUP;
	}

	/* Succeeded: recorded the decoration on target. */
	return 0;
}

/* Parses one SPIR-V type declaration and enforces the supported OpenCL type set. */
static int
parse_type(
	struct ocl_module *mod,
	uint32_t op,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_type *type;
	const struct ocl_type *elem;
	uint32_t id;
	uint32_t width;
	uint32_t elem_id;
	uint32_t count;
	uint32_t storage_class;
	uint32_t param_count;
	uint32_t param_type;
	uint32_t idx;
	int error;

	/* Rejects image and sampler types with a specific diagnostic. */
	if (op == OCL_OP_TYPE_IMAGE || op == OCL_OP_TYPE_SAMPLER || op == OCL_OP_TYPE_SAMPLED_IMAGE) {
		ocl_diag_set(diag, op, (uint32_t)pos, "images and samplers are not supported");
		return ENOTSUP;
	}

	/* Rejects aggregate and matrix types outside the supported set. */
	if (op == OCL_OP_TYPE_MATRIX ||
	    op == OCL_OP_TYPE_ARRAY ||
	    op == OCL_OP_TYPE_RUNTIME_ARRAY ||
	    op == OCL_OP_TYPE_STRUCT ||
	    op == OCL_OP_TYPE_OPAQUE) {
		ocl_diag_set(diag, op, (uint32_t)pos, "unsupported SPIR-V type");
		return ENOTSUP;
	}

	/* Validates the type result ID. */
	if (wc < 2U) {
		ocl_diag_set(diag, op, (uint32_t)pos, "malformed SPIR-V type instruction");
		return EINVAL;
	}

	id = mod->words[pos + 1U];
	if (id == 0U || id >= mod->bound) {
		ocl_diag_set(diag, op, (uint32_t)pos, "invalid SPIR-V type id");
		return EINVAL;
	}

	type = &mod->types[id];
	if (type->kind != OCL_TYPE_NONE) {
		ocl_diag_set(diag, op, (uint32_t)pos, "duplicate SPIR-V type id");
		return EINVAL;
	}

	/* Populates the type descriptor according to its opcode. */
	switch (op) {
	case OCL_OP_TYPE_VOID:
		if (wc != 2U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypeVoid instruction");
			return EINVAL;
		}
		type->kind = OCL_TYPE_VOID;
		break;

	case OCL_OP_TYPE_BOOL:
		if (wc != 2U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypeBool instruction");
			return EINVAL;
		}
		type->kind = OCL_TYPE_BOOL;
		type->width = 32U;
		break;

	case OCL_OP_TYPE_INT:
		if (wc != 4U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypeInt instruction");
			return EINVAL;
		}
		width = mod->words[pos + 2U];
		if (width != 32U && width != 64U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported integer width");
			return ENOTSUP;
		}
		type->kind = OCL_TYPE_INT;
		type->width = width;
		type->is_signed = mod->words[pos + 3U];
		break;

	case OCL_OP_TYPE_FLOAT:
		if (wc != 3U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypeFloat instruction");
			return EINVAL;
		}
		width = mod->words[pos + 2U];
		if (width != 32U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported float width");
			return ENOTSUP;
		}
		type->kind = OCL_TYPE_FLOAT;
		type->width = width;
		break;

	case OCL_OP_TYPE_VECTOR:
		if (wc != 4U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypeVector instruction");
			return EINVAL;
		}
		elem_id = mod->words[pos + 2U];
		count = mod->words[pos + 3U];
		if (elem_id == 0U || elem_id >= mod->bound) {
			ocl_diag_set(diag, op, (uint32_t)pos, "invalid vector element type id");
			return EINVAL;
		}
		elem = &mod->types[elem_id];
		if (elem->kind != OCL_TYPE_BOOL &&
		    elem->kind != OCL_TYPE_INT &&
		    elem->kind != OCL_TYPE_FLOAT) {
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported vector element type");
			return ENOTSUP;
		}
		if (count < 2U || count > OCL_SPV_MAX_VECTOR) {
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported vector width");
			return ENOTSUP;
		}
		type->kind = OCL_TYPE_VECTOR;
		type->elem_type = elem_id;
		type->count = count;
		type->width = elem->width;
		break;

	case OCL_OP_TYPE_POINTER:
		if (wc != 4U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypePointer instruction");
			return EINVAL;
		}
		storage_class = mod->words[pos + 2U];
		elem_id = mod->words[pos + 3U];
		if (storage_class == OCL_SC_WORKGROUP) {
			ocl_diag_set(diag, op, (uint32_t)pos, "local memory is not supported yet");
			return ENOTSUP;
		}
		if (storage_class == OCL_SC_FUNCTION || storage_class == OCL_SC_PRIVATE) {
			ocl_diag_set(diag, op, (uint32_t)pos, "private memory is not supported yet");
			return ENOTSUP;
		}
		if (storage_class == OCL_SC_GENERIC) {
			ocl_diag_set(diag, op, (uint32_t)pos, "generic address space is not supported");
			return ENOTSUP;
		}
		if (storage_class != OCL_SC_INPUT && storage_class != OCL_SC_CROSS_WORKGROUP) {
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported pointer storage class");
			return ENOTSUP;
		}
		if (elem_id == 0U || elem_id >= mod->bound || mod->types[elem_id].kind == OCL_TYPE_NONE) {
			ocl_diag_set(diag, op, (uint32_t)pos, "invalid pointer pointee type");
			return EINVAL;
		}
		type->kind = OCL_TYPE_POINTER;
		type->storage_class = storage_class;
		type->elem_type = elem_id;
		type->width = mod->address_bits;
		break;

	case OCL_OP_TYPE_FUNCTION:
		if (wc < 3U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpTypeFunction instruction");
			return EINVAL;
		}
		elem_id = mod->words[pos + 2U];
		if (elem_id == 0U || elem_id >= mod->bound || mod->types[elem_id].kind == OCL_TYPE_NONE) {
			ocl_diag_set(diag, op, (uint32_t)pos, "invalid function return type");
			return EINVAL;
		}
		param_count = wc - 3U;
		if (param_count > OCL_FRONT_MAX_ARGS) {
			ocl_diag_set(diag, op, (uint32_t)pos, "function exceeds maximum parameter count");
			return ENOTSUP;
		}
		error = ensure_fn_params_cap(mod, mod->fn_param_count + param_count);
		if (error != 0) {
			ocl_diag_set(diag, op, (uint32_t)pos, "out of memory storing function signature");
			return error;
		}
		type->kind = OCL_TYPE_FUNCTION;
		type->elem_type = elem_id;
		type->count = param_count;
		type->param_offset = mod->fn_param_count;
		for (idx = 0U; idx < param_count; idx++) {
			param_type = mod->words[pos + 3U + idx];
			if (param_type == 0U || param_type >= mod->bound || mod->types[param_type].kind == OCL_TYPE_NONE) {
				ocl_diag_set(diag, op, (uint32_t)pos, "invalid function parameter type");
				return EINVAL;
			}
			mod->fn_param_types[mod->fn_param_count] = param_type;
			mod->fn_param_count++;
		}
		break;

	default:
		ocl_diag_set(diag, op, (uint32_t)pos, "unsupported SPIR-V type");
		return ENOTSUP;
	}

	/* Succeeded: recorded the parsed type descriptor. */
	return 0;
}

/* Parses one module-scope constant or OpUndef declaration. */
static int
parse_constant(
	struct ocl_module *mod,
	uint32_t op,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_const *con;
	const struct ocl_const *comp;
	enum ocl_type_kind elem_kind;
	uint32_t type_id;
	uint32_t id;
	uint32_t width;
	uint32_t count;
	uint32_t idx;
	uint32_t comp_id;
	int error;

	/* Every constant declaration carries at least Result Type and Result ID. */
	if (wc < 3U) {
		ocl_diag_set(diag, op, (uint32_t)pos, "malformed SPIR-V constant instruction");
		return EINVAL;
	}

	/* Validates Result Type and Result ID. */
	type_id = mod->words[pos + 1U];
	id = mod->words[pos + 2U];
	if (type_id == 0U || type_id >= mod->bound || id == 0U || id >= mod->bound) {
		ocl_diag_set(diag, op, (uint32_t)pos, "invalid SPIR-V constant id");
		return EINVAL;
	}

	error = ocl_module_type_elem_info(mod, type_id, &elem_kind, &width, &count);
	if (error != 0) {
		ocl_diag_set(diag, op, (uint32_t)pos, "unsupported SPIR-V constant type");
		return error;
	}

	con = &mod->consts[id];
	kern_memset(con, 0, sizeof(*con));
	con->type_id = type_id;
	con->count = count;

	/* Decodes the constant payload according to its opcode. */
	switch (op) {
	case OCL_OP_CONSTANT_TRUE:
		if (wc != 3U || mod->types[type_id].kind != OCL_TYPE_BOOL) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpConstantTrue instruction");
			return EINVAL;
		}
		con->kind = OCL_CONST_BOOL;
		con->lo[0] = 0xFFFFFFFFU;
		break;

	case OCL_OP_CONSTANT_FALSE:
		if (wc != 3U || mod->types[type_id].kind != OCL_TYPE_BOOL) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpConstantFalse instruction");
			return EINVAL;
		}
		con->kind = OCL_CONST_BOOL;
		con->lo[0] = 0U;
		break;

	case OCL_OP_CONSTANT_NULL:
		if (wc != 3U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpConstantNull instruction");
			return EINVAL;
		}
		con->kind = OCL_CONST_NULL;
		break;

	case OCL_OP_UNDEF:
		if (wc != 3U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpUndef instruction");
			return EINVAL;
		}
		con->kind = OCL_CONST_UNDEF;
		break;

	case OCL_OP_CONSTANT:
		if (mod->types[type_id].kind != OCL_TYPE_INT && mod->types[type_id].kind != OCL_TYPE_FLOAT) {
			ocl_diag_set(diag, op, (uint32_t)pos, "OpConstant requires scalar int or float type");
			return EINVAL;
		}
		if (width == 32U) {
			if (wc != 4U) {
				ocl_diag_set(diag, op, (uint32_t)pos, "malformed 32-bit OpConstant instruction");
				return EINVAL;
			}
			con->kind = OCL_CONST_SCALAR;
			con->lo[0] = mod->words[pos + 3U];
		} else if (width == 64U) {
			if (wc != 5U) {
				ocl_diag_set(diag, op, (uint32_t)pos, "malformed 64-bit OpConstant instruction");
				return EINVAL;
			}
			con->kind = OCL_CONST_SCALAR;
			con->lo[0] = mod->words[pos + 3U];
			con->hi[0] = mod->words[pos + 4U];
		} else {
			ocl_diag_set(diag, op, (uint32_t)pos, "unsupported constant bit width");
			return ENOTSUP;
		}
		break;

	case OCL_OP_CONSTANT_COMPOSITE:
		if (mod->types[type_id].kind != OCL_TYPE_VECTOR || wc != 3U + count) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpConstantComposite instruction");
			return EINVAL;
		}
		con->kind = OCL_CONST_COMPOSITE;
		for (idx = 0U; idx < count; idx++) {
			comp_id = mod->words[pos + 3U + idx];
			if (comp_id == 0U || comp_id >= mod->bound) {
				ocl_diag_set(diag, op, (uint32_t)pos, "invalid OpConstantComposite constituent");
				return EINVAL;
			}
			comp = &mod->consts[comp_id];
			if (comp->kind == OCL_CONST_NONE || comp->count != 1U) {
				ocl_diag_set(diag, op, (uint32_t)pos, "unsupported OpConstantComposite constituent");
				return EINVAL;
			}
			con->lo[idx] = comp->lo[0];
			con->hi[idx] = comp->hi[0];
		}
		break;

	default:
		ocl_diag_set(diag, op, (uint32_t)pos, "unsupported SPIR-V constant instruction");
		return ENOTSUP;
	}

	/* Succeeded: stored the constant value. */
	return 0;
}

/* Parses one module-scope OpVariable, admitting only known Input built-ins. */
static int
parse_global_variable(
	struct ocl_module *mod,
	size_t pos,
	uint32_t wc,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_decor *decor;
	uint32_t type_id;
	uint32_t id;
	uint32_t storage_class;
	int supported;

	/* Requires result type, result ID and storage class. */
	if (wc < 4U) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "malformed OpVariable instruction");
		return EINVAL;
	}

	/* Validates variable ID and storage class. */
	type_id = mod->words[pos + 1U];
	id = mod->words[pos + 2U];
	storage_class = mod->words[pos + 3U];
	if (type_id == 0U || type_id >= mod->bound || id == 0U || id >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "invalid OpVariable id");
		return EINVAL;
	}

	/* Refuses unsupported storage classes with specific diagnostics. */
	if (storage_class == OCL_SC_WORKGROUP) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "local memory is not supported yet");
		return ENOTSUP;
	}

	if (storage_class == OCL_SC_PRIVATE || storage_class == OCL_SC_FUNCTION) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "private memory is not supported yet");
		return ENOTSUP;
	}

	if (storage_class == OCL_SC_GENERIC) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "generic address space is not supported");
		return ENOTSUP;
	}

	if (storage_class != OCL_SC_INPUT) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "unsupported global variable storage class");
		return ENOTSUP;
	}

	/* Requires an Input pointer type matching the variable's storage class. */
	if (mod->types[type_id].kind != OCL_TYPE_POINTER || mod->types[type_id].storage_class != OCL_SC_INPUT) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "OpVariable type does not match storage class");
		return EINVAL;
	}

	/* Requires a recognized BuiltIn decoration on every global Input variable. */
	decor = &mod->decors[id];
	if (decor->has_builtin == 0U) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "unsupported input variable without BuiltIn");
		return ENOTSUP;
	}

	supported = builtin_supported(decor->builtin);
	if (supported == 0) {
		ocl_diag_set(diag, OCL_OP_VARIABLE, (uint32_t)pos, "unsupported SPIR-V BuiltIn");
		return ENOTSUP;
	}

	/* Records the validated built-in input variable. */
	mod->vars[id].valid = 1U;
	mod->vars[id].type_id = type_id;
	mod->vars[id].storage_class = storage_class;
	mod->vars[id].builtin = decor->builtin;

	/* Succeeded: recorded the built-in variable. */
	return 0;
}

/* Scans one OpFunction..OpFunctionEnd span and records its parameters and body start. */
static int
parse_function_span(
	struct ocl_module *mod,
	size_t *pos_io,
	struct ocl_front_diagnostic *diag)
{
	struct ocl_func_span *span;
	const struct ocl_type *fn_type;
	size_t pos;
	uint32_t wc;
	uint32_t op;
	uint32_t result_type;
	uint32_t func_id;
	uint32_t func_type;
	uint32_t param_id;
	int error;

	/* Decodes the OpFunction header words. */
	pos = *pos_io;
	wc = mod->words[pos] >> 16;
	if (wc != 5U) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, (uint32_t)pos, "malformed OpFunction instruction");
		return EINVAL;
	}

	result_type = mod->words[pos + 1U];
	func_id = mod->words[pos + 2U];
	func_type = mod->words[pos + 4U];
	if (func_id == 0U || func_id >= mod->bound || func_type == 0U || func_type >= mod->bound) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, (uint32_t)pos, "invalid OpFunction id");
		return EINVAL;
	}

	fn_type = &mod->types[func_type];
	if (fn_type->kind != OCL_TYPE_FUNCTION || fn_type->elem_type != result_type) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, (uint32_t)pos, "OpFunction type signature mismatch");
		return EINVAL;
	}

	if (mod->func_by_id[func_id] != OCL_SPV_NO_INDEX) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, (uint32_t)pos, "duplicate OpFunction id");
		return EINVAL;
	}

	/* Reserves a slot in the function span table. */
	error = ensure_funcs_cap(mod, mod->func_count + 1U);
	if (error != 0) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, (uint32_t)pos, "out of memory recording function span");
		return error;
	}

	span = &mod->funcs[mod->func_count];
	kern_memset(span, 0, sizeof(*span));
	span->func_id = func_id;
	span->result_type = result_type;
	span->func_type = func_type;
	span->start_word = (uint32_t)pos;
	mod->func_by_id[func_id] = mod->func_count;
	mod->func_count++;

	/* Collects OpFunctionParameter declarations immediately following OpFunction. */
	pos += wc;
	while (pos < mod->word_count) {
		wc = mod->words[pos] >> 16;
		op = mod->words[pos] & 0xFFFFU;
		if (wc == 0U || pos + wc > mod->word_count) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed SPIR-V instruction length");
			return EINVAL;
		}

		if (op != OCL_OP_FUNCTION_PARAMETER)
			break;

		if (wc != 3U) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpFunctionParameter instruction");
			return EINVAL;
		}

		if (span->param_count >= OCL_FRONT_MAX_ARGS || span->param_count >= fn_type->count) {
			ocl_diag_set(diag, op, (uint32_t)pos, "OpFunctionParameter count exceeds function signature");
			return EINVAL;
		}

		param_id = mod->words[pos + 2U];
		if (param_id == 0U || param_id >= mod->bound) {
			ocl_diag_set(diag, op, (uint32_t)pos, "invalid OpFunctionParameter id");
			return EINVAL;
		}

		if (mod->words[pos + 1U] != mod->fn_param_types[fn_type->param_offset + span->param_count]) {
			ocl_diag_set(diag, op, (uint32_t)pos, "OpFunctionParameter type mismatch");
			return EINVAL;
		}

		span->param_ids[span->param_count] = param_id;
		span->param_count++;
		pos += wc;
	}

	/* Verifies that every parameter declared in OpTypeFunction appeared. */
	if (span->param_count != fn_type->count) {
		ocl_diag_set(diag, OCL_OP_FUNCTION, span->start_word, "missing OpFunctionParameter declarations");
		return EINVAL;
	}

	/* Advances to OpFunctionEnd while recording the first basic block label. */
	while (pos < mod->word_count) {
		wc = mod->words[pos] >> 16;
		op = mod->words[pos] & 0xFFFFU;
		if (wc == 0U || pos + wc > mod->word_count) {
			ocl_diag_set(diag, op, (uint32_t)pos, "malformed SPIR-V instruction length");
			return EINVAL;
		}

		if (op == OCL_OP_FUNCTION) {
			ocl_diag_set(diag, op, (uint32_t)pos, "nested OpFunction without OpFunctionEnd");
			return EINVAL;
		}

		if (op == OCL_OP_LABEL && span->body_word == 0U)
			span->body_word = (uint32_t)pos;

		if (op == OCL_OP_FUNCTION_END) {
			if (wc != 1U) {
				ocl_diag_set(diag, op, (uint32_t)pos, "malformed OpFunctionEnd instruction");
				return EINVAL;
			}
			span->end_word = (uint32_t)pos;
			*pos_io = pos + wc;
			return 0;
		}

		pos += wc;
	}

	/* Refuses an OpFunction that reaches end-of-module without OpFunctionEnd. */
	ocl_diag_set(diag, OCL_OP_FUNCTION, span->start_word, "unterminated OpFunction");
	return EINVAL;
}
