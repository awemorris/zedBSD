/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Building IR: modules, symbols, data images, aggregate layouts, functions,
 * registers, slots, blocks, operands and instruction emission.
 *
 * Symbols are numbered in first-mention order and found through a table
 * from name to number plus one.  Leaves and switch cases are sorted with an
 * insertion sort, so that equal keys keep an order that does not depend on
 * the host's qsort.
 *
 * Ownership: the module arena holds the symbols, their names, data headers,
 * functions, aggregate layouts, call descriptions and switch tables.  The
 * growable arrays inside them (data images, relocations, parameters, slots,
 * block lists, register types) and the blocks themselves are allocated with
 * malloc and released by ir_module_free.
 *
 * Design idea from: the basic-block function structure of [LLVMLR]
 * "Functions" and "Terminator Instructions", without SSA; the typed integer
 * widths and signed or unsigned operations of [WASM] 2.3.1 and 2.4.1.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/*
 * One object of a frame while ir_frame_place orders them: the fields the
 * order reads, and the object's place in the caller's array.
 */
struct frame_order {
	uint32_t scope;
	unsigned align;
	uint32_t index;
};

/*
 * The text names of the types, in enum ir_type order.
 */
static const char *const type_names[] = {
	"void", "i8", "i16", "i32", "i64", "f32", "f64", "f80", "f128", "blk", "i128"
};

/*
 * The sizes in bytes of the types, in enum ir_type order; VOID and BLK have
 * no size of their own.
 */
static const unsigned type_sizes[] = {
	0, 1, 2, 4, 8, 4, 8, 16, 16, 0, 16
};

/*
 * The text names of the operations, in enum ir_op order.  The atomic
 * operations carry a prefix so that the type and the other words of the text
 * form can follow after dots.
 */
static const char *const op_names[] = {
	"copy", "const", "slotaddr", "globaladdr",
	"add", "sub", "mul", "sdiv", "udiv", "srem", "urem",
	"and", "or", "xor", "shl", "lshr", "ashr", "neg", "not",
	"mulhu", "mulhs", "rotl",
	"fadd", "fsub", "fmul", "fdiv", "fneg",
	"icmp", "fcmp",
	"sext", "zext", "trunc",
	"sitofp", "uitofp", "fptosi", "fptoui", "fpext", "fptrunc",
	"load", "store", "memcpy", "memset", "alloca", "stacksave", "stackrestore", "frameaddr", "retaddr",
	"atomic.load", "atomic.store", "atomic.rmw", "cmpxchg", "fence",
	"call", "vastart", "vaarg", "vacopy", "vaend",
	"asm",
	"br", "cbr", "switch", "ret", "unreachable"
};

/*
 * The text names of the conditions, in enum ir_cond order.
 */
static const char *const cond_names[] = {
	"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge",
	"feq", "fne", "flt", "fle", "fgt", "fge"
};

/*
 * The text names of the memory orders, in enum ir_memory_order order.
 */
static const char *const order_names[] = {
	"relaxed", "consume", "acquire", "release", "acq_rel", "seq_cst"
};

/*
 * The text names of the read-modify-write operations, in enum ir_rmw_op
 * order.
 */
static const char *const rmw_names[] = {
	"xchg", "add", "sub", "and", "or", "xor"
};

static struct ir_block *block_alloc(struct ir_func *func);
static void symbol_index_put(struct ir_module *module, const char *name, uint32_t index);
static int leaf_compare(const struct ir_agg_leaf *left, const struct ir_agg_leaf *right);
static void leaves_sort(struct ir_agg_leaf *leaves, unsigned count);
static void cases_sort(struct ir_case *cases, unsigned count);
static int frame_order_compare(const void *left, const void *right);
static struct ir_inst *builder_append(struct ir_builder *builder, enum ir_op op, enum ir_type type);
static struct ir_symbol *symbol_of(const struct ir_module *module, uint32_t index);

/*
 * Initializes an empty module for target.
 *
 * target and diag are borrowed.  Every name of the target's runtime
 * functions becomes an undefined external function symbol marked
 * discardable, so the numbers of those symbols are the first ones.
 */
void
ir_module_init(
	struct ir_module *module,
	const struct zc_target *target,
	struct zc_diag *diag)
{
	const char *const *runtime;
	struct ir_symbol *symbol;
	uint32_t number;

	/* Starts from a clean module that borrows the target and the diagnostic sink and takes the target's default features. */
	memset(module, 0, sizeof(*module));
	module->target = target;
	module->diag = diag;
	module->features = target->default_features;

	/* No pass and no CPU are chosen yet, and the range that limits a pass covers every function. */
	module->tune = ZC_TUNE_NONE;
	module->opt_first = 1;
	module->opt_last = IR_NONE;

	/* Prepares the arena, the symbol list and the name table. */
	zc_arena_init(&module->arena, 65536);
	zc_vec_init(&module->symbols, sizeof(struct ir_symbol *));
	zc_hash_init(&module->symbol_index);
	zc_vec_init(&module->toplevel_asm, sizeof(const char *));

	/* Puts in the runtime functions a back end may call, so every module can name them. */
	runtime = target->runtime_functions;
	if (runtime == NULL)
		return;

	while (*runtime != NULL) {
		number = ir_symbol_get(module, *runtime, IR_SYM_FUNCTION);
		symbol = ir_symbol_at(module, number);

		/* Discardable: the output holds the function only if something refers to it. */
		symbol->discardable = 1;

		runtime++;
	}
}

/*
 * Frees the module: its arena, arrays, table, data images and functions.
 */
void
ir_module_free(
	struct ir_module *module)
{
	size_t symbol_number;
	size_t block_number;
	size_t region_number;
	struct ir_symbol *symbol;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_omp_region *region;

	/* Releases what each symbol owns outside the arena. */
	for (symbol_number = 0;
	     symbol_number < module->symbols.count;
	     symbol_number++) {
		symbol = symbol_of(module, (uint32_t)symbol_number);

		/* The data image and the relocation list of an object. */
		if (symbol->data != NULL) {
			zc_buf_free(&symbol->data->bytes);
			zc_vec_free(&symbol->data->relocs);
		}

		/* The lists and the blocks of a function. */
		func = symbol->func;
		if (func == NULL)
			continue;

		for (block_number = 0;
		     block_number < func->blocks.count;
		     block_number++) {
			block = *(struct ir_block **)zc_vec_at(&func->blocks, block_number);
			zc_vec_free(&block->insts);
			free(block);
		}

		zc_vec_free(&func->blocks);
		zc_vec_free(&func->params);
		zc_vec_free(&func->slots);
		zc_vec_free(&func->scopes);
		zc_vec_free(&func->vreg_types);

		/* The OpenMP regions left before outlining, with the copies of each. */
		for (region_number = 0;
		     region_number < func->omp_regions.count;
		     region_number++) {
			region = zc_vec_at(&func->omp_regions, region_number);
			zc_vec_free(&region->copies);
		}

		zc_vec_free(&func->omp_regions);
	}

	/* Releases the symbol list, the file-scope asm list, the name table and the arena. */
	zc_vec_free(&module->symbols);
	zc_vec_free(&module->toplevel_asm);
	zc_hash_free(&module->symbol_index);
	zc_arena_free(&module->arena);
}

/*
 * Appends one file-scope assembly text to the module.
 */
void
ir_module_add_asm(
	struct ir_module *module,
	const char *text,
	size_t length)
{
	const char **slot;
	char *copy;

	/* Keeps a terminated copy of the text in the module's arena. */
	copy = zc_arena_strndup(&module->arena, text, length);

	/* Puts the copy at the end of the list, which keeps the source order. */
	slot = zc_vec_push(&module->toplevel_asm);
	*slot = copy;
}

/*
 * Returns the number of the symbol named name, creating it if absent.
 *
 * A new symbol is undefined, external, of default visibility; the name is
 * copied into the module arena.
 */
uint32_t
ir_symbol_get(
	struct ir_module *module,
	const char *name,
	enum ir_symbol_kind kind)
{
	uint32_t number;
	struct ir_symbol *symbol;
	struct ir_symbol **slot;

