/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Code generation independent of the target: the machine representation
 * (MIR), liveness, linear scan register allocation, frame helpers and the
 * assembly text of data and symbols.
 *
 * Each target lowers an IR function into MIR with virtual registers and
 * explicit copies to the physical registers its calling convention fixes;
 * allocation then gives every virtual register a physical register or a
 * spill slot, the target lays out the frame and writes the instructions as
 * text the assembler reads.
 */

#ifndef ZCC_CG_CG_H
#define ZCC_CG_CG_H

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

typedef uint32_t cg_reg;
#define CG_REG_NONE		0U
#define CG_VREG_BASE		256U	/* registers below are physical (target numbering 1..255) */

/*
 * What a machine instruction operand is.
 */
enum cg_operand_kind {
	CG_OPD_NONE,
	CG_OPD_REG,
	CG_OPD_IMM,
	CG_OPD_MEM,
	CG_OPD_SYM,		/* symbol + addend with a reference kind (call target, address) */
	CG_OPD_BLOCK
};

/*
 * How a symbol operand is reached: PC-relative, through the GOT or the PLT, or
 * as a TLS access of one model.
 */
enum cg_sym_ref {
	CG_REF_PCREL,		/* direct PC-relative to a local/defined symbol */
	CG_REF_GOT,		/* through the symbol's GOT slot */
	CG_REF_CALL,		/* call/jump through PLT when external */
	CG_REF_TLS_LE,		/* C11 _Thread_local: local-exec offset from the thread pointer */
	CG_REF_TLS_IE,		/* initial-exec: offset loaded from a GOT slot */
	CG_REF_TLS_GD		/* general-dynamic (or TLS descriptor) for -fPIC / -shared */
};

/* Index register extension modes for cg_mem.extend. */
#define CG_MEM_EXT_NONE		0U
#define CG_MEM_EXT_SXTW		1U
#define CG_MEM_EXT_UXTW		2U

/*
 * A memory operand: base, index, scale, extension, displacement, and a frame
 * slot or a symbol that is resolved later.
 */
struct cg_mem {
	cg_reg base;		/* CG_REG_NONE when absent */
	cg_reg index;		/* CG_REG_NONE when absent */
	unsigned scale;		/* 1, 2, 4, 8 */
	unsigned extend;	/* CG_MEM_EXT_*: 0 none, 1 sxtw, 2 uxtw */
	int64_t disp;
	int32_t slot;		/* frame slot whose offset is added to disp after frame layout; -1 none */
	uint32_t symbol;	/* module symbol + disp, PC-relative; 0 none (index + 1) */
	enum cg_sym_ref ref;
};

/*
 * One operand of a machine instruction.
 */
struct cg_operand {
	enum cg_operand_kind kind;
	unsigned size;		/* access size in bytes for REG/MEM */
	union {
		cg_reg reg;
		int64_t imm;
		struct cg_mem mem;
		struct {
			uint32_t symbol;	/* index + 1 into the module symbols */
			int64_t addend;
			enum cg_sym_ref ref;
		} sym;
		uint32_t block;
	} u;
};

#define CG_MAX_OPERANDS 4

/*
 * Where one operand of an inline assembly statement is, after the lowering
 * placed it.
 */
enum cg_asm_kind {
	CG_ASM_REG,		/* the value is in reg, size bytes of it */
	CG_ASM_MEM,		/* the memory is at the address held in reg (a general register) */
	CG_ASM_IMM		/* the constant imm */
};

/*
 * One operand of an inline assembly statement in the machine code.
 */
struct cg_asm_operand {
	enum cg_asm_kind kind;
	cg_reg reg;		/* REG, MEM: a physical register */
	unsigned size;		/* REG: the bytes written for the operand (1, 2, 4, 8; 4 or 8 for a vector register) */
	int64_t imm;		/* IMM */
};

/* The most registers one inline assembly statement reads, writes or destroys, in each list. */
#define CG_ASM_MAX_REGS		64

