/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The whole module through a code generator: which symbols to write (a
 * discardable internal definition only when something written refers to
 * it), each function through lowering, allocation, frame layout and
 * emission, and each object's data.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"
#include "x86_64/x64.h"
#include "riscv64/rv.h"
#include "i386/i386.h"
#include "ppc/ppc.h"
#include "m68k/m68k.h"

static int compile_function(const struct ir_module *module, const struct cg_target_ops *ops, uint32_t symbol, int optimize, struct zc_buf *out, struct zc_diag *diag);
static void mark_referenced(const struct ir_module *module, unsigned char *referenced);
static int module_has_omp_regions(const struct ir_module *module);
static void mark_from_func(const struct ir_module *module, const struct ir_func *func, unsigned char *referenced, struct zc_vec *worklist);
static void mark_from_data(const struct ir_module *module, const struct ir_data *data, unsigned char *referenced, struct zc_vec *worklist);
static void mark_symbol(const struct ir_module *module, uint32_t symbol, unsigned char *referenced, struct zc_vec *worklist);
static void mark_operand(const struct ir_module *module, const struct ir_operand *operand, unsigned char *referenced, struct zc_vec *worklist);
static int is_discardable_definition(const struct ir_symbol *symbol);
static int verify_symbols(const struct ir_module *module, const struct cg_func *machine, struct zc_diag *diag);
static int check_general_regs(const struct ir_module *module, const struct ir_func *func, const char *name, struct zc_diag *diag);
static int agg_needs_fp(const struct ir_module *module, const struct ir_agg *agg, enum ir_call_conv conv, int is_result);
static int asm_needs_fp(const struct ir_module *module, const struct ir_asm *inline_asm, const char **clobber);
static const struct zc_loc *func_loc(const struct ir_func *func);

/*
 * Returns the code generator of arch, or NULL when the tools have none for it.
 *
 * Each case is filled in by its target.
 */
const struct cg_target_ops *
cg_target_ops_for(
	enum zc_arch arch)
{
	/* Picks the code generator of the CPU. */
	switch (arch) {
	case ZC_ARCH_X86_64:
		return &x64_cg_target_ops;

	case ZC_ARCH_ARM64:
		return &a64_cg_target_ops;

	case ZC_ARCH_RISCV64:
		return &rv_cg_target_ops;

	case ZC_ARCH_I386:
		return &i386_cg_target_ops;

	case ZC_ARCH_PPC32:
		return &p32_cg_target_ops;

	case ZC_ARCH_PPC64:
		return &p64_cg_target_ops;

	case ZC_ARCH_M68K:
		return &m68k_cg_target_ops;
	}

	/* An architecture without a code generator. */
	return NULL;
}

/*
 * Returns the code generator for a module: the one of its target, in the variant its pic and features ask for.
 */
const struct cg_target_ops *
cg_target_ops_for_module(
	const struct ir_module *module)
{
	/* Position-independent i386 code keeps ebx for the global offset table pointer. */
	if (module->target->arch == ZC_ARCH_I386 && module->pic != 0)
		return &i386_cg_target_ops_pic;

	/* Position-independent 32-bit PowerPC code keeps r30 for the global offset table pointer. */
	if (module->target->arch == ZC_ARCH_PPC32 && module->pic != 0)
		return &p32_cg_target_ops_pic;

	/* The other targets have no variant: the table of the module's CPU. */
	return cg_target_ops_for(module->target->arch);
}

/*
 * Compiles a verified module to assembly text with the module target's code generator: 0, or -1 after a diagnostic.
 */
int
cg_compile(
	const struct ir_module *module,
	int optimize,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	const struct cg_target_ops *ops;
	int status;

	/* Finds the code generator of the module's CPU. */
	ops = cg_target_ops_for_module(module);
	if (ops == NULL) {
		zc_error(diag, NULL, "there is no code generator for the target %s", module->target->name);
		return -1;
	}

	/* Compiles the module with it. */
	status = cg_compile_with(module, ops, optimize, out, diag);
	if (status != 0)
		return -1;

	/* Succeeded: the module is written to out. */
	return 0;
}

/*
 * 0, or -1.
 *
 * Writes the symbols in their numbering order.  A function that fails is
 * reported and skipped, and the rest of the module goes on, so that one run
 * reports every faulty function.
 */