	/* Reuses an existing symbol of the same name; a different kind is a front end bug. */
	number = ir_symbol_find(module, name);
	if (number != IR_NONE) {
		symbol = symbol_of(module, number);

		/*
		 * A runtime function the module put in only by its name gives the
		 * name to an object; a back end that calls the function then calls
		 * that name, as other compilers do.
		 */
		if (symbol->kind == IR_SYM_FUNCTION &&
		    kind == IR_SYM_OBJECT &&
		    symbol->defined == 0 &&
		    symbol->func == NULL &&
		    symbol->discardable != 0)
			symbol->kind = IR_SYM_OBJECT;

		if (symbol->kind != kind)
			zc_internal_error(__FILE__, __LINE__, "symbol requested with another kind");

		return number;
	}

	/* Creates the symbol in the arena with the defaults of an undefined reference. */
	symbol = zc_arena_alloc(&module->arena, sizeof(*symbol), 8);
	symbol->name = zc_arena_strndup(&module->arena, name, strlen(name));
	symbol->kind = kind;
	symbol->linkage = IR_LINK_EXTERNAL;
	symbol->visibility = ZC_STV_DEFAULT;

	/* Appends the symbol to the list; its position is its number. */
	slot = zc_vec_push(&module->symbols);
	*slot = symbol;
	number = (uint32_t)(module->symbols.count - 1);

	/* Records the name so that a later lookup finds the number. */
	symbol_index_put(module, symbol->name, number);

	/* Succeeded: the number of the new symbol. */
	return number;
}

/*
 * Returns the number of the symbol named name, or IR_NONE.
 */
uint32_t
ir_symbol_find(
	const struct ir_module *module,
	const char *name)
{
	void *value;
	uintptr_t stored;

	/* The table holds the number plus one, so that a missing key is not a number. */
	value = zc_hash_get(&module->symbol_index, name, strlen(name));
	if (value == NULL)
		return IR_NONE;

	/* Succeeded: undoes the plus one. */
	stored = (uintptr_t)value;
	return (uint32_t)(stored - 1);
}

/*
 * Returns the symbol numbered index; out of range is an internal error.
 */
struct ir_symbol *
ir_symbol_at(
	const struct ir_module *module,
	uint32_t index)
{
	/* A number from nowhere is a bug of the caller. */
	if (index >= module->symbols.count)
		zc_internal_error(__FILE__, __LINE__, "symbol number out of range");

	/* Succeeded: the symbol of that number. */
	return symbol_of(module, index);
}

/*
 * Returns the number of symbols of the module.
 */
uint32_t
ir_symbol_count(
	const struct ir_module *module)
{
	/* The list holds exactly the symbols. */
	return (uint32_t)module->symbols.count;
}

/*
 * Returns the number of a runtime function symbol the module was
 * initialized with (memcpy, memset, the binary128 helpers).
 */
uint32_t
ir_module_runtime_symbol(
	const struct ir_module *module,
	const char *name)
{
	const char *const *runtime;
	uint32_t number;
	int difference;

	/* Looks for the name among the functions the target lists. */
	runtime = module->target->runtime_functions;
	while (runtime != NULL && *runtime != NULL) {
		difference = strcmp(*runtime, name);
		if (difference == 0) {
			/* The module put every listed function in when it was initialized. */
			number = ir_symbol_find(module, name);
			if (number == IR_NONE)
				zc_internal_error(__FILE__, __LINE__, "runtime function symbol is missing");

			return number;
		}

		runtime++;
	}

	/* A name outside the list is a back end bug. */
	zc_internal_error(__FILE__, __LINE__, "not a runtime function of the target");
	return IR_NONE;
}

/*
 * Defines symbol as an object of size and align and returns its new data.
 *
 * The image starts empty (zero-filled, .bss); to give initial bytes the
 * caller appends exactly size bytes.
 */
struct ir_data *
ir_data_new(
	struct ir_module *module,
	uint32_t symbol,
	uint64_t size,
	unsigned align)
{
	struct ir_symbol *object;
	struct ir_data *data;

	/* Only an undefined object symbol can be given a body. */
	object = ir_symbol_at(module, symbol);
	if (object->kind != IR_SYM_OBJECT)
		zc_internal_error(__FILE__, __LINE__, "data for a symbol that is not an object");
	if (object->defined)
		zc_internal_error(__FILE__, __LINE__, "object defined twice");

	/* Creates the image: an empty byte buffer and an empty relocation list. */
	data = zc_arena_alloc(&module->arena, sizeof(*data), 8);
	zc_buf_init(&data->bytes);
	zc_vec_init(&data->relocs, sizeof(struct ir_data_reloc));

	/* Records the definition in the symbol. */
	object->defined = 1;
	object->size = size;
	object->align = align;
	object->data = data;

	/* Succeeded: the new image. */
	return data;
}

/*
 * Records that the 8 bytes at offset of an object hold the address of
 * symbol plus addend.
 */
void
ir_data_add_reloc(
	struct ir_module *module,
	struct ir_data *data,
	uint64_t offset,
	uint32_t symbol,
	int64_t addend)
{
	struct ir_data_reloc *reloc;

	/* A numbered symbol that does not exist is a bug of the caller. */
	if (symbol >= module->symbols.count)
		zc_internal_error(__FILE__, __LINE__, "relocation against a missing symbol");

	/* The pointer slot must be representable; the object's size is checked by verification. */
	if (offset > UINT64_MAX - module->target->size[ZC_CT_POINTER])
		zc_internal_error(__FILE__, __LINE__, "relocation offset out of range");

	/* Appends the relocation in the order given. */
	reloc = zc_vec_push(&data->relocs);
	reloc->offset = offset;
	reloc->symbol = symbol;
	reloc->addend = addend;
}

/*
 * Returns a new aggregate layout in the module arena.
 *
 * The leaves are copied and sorted by offset (equal offsets by type); an
 * aggregate larger than 64 bytes keeps no leaves.
 */
const struct ir_agg *
ir_agg_new(
	struct ir_module *module,
	uint64_t size,
	unsigned align,
	unsigned leaf_count,
	const struct ir_agg_leaf *leaves)
{
	struct ir_agg *agg;
	struct ir_agg_leaf *copy;

	/* Records the size and the alignment. */
	agg = zc_arena_alloc(&module->arena, sizeof(*agg), 8);
	agg->size = size;
	agg->align = align;
	agg->abi_align = align;

	/* An aggregate over 64 bytes, or one without leaves, is passed in memory and has none. */
	if (size > 64 || leaf_count == 0)
		return agg;

	/* Copies the leaves into the arena and puts them in offset order. */
	copy = zc_arena_alloc(&module->arena, (size_t)leaf_count * sizeof(*copy), 8);
	memcpy(copy, leaves, (size_t)leaf_count * sizeof(*copy));
	leaves_sort(copy, leaf_count);
	agg->leaf_count = leaf_count;
	agg->leaves = copy;

	/* Succeeded: the layout with its sorted leaves. */
	return agg;
}

/*
 * Returns the size in bytes of a value of type: 1, 2, 4, 8, 4, 8, 16, 16, and
 * 0 for VOID and BLK.
 */
unsigned
ir_type_size(
	enum ir_type type)
{
	/* A type outside the enumeration is a bug of the caller. */
	if ((unsigned)type >= ZC_COUNTOF(type_sizes))
		zc_internal_error(__FILE__, __LINE__, "type out of range");

	/* Succeeded: the size from the table. */
	return type_sizes[type];
}

/*
 * Tells whether type is I8 to I64: 1 or 0.
 */
int
ir_type_is_int(
	enum ir_type type)
{
	/* The integer types are the four between I8 and I64. */
	if (type >= IR_I8 && type <= IR_I64)
		return 1;

	/* Everything else is not an integer. */
	return 0;
}

/*
 * Tells whether type is F32 to F128: 1 or 0.
 */
int
ir_type_is_float(
	enum ir_type type)
{
	/* The floating types are the four between F32 and F128. */
	if (type >= IR_F32 && type <= IR_F128)
		return 1;