/*
 * An inline assembly statement in the machine code (the target's asm
 * opcode): the text its emitter expands, where each operand is, and the
 * physical registers it reads, writes and destroys.  Each register list
 * ends with CG_REG_NONE.  Register allocation sees only the three lists,
 * through the target's operand information; the text is not looked at
 * before emission.
 */
struct cg_asm {
	const char *text;		/* NUL-terminated; owned by the IR module */
	int is_basic;			/* 1: the text is written as it is */
	unsigned operand_count;
	const struct cg_asm_operand *operands;	/* function arena */
	cg_reg uses[CG_ASM_MAX_REGS + 1];
	cg_reg defs[CG_ASM_MAX_REGS + 1];
	cg_reg clobbers[CG_ASM_MAX_REGS + 1];
};

/*
 * One machine instruction of the target, with operands that may still name
 * virtual registers.
 */
struct cg_inst {
	uint32_t opcode;	/* target-specific */
	unsigned operand_count;
	struct cg_operand op[CG_MAX_OPERANDS];
	struct zc_loc loc;
	const struct cg_asm *inline_asm;	/* the target's inline assembly opcode only; NULL otherwise */
};

/*
 * One block of machine instructions and its successors.
 */
struct cg_block {
	uint32_t index;
	struct zc_vec insts;	/* struct cg_inst */
	struct zc_vec succs;	/* uint32_t block indexes, filled by cg_func_compute_cfg */
};

/*
 * One frame slot: a local object or a spill slot, placed by the target's frame
 * layout.
 */
struct cg_slot {
	uint64_t size;
	unsigned align;
	int64_t offset;		/* from the frame base register, set by the target's frame layout */
	int is_spill;
	uint32_t scope;		/* the scope of the function's scopes the slot's object lives in; 0, the root, for a slot the back end made */
};

/*
 * One function in machine form (MIR), from lowering through allocation to
 * emission.
 */
struct cg_func {
	const char *name;
	int is_global;
	unsigned visibility;
	const char *section;
	struct zc_vec blocks;	/* struct cg_block *; 0 is the entry */
	uint32_t vreg_count;	/* virtual registers CG_VREG_BASE .. CG_VREG_BASE + vreg_count - 1 */
	struct zc_vec vreg_class;	/* unsigned char register class per virtual register */
	struct zc_vec slots;	/* struct cg_slot */
	const struct zc_vec *scopes;	/* the IR function's tree of scopes (uint32_t parents) when its slots share space, else NULL; borrowed from the IR */
	uint64_t used_callee_saved;	/* bit per physical register, set by allocation */
	int has_calls;
	int needs_frame_pointer;
	unsigned target_flags;	/* bits the target's lowering sets for its frame layout (x86_64: X64_FUNC_MS_ABI) */
	uint32_t passes;	/* IR_PASS_* of the IR function; the back end makes the -O1 code for a bit that is clear */
	uint64_t frame_size;	/* bytes the function lowers the stack by, set by finish_frame: the saved registers and the frame pointer included, the return address not */
	struct zc_arena *arena;
};

/* What allocation needs to know about one operand of one instruction. */
#define CG_USE		1U
#define CG_DEF		2U
#define CG_EARLY_DEF	4U	/* defined before the uses are read (must not share a register with a use) */

/*
 * What allocation needs to know about the operands of one instruction.
 */
struct cg_operand_info {
	unsigned flags[CG_MAX_OPERANDS];	/* CG_USE / CG_DEF on REG operands; MEM base/index are always uses */
	int tied[CG_MAX_OPERANDS];		/* operand that must get the same register, or -1 (x86 two-address) */
	cg_reg fixed[CG_MAX_OPERANDS];		/* physical register required, or CG_REG_NONE */
	const cg_reg *clobbers;			/* physical registers destroyed (calls, div), CG_REG_NONE-terminated */
	const cg_reg *implicit_uses;		/* physical registers read (call argument registers), terminated */
	const cg_reg *implicit_defs;		/* physical registers written (call return registers), terminated */
	int is_terminator;			/* terminators sit together at the block's end; only the first may use a virtual register; they define none */
	int is_call;
	int is_copy;				/* a move whose source and destination may share a register with no effect (full-width moves only: never a zero-extending 32-bit move); identities are removed only for these */
};