int
cg_compile_with(
	const struct ir_module *module,
	const struct cg_target_ops *ops,
	int optimize,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	unsigned char *referenced;
	const struct ir_symbol *symbol;
	const char *asm_text;
	size_t asm_number;
	size_t asm_length;
	uint32_t symbol_count;
	uint32_t symbol_number;
	int status;
	int function_status;
	int discardable;

	/* A function with a region must have been outlined first; stopping here is better than making serial code. */
	if (module_has_omp_regions(module))
		zc_internal_error(__FILE__, __LINE__, "a function with an OpenMP region reached the code generator before outlining");

	/* Finds out which discardable definitions and undefined symbols something written refers to. */
	symbol_count = ir_symbol_count(module);
	referenced = zc_xcalloc((size_t)symbol_count + 1, 1);
	mark_referenced(module, referenced);

	/* Writes every symbol in order. */
	status = 0;
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);

		/* A discardable internal definition nobody refers to is not written. */
		discardable = is_discardable_definition(symbol);
		if (discardable && !referenced[symbol_number])
			continue;

		/* An alias is another name of a symbol of the module. */
		if (!symbol->defined && symbol->alias != NULL) {
			cg_emit_alias(module, symbol_number, out);
			continue;
		}

		/* An undefined symbol is written for what it says of itself: weak, so a link without it still works, or a visibility.  A name nobody refers to would become a reference by its visibility alone. */
		if (!symbol->defined) {
			if (symbol->weak || referenced[symbol_number])
				cg_emit_reference(module, symbol_number, out);

			continue;
		}

		/* A defined function goes through lowering, allocation and emission. */
		if (symbol->kind == IR_SYM_FUNCTION) {
			function_status = compile_function(module, ops, symbol_number, optimize, out, diag);
			if (function_status != 0)
				status = -1;

			continue;
		}

		/* A defined object is written as data. */
		cg_emit_data(module, symbol_number, out);
	}

	/* Releases the marks. */
	free(referenced);

	/*
	 * Writes the file-scope asm texts as they are, in source order.  The first
	 * starts in the code section, not in the one of the symbol written last;
	 * each later one starts where the one before it ended.
	 */
	if (module->toplevel_asm.count != 0)
		zc_buf_puts(out, "\t.text\n");

	for (asm_number = 0;
	     asm_number < module->toplevel_asm.count;
	     asm_number++) {
		asm_text = *(const char *const *)zc_vec_at(&module->toplevel_asm, asm_number);
		asm_length = strlen(asm_text);
		zc_buf_append(out, asm_text, asm_length);

		/* The next statement has to start on a line of its own. */
		if (asm_length == 0 || asm_text[asm_length - 1] != '\n')
			zc_buf_putc(out, '\n');
	}

	/* Reports whether any function failed. */
	if (status != 0)
		return -1;

	/* Succeeded: the whole module is written. */
	return 0;
}