	/* Everything else is not floating. */
	return 0;
}

/*
 * Returns the IR type of a pointer value of the module's target: IR_I32 for 4-byte pointers, IR_I64 for 8-byte ones.
 */
enum ir_type
ir_pointer_type(
	const struct ir_module *module)
{
	unsigned size;

	/* The pointer's width decides: 4 bytes is an I32, 8 bytes an I64. */
	size = module->target->size[ZC_CT_POINTER];
	if (size == 4)
		return IR_I32;

	if (size != 8)
		zc_internal_error(__FILE__, __LINE__, "pointer size is neither 4 nor 8");

	return IR_I64;
}

/*
 * Returns the text name of a type: "i8" ... "f128", "blk", "void".
 */
const char *
ir_type_name(
	enum ir_type type)
{
	/* A type outside the enumeration is a bug of the caller. */
	if ((unsigned)type >= ZC_COUNTOF(type_names))
		zc_internal_error(__FILE__, __LINE__, "type out of range");

	/* Succeeded: the name from the table. */
	return type_names[type];
}

/*
 * Returns the text name of an operation: "add", ...
 */
const char *
ir_op_name(
	enum ir_op op)
{
	/* An operation outside the enumeration is a bug of the caller. */
	if ((unsigned)op >= ZC_COUNTOF(op_names))
		zc_internal_error(__FILE__, __LINE__, "operation out of range");

	/* Succeeded: the name from the table. */
	return op_names[op];
}

/*
 * Returns the text name of a condition: "eq" ... "fge".
 */
const char *
ir_cond_name(
	enum ir_cond cond)
{
	/* A condition outside the enumeration is a bug of the caller. */
	if ((unsigned)cond >= ZC_COUNTOF(cond_names))
		zc_internal_error(__FILE__, __LINE__, "condition out of range");

	/* Succeeded: the name from the table. */
	return cond_names[cond];
}

/*
 * Returns the text name of a memory order: "relaxed" ... "seq_cst".
 */
const char *
ir_order_name(
	enum ir_memory_order order)
{
	/* An order outside the enumeration is a bug of the caller. */
	if ((unsigned)order >= ZC_COUNTOF(order_names))
		zc_internal_error(__FILE__, __LINE__, "memory order out of range");

	/* Succeeded: the name from the table. */
	return order_names[order];
}

/*
 * Returns the text name of a read-modify-write operation: "xchg", "add", ...
 */
const char *
ir_rmw_name(
	enum ir_rmw_op op)
{
	/* An operation outside the enumeration is a bug of the caller. */
	if ((unsigned)op >= ZC_COUNTOF(rmw_names))
		zc_internal_error(__FILE__, __LINE__, "read-modify-write operation out of range");

	/* Succeeded: the name from the table. */
	return rmw_names[op];
}

/*
 * Defines symbol as a function and returns its new, empty body.
 *
 * Register 0 is a VOID placeholder; there are no blocks yet.
 */
struct ir_func *
ir_func_new(
	struct ir_module *module,
	uint32_t symbol,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	int variadic)
{
	struct ir_symbol *function;
	struct ir_func *func;
	enum ir_type *placeholder;
	uint32_t *root_scope;

	/* Only an undefined function symbol can be given a body. */
	function = ir_symbol_at(module, symbol);
	if (function->kind != IR_SYM_FUNCTION)
		zc_internal_error(__FILE__, __LINE__, "body for a symbol that is not a function");
	if (function->defined)
		zc_internal_error(__FILE__, __LINE__, "function defined twice");

	/* An aggregate return value needs its layout. */
	if (ret_type == IR_BLK && ret_agg == NULL)
		zc_internal_error(__FILE__, __LINE__, "aggregate return without a layout");

	/* Creates the function and records its signature. */
	func = zc_arena_alloc(&module->arena, sizeof(*func), 8);
	func->symbol = symbol;
	func->ret_type = ret_type;
	func->ret_agg = ret_agg;
	func->variadic = variadic;

	/* Prepares the lists; register 0 is a placeholder so that a register number is an index. */
	zc_vec_init(&func->params, sizeof(struct ir_param));
	zc_vec_init(&func->slots, sizeof(struct ir_slot));
	zc_vec_init(&func->blocks, sizeof(struct ir_block *));
	zc_vec_init(&func->vreg_types, sizeof(enum ir_type));
	zc_vec_init(&func->omp_regions, sizeof(struct ir_omp_region));
	placeholder = zc_vec_push(&func->vreg_types);
	*placeholder = IR_VOID;

	/* The root scope, which is its own parent. */
	zc_vec_init(&func->scopes, sizeof(uint32_t));
	root_scope = zc_vec_push(&func->scopes);
	*root_scope = 0;

	/* Records the definition in the symbol. */
	function->defined = 1;
	function->func = func;

	/* Succeeded: the new empty body. */
	return func;
}

/*
 * Returns a new register of type (not VOID or BLK).
 */
ir_vreg
ir_vreg_new(
	struct ir_func *func,
	enum ir_type type)
{
	enum ir_type *stored;

	/* A register holds a scalar; an aggregate lives in memory. */
	if (type == IR_VOID || type == IR_BLK)
		zc_internal_error(__FILE__, __LINE__, "register of a type that is not a scalar");

	/* Records the type at the index of the new register. */
	stored = zc_vec_push(&func->vreg_types);
	*stored = type;
	func->vreg_count++;

	/* Succeeded: the number of the new register. */
	return func->vreg_count;
}

/*
 * Returns the type of a register.
 */
enum ir_type
ir_vreg_type(
	const struct ir_func *func,
	ir_vreg vreg)
{
	const enum ir_type *stored;

	/* A register that was never made is a bug of the caller. */
	if (vreg == 0 || vreg > func->vreg_count)
		zc_internal_error(__FILE__, __LINE__, "register number out of range");

	/* Succeeded: the recorded type. */
	stored = zc_vec_at(&func->vreg_types, vreg);
	return *stored;
}

/*
 * Returns a new frame slot of size and align (a power of two).
 *
 * The slot starts address_taken (the safe side).  name is not copied: the
 * caller keeps it alive.
 */
uint32_t
ir_slot_new(
	struct ir_func *func,
	uint64_t size,
	unsigned align,
	const char *name)
{
	struct ir_slot *slot;

	/* Appends the slot; the front end clears address_taken for a scalar that never escapes. */
	slot = zc_vec_push(&func->slots);
	slot->size = size;
	slot->align = align;
	slot->address_taken = 1;
	slot->name = name;
	slot->scope = 0;

	/* Succeeded: the number of the new slot. */
	return (uint32_t)(func->slots.count - 1);
}

/*
 * Returns the slot numbered slot.
 */
struct ir_slot *
ir_slot_at(
	const struct ir_func *func,
	uint32_t slot)
{
	/* A slot that was never made is a bug of the caller. */
	if (slot >= func->slots.count)
		zc_internal_error(__FILE__, __LINE__, "slot number out of range");

	/* Succeeded: the slot of that number. */
	return zc_vec_at(&func->slots, slot);
}

/*
 * Returns a new scope of func, a child of the scope numbered parent.
 *
 * The new number is above every number made before, so a parent's number is
 * below its child's.
 */
uint32_t
ir_scope_new(
	struct ir_func *func,
	uint32_t parent)
{
	uint32_t *made;

	/* A child of a scope that was never made is a bug of the caller. */
	if (parent >= func->scopes.count)
		zc_internal_error(__FILE__, __LINE__, "parent scope out of range");

	/* Appends the scope. */
	made = zc_vec_push(&func->scopes);
	*made = parent;

	/* Succeeded: the number of the new scope. */
	return (uint32_t)(func->scopes.count - 1);
}

/*
 * Puts every slot and call of func back into the root scope and leaves the
 * root as its only scope.
 */
void
ir_func_clear_scopes(
	struct ir_func *func)
{
	struct ir_slot *slot;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t slot_number;
	uint32_t block_number;
	uint32_t inst_number;