/*
 * One register class of a target: its spill size, allocation order, spill
 * scratch registers and callee-saved set.
 */
struct cg_reg_class {
	const char *name;
	unsigned spill_size;
	const cg_reg *allocatable;	/* preference order, terminated */
	const cg_reg *scratch;		/* two registers reserved for spill reload, terminated */
	uint64_t callee_saved;		/* bit per physical register */
};

/*
 * The interface every code generator implements: lowering, operand
 * information, successors, spill code, frame layout, text emission and
 * register names.
 */
struct cg_target_ops {
	const struct zc_target *target;
	unsigned class_count;
	const struct cg_reg_class *classes;
	/*
	 * Lowers one IR function (calling convention + instruction selection) into MIR with virtual registers.
	 * Values that need a fixed register are copied into it,
	 * tied operands use the same virtual register, and one instruction reads at most two virtual
	 * registers of one class, or three when address_code is provided and two of them are the base
	 * and index of one memory operand (the spill scratch registers are two per class; a def-only
	 * register reuses one of them after the reads).
	 */
	int (*lower_function)(struct cg_func *out, const struct ir_module *module, const struct ir_func *func, struct zc_diag *diag);
	void (*operand_info)(const struct cg_inst *inst, struct cg_operand_info *info);
	/* Appends the block indexes one terminator can reach; cg calls it for every instruction whose operand_info says is_terminator (a block may end in several, e.g. jcc + jmp). */
	void (*successors)(const struct cg_inst *terminator, struct zc_vec *succs);
	/* Appends a load or a store of a physical register from or to a frame slot. */
	void (*spill_code)(struct cg_func *func, struct zc_vec *insts, cg_reg reg, unsigned reg_class, int32_t slot, int is_load);
	/* Assigns slot offsets and inserts the prologue and the epilogues. */
	void (*finish_frame)(struct cg_func *func);
	/* Writes one function's body as assembly text: labels, instructions, the data of jump tables (.p2align, .long), and (C17) the fixed padding bytes of TLS sequences only. */
	void (*emit_body)(const struct cg_func *func, const struct ir_module *module, struct zc_buf *out);
	const char *(*register_name)(cg_reg reg, unsigned size);
	/* Reorders the instructions inside the blocks of an allocated function for the CPU tune names; NULL when the target has no such pass. */
	void (*schedule)(struct cg_func *func, enum zc_tune tune);
	/* Appends instructions that compute the effective address of memory into reg; NULL when not needed. */
	void (*address_code)(struct cg_func *func, struct zc_vec *insts, cg_reg reg, const struct cg_operand *memory);
};


/*
 * A set of registers, physical and virtual, one bit each.
 */
struct cg_regset {
	uint32_t *words;
	size_t bit_count;		/* CG_VREG_BASE + vreg_count */
};

/*
 * The live registers at the block boundaries of one function.
 */
struct cg_liveness {
	uint32_t block_count;
	struct cg_regset *live_in;	/* per block */
	struct cg_regset *live_out;	/* per block */
};

/* MIR construction (cg_mir.c) */

/*
 * Initializes an empty machine function named name whose small data goes into arena.
 */
void cg_func_init(struct cg_func *func, struct zc_arena *arena, const char *name);

/*
 * Frees a machine function's blocks, instructions and tables.
 */
void cg_func_free(struct cg_func *func);

/*
 * Appends a new empty block and returns it.
 */
struct cg_block *cg_block_new(struct cg_func *func);

/*
 * Returns the block numbered index.
 */
struct cg_block *cg_block_at(const struct cg_func *func, uint32_t index);

/*
 * Returns the number of blocks.
 */
uint32_t cg_block_count(const struct cg_func *func);

/*
 * Returns a new virtual register of reg_class (numbered from CG_VREG_BASE).
 */
cg_reg cg_vreg_new(struct cg_func *func, unsigned reg_class);

/*
 * Returns the class of a virtual register.
 */
unsigned cg_vreg_class(const struct cg_func *func, cg_reg reg);