/* Compiles one IR function to text through lowering, allocation, frame layout and emission. */
static int
compile_function(
	const struct ir_module *module,
	const struct cg_target_ops *ops,
	uint32_t symbol,
	int optimize,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	const struct ir_symbol *entry;
	struct zc_arena arena;
	struct cg_func machine;
	struct zc_buf text;
	unsigned class_number;
	int warnings_are_errors;
	int status;
	int failed;

	/* Gives the function an arena of its own, freed with the function. */
	entry = ir_symbol_at(module, symbol);
	if (entry->func == NULL)
		zc_internal_error(__FILE__, __LINE__, "defined function without a body");

	zc_arena_init(&arena, 0);
	cg_func_init(&machine, &arena, entry->name);
	machine.is_global = (entry->linkage == IR_LINK_EXTERNAL);
	machine.visibility = entry->visibility;
	machine.section = entry->section;
	machine.passes = entry->func->passes;

	/* The frame shares slots of different scopes only when the function's set asks for it. */
	machine.scopes = NULL;
	if ((entry->func->passes & IR_PASS_SLOT_SHARE) != 0)
		machine.scopes = &entry->func->scopes;

	zc_buf_init(&text);

	/* Code that keeps to the general registers has no floating-point value. */
	failed = 0;
	if ((module->features & ZC_FEAT_GENERAL_REGS_ONLY) != 0) {
		status = check_general_regs(module, entry->func, entry->name, diag);
		if (status != 0)
			failed = 1;
	}

	/* Lowers the function into machine form: the calling convention and the instruction selection. */
	if (!failed) {
		status = ops->lower_function(&machine, module, entry->func, diag);
		if (status != 0)
			failed = 1;
	}

	/* Checks what the target produced before anything relies on it. */
	if (!failed) {
		status = cg_verify(&machine, ops, 0, diag);
		if (status != 0)
			failed = 1;
	}

	if (!failed) {
		status = verify_symbols(module, &machine, diag);
		if (status != 0)
			failed = 1;
	}

	/* Finds the flow between the blocks and assigns registers. */
	if (!failed) {
		cg_func_compute_cfg(&machine, ops);
		status = cg_allocate(&machine, ops, optimize, diag);
		if (status != 0)
			failed = 1;
	}

	/* A function that asked for every callee-saved register to be saved has the prologue save them all. */
	if (!failed && entry->func->saves_all_callee_saved) {
		for (class_number = 0;
		     class_number < ops->class_count && (class_number == 0 || (module->features & ZC_FEAT_GENERAL_REGS_ONLY) == 0);
		     class_number++)
			machine.used_callee_saved |= ops->classes[class_number].callee_saved;
	}

	/* Lays out the frame and checks that nothing is left to resolve. */
	if (!failed) {
		ops->finish_frame(&machine);
		status = cg_verify(&machine, ops, 1, diag);
		if (status != 0)
			failed = 1;
	}

	/* Orders the instructions of each block for the CPU the module is tuned for, and checks the function again. */
	if (!failed &&
	    (machine.passes & IR_PASS_SCHEDULE) != 0 &&
	    module->tune != ZC_TUNE_NONE &&
	    ops->schedule != NULL) {
		ops->schedule(&machine, module->tune);
		status = cg_verify(&machine, ops, 1, diag);
		if (status != 0)
			failed = 1;
	}

	/* Warns of a frame larger than -Wframe-larger-than= allows, before the function is written; -Werror=frame-larger-than= makes this warning an error. */
	if (!failed &&
	    module->has_frame_limit &&
	    machine.frame_size > module->frame_limit) {
		warnings_are_errors = diag->warnings_are_errors;
		if (module->frame_limit_is_error)
			diag->warnings_are_errors = 1;

		zc_warning(diag, func_loc(entry->func), "%s: the stack frame of %lu bytes is larger than the limit of %lu", entry->name, (unsigned long)machine.frame_size, (unsigned long)module->frame_limit);
		diag->warnings_are_errors = warnings_are_errors;
	}

	/* Writes the function: its opening lines, its body and its size. */
	if (!failed) {
		cg_emit_function_begin(module, symbol, &text);
		ops->emit_body(&machine, module, &text);
		cg_emit_function_end(module, symbol, &text);
		zc_buf_append(out, text.data, text.length);
	}

	/* Releases the function's memory. */
	zc_buf_free(&text);
	cg_func_free(&machine);
	zc_arena_free(&arena);

	/* Reports a function that could not be compiled. */
	if (failed)
		return -1;

	/* Succeeded: the function's text is in out. */
	return 0;
}

/* Tells whether a defined function of the module still holds an OpenMP region. */
static int
module_has_omp_regions(
	const struct ir_module *module)
{
	const struct ir_symbol *symbol;
	uint32_t symbol_count;
	uint32_t symbol_number;

	/* Looks at the body of each defined function. */
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (symbol->func != NULL && symbol->func->omp_regions.count != 0)
			return 1;
	}

	/* No function has a region. */
	return 0;
}