	/* Every slot lives in the root, which shares space with no other. */
	for (slot_number = 0;
	     slot_number < func->slots.count;
	     slot_number++) {
		slot = ir_slot_at(func, slot_number);
		slot->scope = 0;
	}

	/* A call's scope would name a scope that is dropped. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_CALL && inst->call != NULL)
				inst->call->scope = 0;
		}
	}

	/* Keeps the root alone. */
	zc_vec_truncate(&func->scopes, 1);
}

/*
 * Places the objects of a frame from start upward by the tree of their
 * scopes and returns the end of the last byte used.
 */
uint64_t
ir_frame_place(
	struct ir_frame_object *objects,
	uint32_t count,
	const uint32_t *parents,
	uint32_t scope_count,
	uint64_t start,
	unsigned *max_align)
{
	struct frame_order *order;
	struct ir_frame_object *object;
	uint64_t *scope_end;
	uint64_t position;
	uint64_t offset;
	uint64_t largest_end;
	uint32_t index;
	uint32_t next;
	uint32_t scope;
	uint32_t parent;
	unsigned largest_align;

	/* A frame with no tree of scopes is one scope that holds every object. */
	if (parents == NULL || scope_count < 2)
		scope_count = 1;

	/* Orders the objects by scope, then by the order they are placed in within a scope. */
	order = zc_xcalloc((size_t)count + 1, sizeof(*order));
	for (index = 0;
	     index < count;
	     index++) {
		order[index].scope = 0;
		if (scope_count > 1)
			order[index].scope = objects[index].scope;

		if (order[index].scope >= scope_count)
			zc_internal_error(__FILE__, __LINE__, "frame object in a scope that does not exist");

		order[index].align = objects[index].align;
		order[index].index = index;
	}

	qsort(order, count, sizeof(*order), frame_order_compare);

	/*
	 * Places the scopes in the order of their numbers, which puts a parent
	 * before its children.  A scope starts where its parent ends, so the
	 * objects of two scopes share bytes only when neither holds the other.
	 */
	scope_end = zc_xcalloc(scope_count, sizeof(*scope_end));
	largest_end = start;
	largest_align = 1;
	next = 0;
	for (scope = 0;
	     scope < scope_count;
	     scope++) {
		position = start;
		if (scope != 0) {
			parent = parents[scope];
			if (parent >= scope)
				zc_internal_error(__FILE__, __LINE__, "a scope's parent does not come before it");

			position = scope_end[parent];
		}

		/* Places each object of the scope at the next offset that suits its alignment. */
		while (next < count && order[next].scope == scope) {
			object = &objects[order[next].index];
			next++;
			if (object->size == 0)
				continue;

			offset = zc_align_up(position, object->align);
			if (offset < position)
				zc_internal_error(__FILE__, __LINE__, "frame offset does not fit 64 bits");

			object->offset = offset;
			position = offset + object->size;
			if (object->align > largest_align)
				largest_align = object->align;
		}

		scope_end[scope] = position;
		if (position > largest_end)
			largest_end = position;
	}

	/* Hands the largest alignment to a caller that wants it. */
	if (max_align != NULL)
		*max_align = largest_align;

	free(scope_end);
	free(order);

	/* Succeeded: the end of the object that reaches furthest. */
	return largest_end;
}

/*
 * Adds a parameter and returns its number.
 *
 * A scalar parameter gets a new register; a BLK parameter gets a new
 * address-taken slot of the aggregate's size and alignment.
 */