/*
 * Tells whether reg is a virtual register: 1 or 0.
 */
int cg_reg_is_virtual(cg_reg reg);

/*
 * Returns a new frame slot of size and align.
 */
uint32_t cg_slot_new(struct cg_func *func, uint64_t size, unsigned align);

/*
 * Returns the slot numbered index.
 */
struct cg_slot *cg_slot_at(const struct cg_func *func, uint32_t index);

/*
 * Returns the number of slots.
 */
uint32_t cg_slot_count(const struct cg_func *func);

/*
 * Appends an instruction with operand_count empty operands; the pointer is invalidated by the next change to the block.
 */
struct cg_inst *cg_append(struct cg_block *block, uint32_t opcode, unsigned operand_count, const struct zc_loc *loc);

/*
 * Inserts an instruction before position; the pointer is invalidated by the next change to the block.
 */
struct cg_inst *cg_insert(struct cg_block *block, uint32_t position, uint32_t opcode, unsigned operand_count, const struct zc_loc *loc);

/*
 * Returns the instruction numbered index of a block.
 */
struct cg_inst *cg_inst_at(const struct cg_block *block, uint32_t index);

/*
 * Returns the number of instructions of a block.
 */
uint32_t cg_inst_count(const struct cg_block *block);

/*
 * Returns an empty operand.
 */
struct cg_operand cg_opd_none(void);

/*
 * Returns a register operand accessed with size bytes.
 */
struct cg_operand cg_opd_reg(cg_reg reg, unsigned size);

/*
 * Returns an immediate operand.
 */
struct cg_operand cg_opd_imm(int64_t value, unsigned size);

/*
 * Returns a memory operand base + index * scale + disp.
 */
struct cg_operand cg_opd_mem(cg_reg base, cg_reg index, unsigned scale, int64_t disp, unsigned size);

/*
 * Returns a memory operand on a frame slot, resolved after frame layout.
 */
struct cg_operand cg_opd_slot(uint32_t slot, int64_t disp, unsigned size);

/*
 * Symbol = index + 1.
 */
struct cg_operand cg_opd_symmem(uint32_t symbol, int64_t disp, enum cg_sym_ref ref, unsigned size);

/*
 * Symbol = index + 1.
 */
struct cg_operand cg_opd_sym(uint32_t symbol, int64_t addend, enum cg_sym_ref ref);

/*
 * Returns a block operand.
 */
struct cg_operand cg_opd_block(uint32_t block);

/*
 * Fills every block's successors from the successors of all its terminators.
 */
void cg_func_compute_cfg(struct cg_func *func, const struct cg_target_ops *ops);

/*
 * 0, or -1.
 */
int cg_verify(const struct cg_func *func, const struct cg_target_ops *ops, int allocated, struct zc_diag *diag);

/* Register sets and liveness (cg_live.c) */

/*
 * Initializes an empty set of bit_count registers.
 */
void cg_regset_init(struct cg_regset *set, size_t bit_count);

/*
 * Frees a set's words.
 */
void cg_regset_free(struct cg_regset *set);

/*
 * Adds reg to a set.
 */
void cg_regset_add(struct cg_regset *set, cg_reg reg);

/*
 * Removes reg from a set.
 */
void cg_regset_remove(struct cg_regset *set, cg_reg reg);

/*
 * Tells whether reg is in a set: 1 or 0.
 */
int cg_regset_has(const struct cg_regset *set, cg_reg reg);

/*
 * Copies source into target (same size).
 */
void cg_regset_copy(struct cg_regset *target, const struct cg_regset *source);

/*
 * Returns whether target changed.
 */
int cg_regset_union(struct cg_regset *target, const struct cg_regset *source);

/*
 * Tells whether two sets hold the same registers: 1 or 0.
 */
int cg_regset_equal(const struct cg_regset *left, const struct cg_regset *right);

/*
 * Incl. MEM base/index, implicit, clobbers in defs.
 */
void cg_inst_regs(const struct cg_inst *inst, const struct cg_target_ops *ops, struct cg_regset *uses, struct cg_regset *defs);