/* Marks the discardable definitions and the undefined symbols that something written refers to. */
static void
mark_referenced(
	const struct ir_module *module,
	unsigned char *referenced)
{
	const struct ir_symbol *symbol;
	struct zc_vec worklist;
	uint32_t symbol_count;
	uint32_t symbol_number;
	uint32_t pending;
	int discardable;

	/* The symbols whose references still have to be followed wait in a list. */
	zc_vec_init(&worklist, sizeof(uint32_t));

	/* Follows the references of everything that is written whatever else happens: the definitions that are not discardable. */
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (!symbol->defined)
			continue;

		discardable = is_discardable_definition(symbol);
		if (discardable)
			continue;

		if (symbol->func != NULL)
			mark_from_func(module, symbol->func, referenced, &worklist);

		if (symbol->data != NULL)
			mark_from_data(module, symbol->data, referenced, &worklist);
	}

	/* Follows the references of each discardable definition that turned out to be needed, which may need more of them. */
	while (worklist.count > 0) {
		pending = *(uint32_t *)zc_vec_at(&worklist, worklist.count - 1);
		zc_vec_truncate(&worklist, worklist.count - 1);
		symbol = ir_symbol_at(module, pending);

		if (symbol->func != NULL)
			mark_from_func(module, symbol->func, referenced, &worklist);

		if (symbol->data != NULL)
			mark_from_data(module, symbol->data, referenced, &worklist);
	}

	/* Releases the list. */
	zc_vec_free(&worklist);
}

/* Marks the discardable definitions one function refers to. */
static void
mark_from_func(
	const struct ir_module *module,
	const struct ir_func *func,
	unsigned char *referenced,
	struct zc_vec *worklist)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_call *call;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned operand_number;
	unsigned argument_number;

	/* Looks at every operand of every instruction. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);

			for (operand_number = 0;
			     operand_number < 3;
			     operand_number++)
				mark_operand(module, &inst->a[operand_number], referenced, worklist);

			/* An inline assembly statement may name a symbol in any of its operands. */
			if (inst->op == IR_ASM && inst->inline_asm != NULL) {
				for (operand_number = 0;
				     operand_number < inst->inline_asm->operand_count;
				     operand_number++)
					mark_operand(module, &inst->inline_asm->operands[operand_number].value, referenced, worklist);
			}

			/* A call names its target, its arguments and the place of an aggregate result. */
			call = inst->call;
			if (inst->op != IR_CALL || call == NULL)
				continue;

			mark_operand(module, &call->callee, referenced, worklist);
			mark_operand(module, &call->ret_address, referenced, worklist);
			for (argument_number = 0;
			     argument_number < call->arg_count;
			     argument_number++)
				mark_operand(module, &call->args[argument_number].value, referenced, worklist);
		}
	}
}

/* Marks the discardable definitions one object's data refers to. */
static void
mark_from_data(
	const struct ir_module *module,
	const struct ir_data *data,
	unsigned char *referenced,
	struct zc_vec *worklist)
{
	const struct ir_data_reloc *reloc;
	size_t reloc_number;

	/* Every pointer word of the object names a symbol. */
	for (reloc_number = 0;
	     reloc_number < data->relocs.count;
	     reloc_number++) {
		reloc = zc_vec_at(&data->relocs, reloc_number);
		mark_symbol(module, reloc->symbol, referenced, worklist);
	}
}

/* Marks the symbol an operand names, if it names one. */
static void
mark_operand(
	const struct ir_module *module,
	const struct ir_operand *operand,
	unsigned char *referenced,
	struct zc_vec *worklist)
{
	/* Only the address of a symbol is a reference. */
	if (operand->kind != IR_OPD_GLOBAL)
		return;

	/* Marks that symbol. */
	mark_symbol(module, operand->u.global.symbol, referenced, worklist);
}

/* Marks an undefined symbol or a discardable definition as referenced, and queues the latter when it is seen for the first time. */
static void
mark_symbol(
	const struct ir_module *module,
	uint32_t symbol,
	unsigned char *referenced,
	struct zc_vec *worklist)
{
	const struct ir_symbol *entry;
	uint32_t *pending;
	int discardable;

	/* An undefined symbol refers to nothing itself. */
	entry = ir_symbol_at(module, symbol);
	if (!entry->defined) {
		referenced[symbol] = 1;
		return;
	}

	/* Any other symbol that is not a discardable definition is written anyway. */
	discardable = is_discardable_definition(entry);
	if (!discardable)
		return;

	/* A symbol already marked has had its references followed. */
	if (referenced[symbol])
		return;

	/* Marks the symbol and queues it so that what it refers to is marked too. */
	referenced[symbol] = 1;
	pending = zc_vec_push(worklist);
	*pending = symbol;
}