uint32_t
ir_param_add(
	struct ir_func *func,
	enum ir_type type,
	const struct ir_agg *agg)
{
	ir_vreg vreg;
	uint32_t slot;
	struct ir_param *param;

	/* Makes the register or the slot first: they do not move the parameter list. */
	vreg = 0;
	slot = 0;
	if (type == IR_BLK) {
		/* An aggregate parameter needs its layout to size its slot. */
		if (agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate parameter without a layout");

		slot = ir_slot_new(func, agg->size, agg->align, NULL);
	} else {
		vreg = ir_vreg_new(func, type);
	}

	/* Appends the parameter. */
	param = zc_vec_push(&func->params);
	param->type = type;
	param->vreg = vreg;
	param->slot = slot;
	param->agg = agg;

	/* Succeeded: the number of the new parameter. */
	return (uint32_t)(func->params.count - 1);
}

/*
 * Returns the parameter numbered index.
 */
struct ir_param *
ir_param_at(
	const struct ir_func *func,
	uint32_t index)
{
	/* A parameter that was never added is a bug of the caller. */
	if (index >= func->params.count)
		zc_internal_error(__FILE__, __LINE__, "parameter number out of range");

	/* Succeeded: the parameter of that number. */
	return zc_vec_at(&func->params, index);
}

/*
 * Appends a new empty block to the function and returns it.
 */
struct ir_block *
ir_block_new(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_block **entry;

	/* Makes the block with its number, which is its position in the list. */
	block = block_alloc(func);

	/* Appends it to the function. */
	entry = zc_vec_push(&func->blocks);
	*entry = block;

	/* Succeeded: the new block. */
	return block;
}

/*
 * Returns the block numbered index.
 */
struct ir_block *
ir_block_at(
	const struct ir_func *func,
	uint32_t index)
{
	struct ir_block **entry;

	/* A block that was never made is a bug of the caller. */
	if (index >= func->blocks.count)
		zc_internal_error(__FILE__, __LINE__, "block number out of range");

	/* Succeeded: the block of that number. */
	entry = zc_vec_at(&func->blocks, index);
	return *entry;
}

/*
 * Returns the number of blocks of the function.
 */
uint32_t
ir_block_count(
	const struct ir_func *func)
{
	/* The list holds exactly the blocks. */
	return (uint32_t)func->blocks.count;
}

/*
 * Returns the instruction numbered index of a block.
 */
struct ir_inst *
ir_inst_at(
	const struct ir_block *block,
	uint32_t index)
{
	/* An instruction that was never emitted is a bug of the caller. */
	if (index >= block->insts.count)
		zc_internal_error(__FILE__, __LINE__, "instruction number out of range");

	/* Succeeded: the instruction of that number. */
	return zc_vec_at(&block->insts, index);
}

/*
 * Returns the number of instructions of a block.
 */
uint32_t
ir_inst_count(
	const struct ir_block *block)
{
	/* The list holds exactly the instructions. */
	return (uint32_t)block->insts.count;
}

/*
 * Returns the terminator of a block, or NULL when the block is not yet
 * closed.
 */
struct ir_inst *
ir_block_terminator(
	const struct ir_block *block)
{
	struct ir_inst *last;
	int terminator;

	/* An empty block has no terminator yet. */
	if (block->insts.count == 0)
		return NULL;

	/* Only the last instruction can close the block. */
	last = zc_vec_at(&block->insts, block->insts.count - 1);
	terminator = ir_op_is_terminator(last->op);
	if (!terminator)
		return NULL;

	/* Succeeded: the instruction that closes the block. */
	return last;
}

/*
 * Tells whether op is a terminator: 1 or 0.
 */
int
ir_op_is_terminator(
	enum ir_op op)
{
	/* The terminators are the five operations that leave the block. */
	switch (op) {
	case IR_BR:
	case IR_CBR:
	case IR_SWITCH:
	case IR_RET:
	case IR_UNREACHABLE:
		return 1;
	default:
		break;
	}

	/* Every other operation falls through to the next instruction. */
	return 0;
}

/*
 * Tells whether an instruction is a pure computation, one whose result
 * depends on its operands alone and that changes nothing else: 1 or 0.
 *
 * Constants and addresses of symbols and slots are left out: they cost one
 * instruction to make again, and sharing them would hold a register for a
 * long time.
 */
int
ir_inst_is_pure(
	const struct ir_inst *inst)
{
	/* Only operations that depend on their operands alone qualify, and only those that write a register. */
	switch (inst->op) {
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_ICMP:
	case IR_FCMP:
	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		return inst->result != 0;

	default:
		break;
	}

	/* Everything else reads or writes something besides its operands, or is not worth sharing. */
	return 0;
}

/*
 * Returns a new call description with arg_count zeroed arguments (module
 * arena).
 */
struct ir_call *
ir_call_new(
	struct ir_module *module,
	unsigned arg_count)
{
	struct ir_call *call;

	/* Makes the description and, when there are arguments, their array. */
	call = zc_arena_alloc(&module->arena, sizeof(*call), 8);
	call->arg_count = arg_count;
	call->fixed_count = arg_count;
	if (arg_count > 0)
		call->args = zc_arena_alloc(&module->arena, (size_t)arg_count * sizeof(*call->args), 8);

	/* Succeeded: the zeroed description. */
	return call;
}

/*
 * Returns a new switch table with case_count zeroed cases (module arena).
 */
struct ir_switch *
ir_switch_new(
	struct ir_module *module,
	unsigned case_count)
{
	struct ir_switch *table;

	/* Makes the table and, when there are cases, their array. */
	table = zc_arena_alloc(&module->arena, sizeof(*table), 8);
	table->case_count = case_count;
	if (case_count > 0)
		table->cases = zc_arena_alloc(&module->arena, (size_t)case_count * sizeof(*table->cases), 8);

	/* Succeeded: the zeroed table. */
	return table;
}

/*
 * Returns a new inline assembly description (module arena).
 */
struct ir_asm *
ir_asm_new(
	struct ir_module *module,
	unsigned operand_count,
	unsigned clobber_count)
{
	struct ir_asm *inline_asm;

	/* A statement past the limits is a mistake of the caller. */
	if (operand_count > IR_ASM_MAX_OPERANDS || clobber_count > IR_ASM_MAX_CLOBBERS)
		zc_internal_error(__FILE__, __LINE__, "too many inline assembly operands or clobbers");

	/* Makes the description and, when there are any, the operands and the clobbers. */
	inline_asm = zc_arena_alloc(&module->arena, sizeof(*inline_asm), 8);
	inline_asm->operand_count = operand_count;
	inline_asm->clobber_count = clobber_count;
	if (operand_count > 0)
		inline_asm->operands = zc_arena_alloc(&module->arena, (size_t)operand_count * sizeof(*inline_asm->operands), 8);

	if (clobber_count > 0)
		inline_asm->clobbers = zc_arena_alloc(&module->arena, (size_t)clobber_count * sizeof(*inline_asm->clobbers), 8);

	/* Succeeded: the zeroed description. */
	return inline_asm;
}

/*
 * Returns an empty operand.
 */
struct ir_operand
ir_opd_none(void)
{
	struct ir_operand operand;

	/* A zeroed operand has kind NONE. */
	memset(&operand, 0, sizeof(operand));

	/* Succeeded: the empty operand. */
	return operand;
}

/*
 * Returns a register operand.
 */
struct ir_operand
ir_opd_vreg(
	ir_vreg vreg)
{
	struct ir_operand operand;

	/* Names the register. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = IR_OPD_VREG;
	operand.u.vreg = vreg;

	/* Succeeded: the register operand. */
	return operand;
}

/*
 * Returns an integer immediate operand (bits read with the instruction's type).
 */
struct ir_operand
ir_opd_imm(
	uint64_t value)
{
	struct ir_operand operand;

	/* Holds the bits; the instruction's type says how many of them count. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = IR_OPD_IMM;
	operand.u.imm = value;

	/* Succeeded: the immediate operand. */
	return operand;
}

/*
 * Returns the operand "address of symbol plus offset".
 */
struct ir_operand
ir_opd_global(
	uint32_t symbol,
	int64_t offset)
{
	struct ir_operand operand;

	/* Names the symbol and the distance from its address. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = IR_OPD_GLOBAL;
	operand.u.global.symbol = symbol;
	operand.u.global.offset = offset;

	/* Succeeded: the symbol address operand. */
	return operand;
}

/*
 * Returns a block operand (terminators).
 */
struct ir_operand
ir_opd_block(
	uint32_t block)
{
	struct ir_operand operand;

	/* Names the block by its number. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = IR_OPD_BLOCK;
	operand.u.block = block;

	/* Succeeded: the block operand. */
	return operand;
}

/*
 * Initializes a builder for func with no current block.
 */
void
ir_builder_init(
	struct ir_builder *builder,
	struct ir_module *module,
	struct ir_func *func)
{
	/* A fresh builder points at the function and has no block and no location. */
	memset(builder, 0, sizeof(*builder));
	builder->module = module;
	builder->func = func;
	builder->block = NULL;
}

/*
 * Makes block the place new instructions go.
 */
void
ir_builder_set_block(
	struct ir_builder *builder,
	struct ir_block *block)
{
	/* Later instructions are appended to this block. */
	builder->block = block;
}

/*
 * Appends a zero-filled instruction of op and type to the current block.
 *
 * result stays 0: the caller sets it and the operands.  The pointer is
 * invalidated by the next append to the same block.
 */
struct ir_inst *
ir_emit(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type)
{
	struct ir_inst *inst;

	/* Appends through the checked path shared with every emitter. */
	inst = builder_append(builder, op, type);

	/* Succeeded: the new instruction, ready for its operands. */
	return inst;
}

/*
 * Emits a constant: integer in low, floating object bits in low and high.
 */
ir_vreg
ir_emit_const(
	struct ir_builder *builder,
	enum ir_type type,
	uint64_t low,
	uint64_t high)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register first; it does not move the block's instructions. */
	result = ir_vreg_new(builder->func, type);

	/* Emits the constant with its object bits. */
	inst = builder_append(builder, IR_CONST, type);
	inst->result = result;
	inst->imm_low = low;
	inst->imm_high = high;

	/* Succeeded: the register that holds the constant. */
	return result;
}

/*
 * Emits a copy of a register, immediate or symbol address.
 */
ir_vreg
ir_emit_copy(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand value)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register and emits the copy into it. */
	result = ir_vreg_new(builder->func, type);
	inst = builder_append(builder, IR_COPY, type);
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: the register holding the copy. */
	return result;
}

/*
 * Emits a binary integer or floating operation.
 */
ir_vreg
ir_emit_binary(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register and emits the operation into it. */
	result = ir_vreg_new(builder->func, type);
	inst = builder_append(builder, op, type);
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: the register holding the result. */
	return result;
}

/*
 * Emits a unary operation (IR_NEG, IR_NOT, IR_FNEG).
 */
ir_vreg
ir_emit_unary(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand value)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register and emits the operation into it. */
	result = ir_vreg_new(builder->func, type);
	inst = builder_append(builder, op, type);
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: the register holding the result. */
	return result;
}

/*
 * Emits a comparison; the result is an I32 0 or 1, type is the operands'.
 */
ir_vreg
ir_emit_compare(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_cond cond,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The truth value of a comparison is always an I32. */
	result = ir_vreg_new(builder->func, IR_I32);

	/* Emits the comparison; its type is the type of the operands. */
	inst = builder_append(builder, op, type);
	inst->cond = cond;
	inst->result = result;
	inst->a[0] = left;
	inst->a[1] = right;

	/* Succeeded: the register holding 0 or 1. */
	return result;
}

/*
 * Emits a conversion from type from to type to.
 */
ir_vreg
ir_emit_convert(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type to,
	enum ir_type from,
	struct ir_operand value)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes a register of the result type and emits the conversion into it. */
	result = ir_vreg_new(builder->func, to);
	inst = builder_append(builder, op, to);
	inst->from_type = from;
	inst->result = result;
	inst->a[0] = value;

	/* Succeeded: the register holding the converted value. */
	return result;
}

/*
 * Emits the address of a frame slot (a pointer-typed register).
 */
ir_vreg
ir_emit_slotaddr(
	struct ir_builder *builder,
	uint32_t slot)
{
	struct ir_inst *inst;
	ir_vreg result;
	enum ir_type pointer;

	/* Makes the address register and emits the operation into it. */
	pointer = ir_pointer_type(builder->module);
	result = ir_vreg_new(builder->func, pointer);
	inst = builder_append(builder, IR_SLOTADDR, pointer);
	inst->result = result;
	inst->slot = slot;

	/* Succeeded: the register holding the slot's address. */
	return result;
}