/*
 * Computes the live registers at every block boundary by backward data flow to a fixed point.
 */
void cg_liveness_compute(const struct cg_func *func, const struct cg_target_ops *ops, struct cg_liveness *liveness);

/*
 * Frees the sets of a liveness result.
 */
void cg_liveness_free(struct cg_liveness *liveness);

/* Allocation (cg_ra.c) */
/*
 * 0, or -1.
 */
int cg_allocate(struct cg_func *func, const struct cg_target_ops *ops, int optimize, struct zc_diag *diag);

/* Frame helpers (cg_frame.c) */
/*
 * Offsets upward from start; returns the end.
 */
uint64_t cg_frame_assign(struct cg_func *func, uint64_t start, unsigned *max_align);

/*
 * Rewrites every slot memory operand to frame_reg + slot offset + bias + displacement.
 */
void cg_frame_resolve_slots(struct cg_func *func, cg_reg frame_reg, int64_t bias);

/*
 * Rounds value up to a multiple of align (a power of two).
 */
uint64_t cg_align_up(uint64_t value, uint64_t align);

/* Pairs of registers for 64-bit values on 32-bit targets (cg_pair.c) */
/*
 * The pair of virtual registers one 64-bit IR value lives in.
 */
struct cg_pair {
	cg_reg low;
	cg_reg high;
};

/*
 * The pairs of one function: for each IR virtual register of a pair type, the two registers that hold it.
 */
struct cg_pair_map {
	struct zc_vec pairs;		/* struct cg_pair, index = IR vreg; {0, 0} when not a pair */
	unsigned reg_class;		/* the class both halves get */
};

/*
 * Makes the pair map of ir: for each IR virtual register whose type is_pair accepts, two new virtual
 * registers of reg_class in func, the low half first.
 */
void cg_pair_map_init(struct cg_pair_map *map, struct cg_func *func, const struct ir_func *ir, unsigned reg_class, int (*is_pair)(enum ir_type type));

/*
 * Frees the map.
 */
void cg_pair_map_free(struct cg_pair_map *map);

/*
 * Returns the pair of an IR virtual register; one that is not a pair is an internal error.
 */
struct cg_pair cg_pair_of(const struct cg_pair_map *map, ir_vreg vreg);

/*
 * Tells whether an IR virtual register lives in a pair: 1 or 0.
 */
int cg_pair_is(const struct cg_pair_map *map, ir_vreg vreg);

/*
 * Returns the byte offsets of the halves of a 64-bit value in memory for the target's byte order: low 0
 * and high 4 on little endian, the reverse on big endian.
 */
void cg_pair_offsets(const struct zc_target *target, int64_t *low, int64_t *high);

/* Assembly text (cg_emit.c) */
/*
 * Writes the name of a symbol.  Only here, as in a symbol operand, symbol is the index + 1.
 */
void cg_emit_symbol_name(const struct ir_module *module, uint32_t symbol, struct zc_buf *out);

/*
 * Writes ".L<index>.<block>", where func_symbol is the 0-based index of the function's symbol in the module (what ir_symbol_find returns).
 */
void cg_emit_block_label(const struct ir_module *module, uint32_t func_symbol, uint32_t block, struct zc_buf *out);

/*
 * Writes ".L<index>.<kind><number>", e.g. ".L12.j0", where func_symbol is the 0-based index of the function's symbol.
 */
void cg_emit_local_label(const struct ir_module *module, uint32_t func_symbol, char kind, uint32_t number, struct zc_buf *out);

/*
 * Writes the section, alignment, linkage, type and label lines that open a function.  symbol is the 0-based index in the module.  The section line is written for every symbol, even when the previous one was in the same section.
 */
void cg_emit_function_begin(const struct ir_module *module, uint32_t symbol, struct zc_buf *out);

/*
 * Writes the .size line that closes a function.  symbol is the 0-based index in the module.
 */
void cg_emit_function_end(const struct ir_module *module, uint32_t symbol, struct zc_buf *out);

/*
 * Writes a defined object: section, linkage, alignment, label, bytes, zero runs and pointer words.  symbol is the 0-based index in the module.
 */