/* Tells whether a symbol is a definition with internal linkage that may be dropped when nothing refers to it. */
static int
is_discardable_definition(
	const struct ir_symbol *symbol)
{
	/* Only a definition can be dropped; an undefined symbol writes nothing anyway. */
	if (!symbol->defined)
		return 0;

	/* The mark means nothing for a symbol with external linkage: it may be used from other objects. */
	if (symbol->linkage != IR_LINK_INTERNAL)
		return 0;

	/* The program or the front end must have marked it as droppable, and the program must not have asked to keep it. */
	if (!symbol->discardable)
		return 0;

	if (symbol->keep)
		return 0;

	/* Succeeded: an internal discardable definition. */
	return 1;
}

/* Checks the symbol numbers of a function's operands against the module, which the machine function alone cannot do. */
static int
verify_symbols(
	const struct ir_module *module,
	const struct cg_func *machine,
	struct zc_diag *diag)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_operand *operand;
	uint32_t symbol_count;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	uint32_t symbol;

	/* A symbol operand holds the symbol's number plus one, a memory operand the same or zero for none. */
	symbol_count = ir_symbol_count(module);
	for (block_number = 0;
	     block_number < cg_block_count(machine);
	     block_number++) {
		block = cg_block_at(machine, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				operand = &inst->op[position];
				symbol = 0;

				if (operand->kind == CG_OPD_SYM)
					symbol = operand->u.sym.symbol;

				if (operand->kind == CG_OPD_MEM)
					symbol = operand->u.mem.symbol;

				if (symbol > symbol_count) {
					zc_error(diag, &inst->loc, "%s: operand %u names a symbol that does not exist", machine->name, position);
					return -1;
				}
			}
		}
	}

	/* Succeeded: every symbol operand names a symbol of the module. */
	return 0;
}

/*
 * Tells whether an aggregate passed by value under the convention conv, or
 * returned when is_result is 1, travels in a floating-point or vector register:
 * 1 or 0.
 *
 * The answer is the classification of the target's calling convention, so a
 * floating-point member alone does not count: on x86_64 an eightbyte that also
 * holds an integer is INTEGER, an aggregate over 16 bytes is in memory and a
 * long double is passed in memory but comes back in st(0); on arm64 only a
 * homogeneous floating-point aggregate goes to V registers.  i386 passes and
 * returns every aggregate in memory or in general registers.
 *
 * On riscv64 a float or double member alone does count.  The back end follows
 * lp64d, which puts such members in floating registers, and code kept to the
 * general registers, soft-float lp64 among it, has no other convention to
 * follow.  An aggregate over 64 bytes has no leaves here and travels by its
 * address in both conventions.
 */
static int
agg_needs_fp(
	const struct ir_module *module,
	const struct ir_agg *agg,
	enum ir_call_conv conv,
	int is_result)
{
	struct x64_classification x64;
	struct a64_classification a64;
	unsigned index;

	if (agg == NULL)
		return 0;
	switch (module->target->arch) {
	case ZC_ARCH_X86_64:
		/* The Microsoft convention passes and returns an aggregate in a general register or by its address. */
		if (conv == IR_CC_MS_X64)
			return 0;
		x64_classify_agg(agg, &x64);
		if (x64.is_x87 || x64.is_complex_x87)
			return is_result;
		for (index = 0; index < x64.eightbyte_count; index++) {
			if (x64.classes[index] == X64_CLASS_SSE || x64.classes[index] == X64_CLASS_SSEUP)
				return 1;
		}
		return 0;
	case ZC_ARCH_ARM64:
		a64_classify(IR_BLK, agg, &a64);
		return a64.kind == A64_ARG_HFA || a64.kind == A64_ARG_FPR;
	case ZC_ARCH_RISCV64:
		/* The leaves list the members of nested structs, arrays and unions too. */
		for (index = 0; index < agg->leaf_count; index++) {
			if (agg->leaves[index].type == IR_F32 || agg->leaves[index].type == IR_F64)
				return 1;
		}
		return 0;
	default:
		return 0;
	}
}

/*
 * Tells whether an inline assembly statement uses a floating-point or vector
 * register: 1 or 0.  *clobber is the clobber that names one, or NULL when an
 * operand is in one.  A register letter of the vector kind ("x" on x86_64,
 * "w" on arm64) is what gives an operand the type F32 or F64; a clobber is a
 * canonical name of the target's table, xmm<N> or v<N> for a vector register
 * and ft<N>, fs<N> or fa<N> for a floating-point register of riscv64.
 */