/*
 * Emits the address of a symbol plus offset (a pointer-typed register).
 */
ir_vreg
ir_emit_globaladdr(
	struct ir_builder *builder,
	uint32_t symbol,
	int64_t offset)
{
	struct ir_inst *inst;
	ir_vreg result;
	enum ir_type pointer;

	/* Makes the address register and emits the operation into it. */
	pointer = ir_pointer_type(builder->module);
	result = ir_vreg_new(builder->func, pointer);
	inst = builder_append(builder, IR_GLOBALADDR, pointer);
	inst->result = result;
	inst->a[0] = ir_opd_global(symbol, offset);

	/* Succeeded: the register holding the symbol's address. */
	return result;
}

/*
 * Emits a load of type from address + offset; flags are IR_FLAG_*.
 */
ir_vreg
ir_emit_load(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	int64_t offset,
	unsigned align,
	unsigned flags)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register and emits the load into it. */
	result = ir_vreg_new(builder->func, type);
	inst = builder_append(builder, IR_LOAD, type);
	inst->result = result;
	inst->a[0] = address;
	inst->offset = offset;
	inst->align = align;
	inst->flags = flags;

	/* Succeeded: the register holding the loaded value. */
	return result;
}

/*
 * Emits a store of value of type to address + offset; flags are IR_FLAG_*.
 */
void
ir_emit_store(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	int64_t offset,
	struct ir_operand value,
	unsigned align,
	unsigned flags)
{
	struct ir_inst *inst;

	/* Emits the store; it has no result. */
	inst = builder_append(builder, IR_STORE, type);
	inst->a[0] = address;
	inst->a[1] = value;
	inst->offset = offset;
	inst->align = align;
	inst->flags = flags;
}

/*
 * Emits a copy of size bytes from source to destination.
 */
void
ir_emit_memcpy(
	struct ir_builder *builder,
	struct ir_operand destination,
	struct ir_operand source,
	uint64_t size,
	unsigned align)
{
	struct ir_inst *inst;

	/* Emits the block copy; it has no type of its own and no result. */
	inst = builder_append(builder, IR_MEMCPY, IR_VOID);
	inst->a[0] = destination;
	inst->a[1] = source;
	inst->size = size;
	inst->align = align;
}

/*
 * Emits a fill of size bytes at destination with the low byte of byte.
 */
void
ir_emit_memset(
	struct ir_builder *builder,
	struct ir_operand destination,
	struct ir_operand byte,
	uint64_t size,
	unsigned align)
{
	struct ir_inst *inst;

	/* Emits the block fill; it has no type of its own and no result. */
	inst = builder_append(builder, IR_MEMSET, IR_VOID);
	inst->a[0] = destination;
	inst->a[1] = byte;
	inst->size = size;
	inst->align = align;
}

/*
 * Emits a stack allocation of size bytes and marks the function as calling
 * alloca.
 */
ir_vreg
ir_emit_alloca(
	struct ir_builder *builder,
	struct ir_operand size,
	unsigned align)
{
	struct ir_inst *inst;
	ir_vreg result;
	enum ir_type pointer;

	/* Makes the address register and emits the allocation into it. */
	pointer = ir_pointer_type(builder->module);
	result = ir_vreg_new(builder->func, pointer);
	inst = builder_append(builder, IR_ALLOCA, pointer);
	inst->result = result;
	inst->a[0] = size;
	inst->align = align;

	/* A frame that grows at run time needs a frame pointer in the back end. */
	builder->func->calls_alloca = 1;

	/* Succeeded: the register holding the block's address. */
	return result;
}

/*
 * Emits a save of the stack position (C99 variable-length array scopes).
 */
ir_vreg
ir_emit_stacksave(
	struct ir_builder *builder)
{
	struct ir_inst *inst;
	ir_vreg result;
	enum ir_type pointer;

	/* Makes the position register and emits the save into it. */
	pointer = ir_pointer_type(builder->module);
	result = ir_vreg_new(builder->func, pointer);
	inst = builder_append(builder, IR_STACKSAVE, pointer);
	inst->result = result;

	/* A function that moves the stack pointer this way needs a frame pointer too. */
	builder->func->calls_alloca = 1;

	/* Succeeded: the register holding the position. */
	return result;
}

/*
 * Emits a read of the frame pointer of the current function.
 */
ir_vreg
ir_emit_frameaddr(
	struct ir_builder *builder)
{
	struct ir_inst *inst;
	ir_vreg result;
	enum ir_type pointer;

	/* Makes the register and emits the read into it. */
	pointer = ir_pointer_type(builder->module);
	result = ir_vreg_new(builder->func, pointer);
	inst = builder_append(builder, IR_FRAMEADDR, pointer);
	inst->result = result;

	/* Succeeded: the register holding the frame pointer. */
	return result;
}

/*
 * Emits a read of the return address of the current function.
 */
ir_vreg
ir_emit_retaddr(
	struct ir_builder *builder)
{
	struct ir_inst *inst;
	ir_vreg result;
	enum ir_type pointer;

	/* Makes the register and emits the read into it. */
	pointer = ir_pointer_type(builder->module);
	result = ir_vreg_new(builder->func, pointer);
	inst = builder_append(builder, IR_RETADDR, pointer);
	inst->result = result;

	/* Succeeded: the register holding the return address. */
	return result;
}

/*
 * Emits a restore of a stack position from ir_emit_stacksave.
 */
void
ir_emit_stackrestore(
	struct ir_builder *builder,
	struct ir_operand position)
{
	struct ir_inst *inst;

	/* Emits the restore; it has no result. */
	inst = builder_append(builder, IR_STACKRESTORE, IR_VOID);
	inst->a[0] = position;

	/* A function that moves the stack pointer this way needs a frame pointer too. */
	builder->func->calls_alloca = 1;
}

/*
 * Emits an atomic load of type from address.
 */
ir_vreg
ir_emit_atomic_load(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	enum ir_memory_order order)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register and emits the load into it. */
	result = ir_vreg_new(builder->func, type);
	inst = builder_append(builder, IR_ATOMIC_LOAD, type);
	inst->result = result;
	inst->a[0] = address;
	inst->order = order;

	/* Succeeded: the register holding the loaded value. */
	return result;
}

/*
 * Emits an atomic store of value to address.
 */
void
ir_emit_atomic_store(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	struct ir_operand value,
	enum ir_memory_order order)
{
	struct ir_inst *inst;

	/* Emits the store; it has no result. */
	inst = builder_append(builder, IR_ATOMIC_STORE, type);
	inst->a[0] = address;
	inst->a[1] = value;
	inst->order = order;
}

/*
 * Emits an atomic read-modify-write; the result is the old value.
 */
ir_vreg
ir_emit_atomic_rmw(
	struct ir_builder *builder,
	enum ir_rmw_op op,
	enum ir_type type,
	struct ir_operand address,
	struct ir_operand value,
	enum ir_memory_order order)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* Makes the register for the old value and emits the operation. */
	result = ir_vreg_new(builder->func, type);
	inst = builder_append(builder, IR_ATOMIC_RMW, type);
	inst->result = result;
	inst->rmw_op = op;
	inst->a[0] = address;
	inst->a[1] = value;
	inst->order = order;

	/* Succeeded: the register holding the value the object had. */
	return result;
}

/*
 * Emits a compare-and-exchange; the result is an I32 1 on success.
 */
ir_vreg
ir_emit_cmpxchg(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand object,
	struct ir_operand expected,
	struct ir_operand desired,
	enum ir_memory_order order,
	enum ir_memory_order failure_order)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* The outcome is a truth value; the instruction's type is the object's. */
	result = ir_vreg_new(builder->func, IR_I32);
	inst = builder_append(builder, IR_CMPXCHG, type);
	inst->result = result;
	inst->a[0] = object;
	inst->a[1] = expected;
	inst->a[2] = desired;
	inst->order = order;
	inst->failure_order = failure_order;

	/* Succeeded: the register holding 1 when the exchange happened. */
	return result;
}