void cg_emit_data(const struct ir_module *module, uint32_t symbol, struct zc_buf *out);

/*
 * Writes what the module says of an undefined symbol: a .weak line when it is weak, and the line of its visibility
 * when that is not the default.  Any other undefined symbol writes nothing.  symbol is the 0-based index in the module.
 */
void cg_emit_reference(const struct ir_module *module, uint32_t symbol, struct zc_buf *out);

/*
 * Writes an alias: its linkage, visibility and type, and the line that
 * gives it the value of its target.
 */
void cg_emit_alias(const struct ir_module *module, uint32_t symbol, struct zc_buf *out);

/* The whole module with a given backend (cg_main.c); cg_compile uses the module's target. */
/*
 * 0, or -1.
 */
int cg_compile_with(const struct ir_module *module, const struct cg_target_ops *ops, int optimize, struct zc_buf *out, struct zc_diag *diag);

/*
 * Returns the code generator of arch, or NULL when the tools have none for it.
 */
const struct cg_target_ops *cg_target_ops_for(enum zc_arch arch);

/*
 * Returns the code generator for a module: the one of its target, in the variant its pic and features ask for; NULL
 * when the tools have none.
 *
 * A target may hold more than one operation table, for instance one that keeps a register for the
 * PIC base out of the allocatable set.  Without such a variant this is cg_target_ops_for of the module's CPU.
 */
const struct cg_target_ops *cg_target_ops_for_module(const struct ir_module *module);

/*
 * Compiles a verified module to assembly text with the module target's code
 * generator: 0, or -1 after a diagnostic.
 *
 * Functions and objects are written in symbol order; a discardable
 * internal definition is written only when something written refers to it.
 */
int cg_compile(const struct ir_module *module, int optimize, struct zc_buf *out, struct zc_diag *diag);

/* Value bit-width analysis (cg_width.c) */
/*
 * Target-dependent bit counts left in a 64-bit register by loads and narrow
 * operations: load_bits_* give the count after a load of each narrow integer
 * type, narrow_bits gives the count after a 32-bit operation, and subword_bits
 * gives the count after an 8-bit or 16-bit operation.
 */
struct cg_width_rules {
	unsigned load_bits_8;	/* bits left by a load of I8: 8 when the load clears the rest, 64 when it does not */
	unsigned load_bits_16;
	unsigned load_bits_32;
	unsigned narrow_bits;	/* bits left by an operation of I32: 32 when it clears the upper half */
	unsigned subword_bits;	/* bits left by an operation of I8 or I16: 32 when it clears the upper half, 64 when it does not */
};

/*
 * Computes for each virtual register of func (1 .. func->vreg_count) an upper
 * bound (1..64) on the number of low bits that may be nonzero in the whole
 * 64-bit machine register; free() by the caller.
 */
unsigned char *cg_width_compute(const struct ir_func *func, const struct cg_width_rules *rules);

/* Address-mode recognition (cg_address.c) */
/*
 * Base, index, scale, index extension and displacement folded into one memory
 * instruction.
 */
struct cg_mem_form {
	ir_vreg base;
	ir_vreg index;
	unsigned scale;			/* 0 when not folded; else 1, 2, 4, or 8 */
	unsigned extend;		/* CG_MEM_EXT_* */
	int64_t disp;
};

/* Target callback reporting whether (access_type, scale, extend, disp) fits one memory operand. */
typedef int (*cg_address_allow_fn)(enum ir_type access_type, unsigned scale, unsigned extend, int64_t disp, void *ctx);

/*
 * Recognizes base + index * scale + disp (with optional index extension)
 * addressing forms within each block, populates mem_form and folded_inst,
 * and updates register use counts.
 */
void cg_address_find(const struct ir_func *func, const uint32_t *block_inst_base, const unsigned *definition_count, const struct ir_inst *const *definition, const uint32_t *definition_block, const uint32_t *definition_pos, unsigned *use_count, struct cg_mem_form *mem_form, unsigned char *folded_inst, cg_address_allow_fn allow, void *ctx);

#endif