static int
asm_needs_fp(
	const struct ir_module *module,
	const struct ir_asm *inline_asm,
	const char **clobber)
{
	const char *name;
	unsigned number;
	int refused;

	*clobber = NULL;
	for (number = 0; number < inline_asm->operand_count; number++) {
		if (ir_type_is_float(inline_asm->operands[number].type))
			return 1;
	}
	for (number = 0; number < inline_asm->clobber_count; number++) {
		name = inline_asm->clobbers[number];
		if (name == NULL)
			continue;
		refused = 0;
		if (module->target->arch == ZC_ARCH_X86_64 && strncmp(name, "xmm", 3) == 0)
			refused = 1;
		if (module->target->arch == ZC_ARCH_ARM64 && name[0] == 'v')
			refused = 1;
		if (module->target->arch == ZC_ARCH_RISCV64 && (strncmp(name, "ft", 2) == 0 || strncmp(name, "fs", 2) == 0 || strncmp(name, "fa", 2) == 0))
			refused = 1;
		if (refused != 0) {
			*clobber = name;
			return 1;
		}
	}
	return 0;
}

/* Returns the place of the first instruction of a function that has one, for a diagnostic about the whole function, or NULL. */
static const struct zc_loc *
func_loc(
	const struct ir_func *func)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	for (block_number = 0; block_number < ir_block_count(func); block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0; inst_number < ir_inst_count(block); inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->loc.file != NULL)
				return &inst->loc;
		}
	}
	return NULL;
}

/* Refuses a function that needs a floating-point register under -mgeneral-regs-only: 0, or -1 after a diagnostic. */
static int
check_general_regs(
	const struct ir_module *module,
	const struct ir_func *func,
	const char *name,
	struct zc_diag *diag)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_param *param;
	const char *clobber;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned number;

	if (ir_type_is_float(func->ret_type) || agg_needs_fp(module, func->ret_agg, func->call_conv, 1)) {
		zc_error(diag, func_loc(func), "%s: a floating-point result is not allowed without the floating-point registers (-mgeneral-regs-only or -mno-sse)", name);
		return -1;
	}
	for (number = 0; number < func->params.count; number++) {
		param = ir_param_at(func, number);
		if (ir_type_is_float(param->type) || agg_needs_fp(module, param->agg, func->call_conv, 0)) {
			zc_error(diag, func_loc(func), "%s: a floating-point parameter is not allowed without the floating-point registers (-mgeneral-regs-only or -mno-sse)", name);
			return -1;
		}
	}
	for (block_number = 0; block_number < ir_block_count(func); block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0; inst_number < ir_inst_count(block); inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (ir_type_is_float(inst->type) || ir_type_is_float(inst->from_type) || agg_needs_fp(module, inst->agg, IR_CC_DEFAULT, 0))
				goto refused;
			if (inst->op == IR_ASM && inst->inline_asm != NULL && asm_needs_fp(module, inst->inline_asm, &clobber)) {
				/* An operand would be given a vector register, and the frame would save a clobbered callee-saved one with a floating-point instruction, or not at all. */
				if (clobber != NULL)
					zc_error(diag, &inst->loc, "%s: the asm clobber '%s' is not allowed without the floating-point registers (-mgeneral-regs-only or -mno-sse)", name, clobber);
				else
					zc_error(diag, &inst->loc, "%s: an asm operand in a floating-point register is not allowed without the floating-point registers (-mgeneral-regs-only or -mno-sse)", name);
				return -1;
			}
			if (inst->op != IR_CALL)
				continue;
			if (ir_type_is_float(inst->call->ret_type) || agg_needs_fp(module, inst->call->ret_agg, inst->call->call_conv, 1))
				goto refused;
			for (number = 0; number < inst->call->arg_count; number++) {
				if (ir_type_is_float(inst->call->args[number].type) || agg_needs_fp(module, inst->call->args[number].agg, inst->call->call_conv, 0))
					goto refused;
			}
		}
	}
	return 0;

refused:
	zc_error(diag, &inst->loc, "%s: floating-point code is not allowed without the floating-point registers (-mgeneral-regs-only or -mno-sse)", name);
	return -1;
}