/*
 * Emits a fence; signal_only 1 makes it an atomic_signal_fence.
 */
void
ir_emit_fence(
	struct ir_builder *builder,
	enum ir_memory_order order,
	int signal_only)
{
	struct ir_inst *inst;

	/* Emits the fence with its order. */
	inst = builder_append(builder, IR_FENCE, IR_VOID);
	inst->order = order;

	/* A signal fence orders against a signal handler only, not against other threads. */
	if (signal_only)
		inst->flags |= IR_FLAG_SIGNAL_FENCE;
}

/*
 * Emits a call; returns a new register for a scalar result, 0 for VOID and
 * BLK.
 */
ir_vreg
ir_emit_call(
	struct ir_builder *builder,
	struct ir_call *call)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* A scalar result gets its register; VOID and BLK results have none. */
	result = 0;
	if (call->ret_type != IR_VOID && call->ret_type != IR_BLK)
		result = ir_vreg_new(builder->func, call->ret_type);

	/* Emits the call with its description, which keeps the scope it is made in. */
	inst = builder_append(builder, IR_CALL, call->ret_type);
	inst->result = result;
	inst->call = call;
	call->scope = builder->scope;

	/* Succeeded: the result register, or 0 when the call has no scalar result. */
	return result;
}

/*
 * Emits an inline assembly statement; it has no result.
 */
void
ir_emit_asm(
	struct ir_builder *builder,
	struct ir_asm *inline_asm,
	unsigned flags)
{
	struct ir_inst *inst;

	/* The statement keeps its description and its flags. */
	inst = builder_append(builder, IR_ASM, IR_VOID);
	inst->inline_asm = inline_asm;
	inst->flags = flags;
}

/*
 * Emits va_start on the va_list object at list.
 */
void
ir_emit_vastart(
	struct ir_builder *builder,
	struct ir_operand list)
{
	struct ir_inst *inst;

	/* Emits the start of the variable argument walk; it has no result. */
	inst = builder_append(builder, IR_VASTART, IR_VOID);
	inst->a[0] = list;
}

/*
 * Emits va_arg: a scalar returns a new register, a BLK copies the argument
 * to destination and returns 0.
 */
ir_vreg
ir_emit_vaarg(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand list,
	struct ir_operand destination,
	const struct ir_agg *agg)
{
	struct ir_inst *inst;
	ir_vreg result;

	/* A scalar argument arrives in a register; an aggregate is copied to destination. */
	result = 0;
	if (type != IR_BLK)
		result = ir_vreg_new(builder->func, type);

	/* Emits the argument fetch. */
	inst = builder_append(builder, IR_VAARG, type);
	inst->result = result;
	inst->a[0] = list;
	if (type == IR_BLK) {
		inst->a[1] = destination;
		inst->agg = agg;
	}

	/* Succeeded: the result register, or 0 for an aggregate. */
	return result;
}

/*
 * Emits va_copy between two va_list objects.
 */
void
ir_emit_vacopy(
	struct ir_builder *builder,
	struct ir_operand destination,
	struct ir_operand source)
{
	struct ir_inst *inst;

	/* Emits the copy of the walk state; it has no result. */
	inst = builder_append(builder, IR_VACOPY, IR_VOID);
	inst->a[0] = destination;
	inst->a[1] = source;
}

/*
 * Emits va_end on the va_list object at list.
 */
void
ir_emit_vaend(
	struct ir_builder *builder,
	struct ir_operand list)
{
	struct ir_inst *inst;

	/* Emits the end of the walk; it has no result. */
	inst = builder_append(builder, IR_VAEND, IR_VOID);
	inst->a[0] = list;
}

/*
 * Ends the current block with a branch to target.
 */
void
ir_emit_br(
	struct ir_builder *builder,
	struct ir_block *target)
{
	struct ir_inst *inst;

	/* Emits the jump; the block is closed by it. */
	inst = builder_append(builder, IR_BR, IR_VOID);
	inst->a[0] = ir_opd_block(target->index);
}

/*
 * Ends the current block with a conditional branch (condition I32, nonzero
 * is true).
 */
void
ir_emit_cbr(
	struct ir_builder *builder,
	struct ir_operand condition,
	struct ir_block *if_true,
	struct ir_block *if_false)
{
	struct ir_inst *inst;

	/* Emits the two-way branch; the block is closed by it. */
	inst = builder_append(builder, IR_CBR, IR_VOID);
	inst->a[0] = condition;
	inst->a[1] = ir_opd_block(if_true->index);
	inst->a[2] = ir_opd_block(if_false->index);
}

/*
 * Ends the current block with a switch.
 *
 * The cases are sorted by value as unsigned; a duplicate is an internal
 * error.
 */
void
ir_emit_switch(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand value,
	struct ir_switch *table)
{
	struct ir_inst *inst;
	unsigned index;

	/* Puts the cases in the order the rest of the tools rely on. */
	cases_sort(table->cases, table->case_count);

	/* Two cases with one value would make the switch ambiguous: the front end reports that first. */
	for (index = 1;
	     index < table->case_count;
	     index++) {
		if (table->cases[index].value == table->cases[index - 1].value)
			zc_internal_error(__FILE__, __LINE__, "duplicate case value");
	}

	/* Emits the multi-way branch; the block is closed by it. */
	inst = builder_append(builder, IR_SWITCH, type);
	inst->a[0] = value;
	inst->switch_table = table;
}

/*
 * Ends the current block with a return of value (NONE for void, the
 * aggregate's address for BLK).
 */
void
ir_emit_ret(
	struct ir_builder *builder,
	struct ir_operand value)
{
	struct ir_inst *inst;

	/* Emits the return; the block is closed by it. */
	inst = builder_append(builder, IR_RET, IR_VOID);
	inst->a[0] = value;
}

/*
 * Ends the current block with unreachable.
 */
void
ir_emit_unreachable(
	struct ir_builder *builder)
{
	/* Emits the marker for a point control never reaches; the block is closed by it. */
	builder_append(builder, IR_UNREACHABLE, IR_VOID);
}

/*
 * Ends the current block with a trap: an unreachable that makes the target's trapping instruction.
 */
void
ir_emit_trap(
	struct ir_builder *builder)
{
	struct ir_inst *inst;

	/* Emits the marker with the trap flag; the block is closed by it. */
	inst = builder_append(builder, IR_UNREACHABLE, IR_VOID);
	inst->flags |= IR_FLAG_TRAP;
}

/*
 * Computes the upper 64 bits of the 128-bit product of left and right.
 *
 * Splits each 64-bit operand into 32-bit halves so the calculation uses only
 * portable 64-bit unsigned arithmetic, then applies the two's-complement sign
 * correction when is_signed is nonzero.
 */
uint64_t
ir_mulh64(
	uint64_t left,
	uint64_t right,
	int is_signed)
{
	uint64_t left_low;
	uint64_t left_high;
	uint64_t right_low;
	uint64_t right_high;
	uint64_t low_low;
	uint64_t low_high;
	uint64_t high_low;
	uint64_t high_high;
	uint64_t middle;
	uint64_t high;

	/* Computes the four 32x32->64 partial products and sums their carries into the upper 64 bits. */
	left_low = left & (uint64_t)0xffffffffUL;
	left_high = left >> 32;
	right_low = right & (uint64_t)0xffffffffUL;
	right_high = right >> 32;
	low_low = left_low * right_low;
	low_high = left_low * right_high;
	high_low = left_high * right_low;
	high_high = left_high * right_high;
	middle = (low_low >> 32) + (low_high & (uint64_t)0xffffffffUL) + (high_low & (uint64_t)0xffffffffUL);
	high = high_high + (low_high >> 32) + (high_low >> 32) + (middle >> 32);

	/* Adjusts the unsigned high product into the signed two's-complement high product. */
	if (is_signed != 0) {
		if ((left >> 63) != 0)
			high -= right;

		if ((right >> 63) != 0)
			high -= left;
	}

	/* Succeeded: the upper 64 bits of the 128-bit product. */
	return high;
}

/* Makes a block with no instructions; the caller gives it its place in the function. */
static struct ir_block *
block_alloc(
	struct ir_func *func)
{
	struct ir_block *block;

	/* Blocks have no arena to live in, so they are released one by one with the module. */
	block = zc_xcalloc(1, sizeof(*block));
	block->index = (uint32_t)func->blocks.count;
	zc_vec_init(&block->insts, sizeof(struct ir_inst));

	/* Succeeded: the empty block. */
	return block;
}

/* Records name -> index + 1 in the module's symbol table. */
static void
symbol_index_put(
	struct ir_module *module,
	const char *name,
	uint32_t index)
{
	uintptr_t stored;

	/* The table stores the number plus one, because a table value cannot be NULL. */
	stored = (uintptr_t)index + 1;
	zc_hash_put(&module->symbol_index, name, strlen(name), (void *)stored);
}

/* Orders two leaves by offset, then by type. */
static int
leaf_compare(
	const struct ir_agg_leaf *left,
	const struct ir_agg_leaf *right)
{
	/* The lower offset comes first. */
	if (left->offset < right->offset)
		return -1;
	if (left->offset > right->offset)
		return 1;

	/* At one offset (union members) the smaller type comes first. */
	if ((int)left->type < (int)right->type)
		return -1;
	if ((int)left->type > (int)right->type)
		return 1;

	/* Equal keys: the caller keeps their given order. */
	return 0;
}

/* Insertion sort, stable. */
static void
leaves_sort(
	struct ir_agg_leaf *leaves,
	unsigned count)
{
	unsigned index;
	unsigned position;
	struct ir_agg_leaf moving;
	int order;

	/* Inserts each leaf behind the ones before it that are not greater. */
	for (index = 1;
	     index < count;
	     index++) {
		moving = leaves[index];
		position = index;
		while (position > 0) {
			order = leaf_compare(&leaves[position - 1], &moving);
			if (order <= 0)
				break;

			leaves[position] = leaves[position - 1];
			position--;
		}

		leaves[position] = moving;
	}
}

/* Insertion sort by unsigned value. */
static void
cases_sort(
	struct ir_case *cases,
	unsigned count)
{
	unsigned index;
	unsigned position;
	struct ir_case moving;

	/* Inserts each case behind the ones before it that are not greater. */
	for (index = 1;
	     index < count;
	     index++) {
		moving = cases[index];
		position = index;
		while (position > 0 && cases[position - 1].value > moving.value) {
			cases[position] = cases[position - 1];
			position--;
		}

		cases[position] = moving;
	}
}

/* Orders the objects of a frame: by scope, then the larger alignment first, then the order given. */
static int
frame_order_compare(
	const void *left,
	const void *right)
{
	const struct frame_order *first;
	const struct frame_order *second;

	first = left;
	second = right;
	if (first->scope < second->scope)
		return -1;

	if (first->scope > second->scope)
		return 1;

	if (first->align > second->align)
		return -1;

	if (first->align < second->align)
		return 1;

	if (first->index < second->index)
		return -1;

	if (first->index > second->index)
		return 1;

	/* The same object. */
	return 0;
}

/* Appends a zero-filled instruction to the builder's block and closes the block after a terminator. */
static struct ir_inst *
builder_append(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type)
{
	struct ir_inst *inst;
	struct ir_inst *closing;
	int terminator;

	/* Emitting with no current block is a front end bug. */
	if (builder->block == NULL)
		zc_internal_error(__FILE__, __LINE__, "emit with no current block");

	/* A closed block takes no more instructions. */
	closing = ir_block_terminator(builder->block);
	if (closing != NULL)
		zc_internal_error(__FILE__, __LINE__, "emit into a closed block");

	/* Appends the instruction with the builder's location. */
	inst = zc_vec_push(&builder->block->insts);
	inst->op = op;
	inst->type = type;
	inst->loc = builder->loc;

	/* A terminator ends the block, so the front end must choose the next one. */
	terminator = ir_op_is_terminator(op);
	if (terminator)
		builder->block = NULL;

	/* Succeeded: the new instruction. */
	return inst;
}

/* Returns the symbol numbered index without a range check, for the module's own walks. */
static struct ir_symbol *
symbol_of(
	const struct ir_module *module,
	uint32_t index)
{
	struct ir_symbol **entry;

	/* The list holds one pointer per symbol. */
	entry = zc_vec_at(&module->symbols, index);

	/* Succeeded: the symbol the entry points at. */
	return *entry;
}

/*
 * Returns how many operand positions an instruction has.
 */
unsigned
ir_inst_operand_count(
	const struct ir_inst *inst)
{
	unsigned count;

	count = (unsigned)ZC_COUNTOF(inst->a);

	/* A call keeps its callee, arguments and result address in its description. */
	if (inst->op == IR_CALL && inst->call != NULL)
		count += inst->call->arg_count + 2;

	/* An inline assembly statement keeps the value of every operand in its description. */
	if (inst->op == IR_ASM && inst->inline_asm != NULL)
		count += inst->inline_asm->operand_count;

	/* The number of operand positions. */
	return count;
}

/*
 * Returns the operand at a position below ir_inst_operand_count.
 */
struct ir_operand *
ir_inst_operand_at(
	struct ir_inst *inst,
	unsigned index)
{
	unsigned inline_count;

	inline_count = (unsigned)ZC_COUNTOF(inst->a);

	/* A position past the last one is a mistake of the caller. */
	if (index >= ir_inst_operand_count(inst))
		zc_internal_error(__FILE__, __LINE__, "operand index out of range");

	/* The inline operands come first. */
	if (index < inline_count)
		return &inst->a[index];

	/* The operands of an inline assembly statement follow in order. */
	index -= inline_count;
	if (inst->op == IR_ASM)
		return &inst->inline_asm->operands[index].value;

	/* The callee is the first of the call's operands. */
	if (index == 0)
		return &inst->call->callee;

	/* Then the arguments in order. */
	index--;
	if (index < inst->call->arg_count)
		return &inst->call->args[index].value;

	/* The result address of an aggregate return is the last. */
	return &inst->call->ret_address;
}

/*
 * Copies an instruction deeply into the module's arena.
 */
void
ir_inst_copy(
	struct ir_module *module,
	struct ir_inst *dst,
	const struct ir_inst *src)
{
	struct ir_call *call;
	struct ir_switch *table;
	struct ir_asm *inline_asm;
	struct ir_asm_operand *operands;
	struct ir_call_arg *args;
	struct ir_case *cases;

	/* Copying an instruction onto itself would share nothing and lose the original. */
	if (dst == src)
		zc_internal_error(__FILE__, __LINE__, "instruction copied onto itself");

	/* Every field is copied as it is; the descriptions are replaced below. */
	*dst = *src;

	/* A call has its own description and argument array. */
	if (src->call != NULL) {
		call = ir_call_new(module, src->call->arg_count);
		args = call->args;
		*call = *src->call;
		call->args = args;
		if (call->arg_count > 0)
			memcpy(call->args, src->call->args, (size_t)call->arg_count * sizeof(*call->args));
		dst->call = call;
	}

	/* An inline assembly statement has its own operand array; the text and the clobber names are shared. */
	if (src->inline_asm != NULL) {
		inline_asm = ir_asm_new(module, src->inline_asm->operand_count, 0);
		operands = inline_asm->operands;
		*inline_asm = *src->inline_asm;
		inline_asm->operands = operands;
		if (inline_asm->operand_count > 0)
			memcpy(inline_asm->operands, src->inline_asm->operands, (size_t)inline_asm->operand_count * sizeof(*inline_asm->operands));
		dst->inline_asm = inline_asm;
	}

	/* A switch has its own case table. */
	if (src->switch_table != NULL) {
		table = ir_switch_new(module, src->switch_table->case_count);
		cases = table->cases;
		*table = *src->switch_table;
		table->cases = cases;
		if (table->case_count > 0)
			memcpy(table->cases, src->switch_table->cases, (size_t)table->case_count * sizeof(*table->cases));
		dst->switch_table = table;
	}
}
