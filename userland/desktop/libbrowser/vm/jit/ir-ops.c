/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the optimizing compiler knows of the opcodes and of its own nodes
 * (ir.h): the one table of the registers each instruction reads and writes,
 * of the way control leaves it and of what it may do, and the questions the
 * other ir*.c files put to it.
 *
 * A row says "it may do anything" unless the interpreter's code of the
 * instruction and what it calls have been read and show less.  A mark that
 * is too wide only costs an optimization; one that is missing gives wrong
 * code.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

/* The operands a row reads, by number (bit k - 1 for operand k). */
#define IR_OP1		0x01U
#define IR_OP2		0x02U
#define IR_OP3		0x04U
#define IR_OP4		0x08U
#define IR_OP5		0x10U

/* What an instruction that may run any script may do, and the memory it may read and write. */
#define IR_ANY		(VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT | VM_JIT_IR_SCRIPT)
#define IR_ALL		(VM_JIT_MEM_ENV | VM_JIT_MEM_PLACE | VM_JIT_MEM_OBJECT | VM_JIT_MEM_OTHER)

/* What a typed operation that may leave to the baseline code may do; the same operands give the same answer. */
#define IR_LEAVING	(VM_JIT_IR_SAME | VM_JIT_IR_EXIT)

/* What is known of a node that is no instruction: its name in the dump, what it may do, the memory it touches. */
struct ir_node_info {
	const char *name;
	uint8_t marks;
	uint8_t mem_reads;
	uint8_t mem_writes;
};

/*
 * The nodes in the order of enum vm_jit_ir_op.  The rows from
 * VM_JIT_IR_GENERIC to VM_JIT_IR_LEAVE, but for the jump, take their marks
 * from the opcode's row instead; only their names are read here.  The typed
 * operations, after the exit, have their marks and names here.
 */
static const struct ir_node_info ir_nodes[VM_JIT_IR_OP_COUNT] = {
	{ "nothing", 0, 0, 0 },
	{ "entry", VM_JIT_IR_SAME, 0, 0 },
	{ "undefined", VM_JIT_IR_SAME, 0, 0 },
	{ "empty", VM_JIT_IR_SAME, 0, 0 },
	{ "int", VM_JIT_IR_SAME, 0, 0 },
	{ "pool", VM_JIT_IR_SAME, 0, 0 },
	{ "phi", 0, 0, 0 },
	{ "proj", 0, 0, 0 },
	{ "generic", 0, 0, 0 },
	{ "call", 0, 0, 0 },
	{ "construct", 0, 0, 0 },
	{ "loop", 0, 0, 0 },
	{ "jump", 0, 0, 0 },
	{ "branch", 0, 0, 0 },
	{ "next", 0, 0, 0 },
	{ "return", 0, 0, 0 },
	{ "throw", 0, 0, 0 },
	{ "leave", 0, 0, 0 },
	{ "exit", VM_JIT_IR_EXIT, 0, 0 },
	{ "check_int32", IR_LEAVING, 0, 0 },
	{ "check_number", IR_LEAVING, 0, 0 },
	{ "check_bool", IR_LEAVING, 0, 0 },
	{ "int32_to_double", VM_JIT_IR_SAME, 0, 0 },
	{ "double_to_int32", IR_LEAVING, 0, 0 },
	{ "wrap_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "add_int32", IR_LEAVING, 0, 0 },
	{ "sub_int32", IR_LEAVING, 0, 0 },
	{ "mul_int32", IR_LEAVING, 0, 0 },
	{ "mod_int32", IR_LEAVING, 0, 0 },
	{ "neg_int32", IR_LEAVING, 0, 0 },
	{ "add_double", VM_JIT_IR_SAME, 0, 0 },
	{ "sub_double", VM_JIT_IR_SAME, 0, 0 },
	{ "mul_double", VM_JIT_IR_SAME, 0, 0 },
	{ "div_double", VM_JIT_IR_SAME, 0, 0 },
	{ "mod_double", VM_JIT_IR_SAME, 0, 0 },
	{ "neg_double", VM_JIT_IR_SAME, 0, 0 },
	{ "and_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "or_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "xor_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "shl_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "sar_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "shr_int32", IR_LEAVING, 0, 0 },
	{ "not_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "lt_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "le_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "eq_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "lt_double", VM_JIT_IR_SAME, 0, 0 },
	{ "le_double", VM_JIT_IR_SAME, 0, 0 },
	{ "eq_double", VM_JIT_IR_SAME, 0, 0 },
	{ "not_bool", VM_JIT_IR_SAME, 0, 0 },
	{ "truth_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "truth_double", VM_JIT_IR_SAME, 0, 0 },
	{ "box_int32", VM_JIT_IR_SAME, 0, 0 },
	{ "box_bool", VM_JIT_IR_SAME, 0, 0 },
	{ "box_double", VM_JIT_IR_SAME, 0, 0 }
};

/*
 * The opcodes' table, in the order of enum vm_opcode: the opcode, the node
 * it becomes, how control leaves it, the operands it reads, the first
 * operand of a range of registers it reads, the operands of its first and
 * second result, its marks, and the memory it reads and writes.
 */
const struct vm_jit_ir_opcode vm_jit_ir_opcodes[] = {
	{ VM_OP_NOP, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, 0, 0, 0, 0, 0, 0, 0 },
	{ VM_OP_MOV, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, 0, 0, 0 },
	{ VM_OP_LOAD_CONST, VM_JIT_IR_POOL, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_LOAD_INT, VM_JIT_IR_INT, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_JUMP, VM_JIT_IR_JUMP, VM_JIT_FLOW_JUMP, 0, 0, 0, 0, 0, 0, 0 },
	{ VM_OP_JUMP_IF_TRUE, VM_JIT_IR_BRANCH, VM_JIT_FLOW_BRANCH, IR_OP1, 0, 0, 0, 0, 0, 0 },
	{ VM_OP_JUMP_IF_FALSE, VM_JIT_IR_BRANCH, VM_JIT_FLOW_BRANCH, IR_OP1, 0, 0, 0, 0, 0, 0 },
	{ VM_OP_CALL, VM_JIT_IR_CALL, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 4, 1, 0, IR_ANY | VM_JIT_IR_FRAME, IR_ALL, IR_ALL },
	{ VM_OP_RETURN, VM_JIT_IR_RETURN, VM_JIT_FLOW_END, IR_OP1, 0, 0, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP, VM_JIT_MEM_THIS, 0 },
	{ VM_OP_THROW, VM_JIT_IR_THROWS, VM_JIT_FLOW_END, IR_OP1, 0, 0, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP, 0, 0 },
	{ VM_OP_LOOP_HINT, VM_JIT_IR_LOOP, VM_JIT_FLOW_STEP, 0, 0, 0, 0, VM_JIT_IR_STOP, 0, 0 },
	{ VM_OP_ADD, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SUB, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_MUL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_LESS, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_STRICT_EQ, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_NEW_OBJECT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, 0, 0 },
	{ VM_OP_NEW_ARRAY, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, 0, 0 },
	{ VM_OP_GET_PROP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_PROP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_GET_ELEM, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_ELEM, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_GET_GLOBAL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_GLOBAL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DIV, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_MOD, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_EXP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_BIT_AND, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_BIT_OR, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_BIT_XOR, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SHL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SAR, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SHR, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_LESS_EQ, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_GREATER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_GREATER_EQ, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_LOOSE_EQ, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_INSTANCEOF, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_IN, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_NEG, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_TO_NUMBER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_BIT_NOT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_NOT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_TYPEOF, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_COLLECT | VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_INC, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEC, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_GET_GLOBAL_TYPEOF, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_GLOBAL_VAR, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_GLOBAL_FUNCTION, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DELETE_PROP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DELETE_ELEM, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DELETE_GLOBAL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_PROP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_TO_NUMERIC, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_ELEM, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_GETTER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_SETTER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SET_PROTO, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, VM_JIT_IR_STOP, 0, VM_JIT_MEM_PLACE | VM_JIT_MEM_OBJECT },
	{ VM_OP_ARRAY_PUSH, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ARRAY_HOLE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_NEW_ENV, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, 0, 0 },
	{ VM_OP_GET_ENV, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_SAME, VM_JIT_MEM_ENV, 0 },
	{ VM_OP_GET_IMPORT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_SAME, VM_JIT_MEM_ENV, 0 },
	{ VM_OP_PUT_ENV, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP4, 0, 0, 0, VM_JIT_IR_STOP, 0, VM_JIT_MEM_ENV },
	{ VM_OP_LOAD_CLOSURE_ENV, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_LOAD_THIS, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, VM_JIT_MEM_THIS, 0 },
	{ VM_OP_LOAD_CALLEE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_NEW_CLOSURE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP3, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, 0, 0 },
	{ VM_OP_CONSTRUCT, VM_JIT_IR_CONSTRUCT, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 4, 1, 0, IR_ANY | VM_JIT_IR_FRAME, IR_ALL, IR_ALL },
	{ VM_OP_FOR_IN_START, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_FOR_IN_NEXT, VM_JIT_IR_NEXT, VM_JIT_FLOW_NEXT, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_TO_PROPERTY_KEY, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_NEW_REGEXP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, VM_JIT_MEM_OTHER, VM_JIT_MEM_OTHER },
	{ VM_OP_TO_STRING, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_LOAD_EMPTY, VM_JIT_IR_EMPTY, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_CHECK_INIT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_THROW_ERROR, VM_JIT_IR_LEAVE, VM_JIT_FLOW_END, 0, 0, 0, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP, 0, 0 },
	{ VM_OP_DEFINE_GLOBAL_LEXICAL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_INIT_GLOBAL_LEXICAL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ITER_START, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ITER_NEXT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ITER_REST, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ARRAY_SPREAD, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_COPY_DATA, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_OBJECT_REST, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_CALL_ARRAY, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3 | IR_OP4, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_CONSTRUCT_ARRAY, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_CHECK_COERCIBLE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_ARGS_REST, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_MAP_ARGUMENTS, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_LOAD_NEW_TARGET, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_CLASS_SETUP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DEFINE_METHOD, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_LOAD_HOME, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, VM_JIT_MEM_OTHER, 0 },
	{ VM_OP_GET_SUPER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3 | IR_OP4, 0, 1, 3, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_LOAD_SUPER_BASE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_SUPER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3 | IR_OP4, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SET_HOME, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, VM_JIT_IR_STOP, 0, VM_JIT_MEM_OTHER },
	{ VM_OP_SUPER_CONSTRUCT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 2, 1, 0, IR_ANY, IR_ALL | VM_JIT_MEM_THIS, IR_ALL | VM_JIT_MEM_THIS },
	{ VM_OP_SUPER_CONSTRUCT_ARRAY, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL | VM_JIT_MEM_THIS, IR_ALL | VM_JIT_MEM_THIS },
	{ VM_OP_SUPER_CALL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3 | IR_OP4, 0, 1, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_CHECK_UNBOUND, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_BIND_THIS, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL | VM_JIT_MEM_THIS, IR_ALL | VM_JIT_MEM_THIS },
	{ VM_OP_NEW_PRIVATE_NAME, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, 0, 0 },
	{ VM_OP_PRIVATE_GET, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PRIVATE_SET, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PRIVATE_DEFINE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PRIVATE_COPY, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PRIVATE_IN, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_FOR_OF_NEXT, VM_JIT_IR_NEXT, VM_JIT_FLOW_NEXT, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ITER_CLOSE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SUSPEND, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP1, 0, 3, 2, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_DELEGATE_START, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DELEGATE_STEP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3 | IR_OP4, 0, 1, 5, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_SUSPEND_RESULT, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP1, 0, 3, 2, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_ASYNC_ITER_START, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP3, 0, 1, 2, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_CHECK_OBJECT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_SET_FUNCTION_NAME, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_AWAIT, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP1, 0, 3, 2, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_ASYNC_DELEGATE_START, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ASYNC_DELEGATE_CALL, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3 | IR_OP4, 0, 1, 5, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_ITER_RESULT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP3, 0, 1, 2, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_FIND_SCOPE, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, 0, 0, 1, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_TO_OBJECT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, 0, 0 },
	{ VM_OP_HAS_BINDING, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_EVAL_VARS, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_IS_EVAL, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_DIRECT_EVAL, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3 | IR_OP4, 0, 1, 0, IR_ANY | VM_JIT_IR_REFUSED, IR_ALL, IR_ALL },
	{ VM_OP_LOAD_SCRIPT_BASE, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, VM_JIT_MEM_OTHER, 0 },
	{ VM_OP_LOAD_IMPORT_LOADER, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_SAME, VM_JIT_MEM_OTHER, 0 },
	{ VM_OP_ITER_SKIP, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_PROP_STRICT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_ELEM_STRICT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_GLOBAL_STRICT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DELETE_PROP_STRICT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_DELETE_ELEM_STRICT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_PUT_SUPER_STRICT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP1 | IR_OP2 | IR_OP3 | IR_OP4, 0, 0, 0, IR_ANY, IR_ALL, IR_ALL },
	{ VM_OP_I32_CONST, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I32_ADD, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I32_SUB, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I32_MUL, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I32_LT_S, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I32_EQZ, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_BR_IF, VM_JIT_IR_NOTHING, VM_JIT_FLOW_BRANCH, IR_OP1, 0, 0, 0, VM_JIT_IR_STOP | VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I64_CONST, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_I64_ADD, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_F64_CONST, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_F64_ADD, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_F64_MUL, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2 | IR_OP3, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_BOX_I32, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_BOX_F64, VM_JIT_IR_NOTHING, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_REFUSED, 0, 0 },
	{ VM_OP_IS_NULLISH, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, IR_OP2, 0, 1, 0, VM_JIT_IR_SAME, 0, 0 },
	{ VM_OP_TEMPLATE_OBJECT, VM_JIT_IR_GENERIC, VM_JIT_FLOW_STEP, 0, 0, 1, 0, VM_JIT_IR_THROW | VM_JIT_IR_STOP | VM_JIT_IR_COLLECT, VM_JIT_MEM_OTHER, VM_JIT_MEM_OTHER }
};

/* An opcode added to the enum has to be added to the table. */
_Static_assert(sizeof(vm_jit_ir_opcodes) / sizeof(vm_jit_ir_opcodes[0]) == VM_OPCODE_COUNT,
	       "a row of the intermediate code's table for each opcode");

static int ir_from_opcode(uint32_t op);

/*
 * Tells why the optimizing compiler does not take a code unit, or 0 when it
 * makes a graph of it.  A unit longer than max_words is refused.  The first
 * reason that holds is given.
 */
uint32_t
vm_jit_ir_refusal(
	const struct vm_code *code,
	uint32_t max_words)
{
	uint32_t pc;
	uint32_t opcode;

	/* A stub has no instructions until its first call fills it. */
	if ((code->flags & VM_CODE_LAZY) != 0U)
		return VM_JIT_IR_REFUSE_LAZY;
	if (code->word_count == 0)
		return VM_JIT_IR_REFUSE_LAZY;

	/* Raw numbers are Wasm's. */
	if ((code->flags & VM_CODE_RAW) != 0U)
		return VM_JIT_IR_REFUSE_RAW;

	/* A long unit takes too much room. */
	if (code->word_count > max_words)
		return VM_JIT_IR_REFUSE_WORDS;

	/* A generator or an async function leaves its frame in the middle. */
	if ((code->flags & (VM_CODE_GENERATOR | VM_CODE_ASYNC)) != 0U)
		return VM_JIT_IR_REFUSE_SUSPEND;

	/* A handler takes throws by an edge the graph does not have. */
	if (code->handler_count != 0U)
		return VM_JIT_IR_REFUSE_HANDLER;

	/* Instruction after instruction, by each opcode's width. */
	pc = 0;
	while (pc < code->word_count) {
		/* An opcode outside the table (a unit's check makes none). */
		opcode = code->words[pc];
		if (opcode >= VM_OPCODE_COUNT)
			return VM_JIT_IR_REFUSE_OPCODE;

		/* An instruction the compiler leaves to the interpreter. */
		if ((vm_jit_ir_opcodes[opcode].marks & VM_JIT_IR_REFUSED) != 0U)
			return VM_JIT_IR_REFUSE_OPCODE;

		/* The next instruction. */
		pc += 1U + vm_opcodes[opcode].operand_count;
	}

	/* Succeeded: a graph can be made. */
	return 0;
}

/*
 * Tells what a node may do: an instruction's node by its opcode's row, any
 * other by the nodes' table.  The caller makes sure that the node's op and
 * opcode are ones of the tables (also for vm_jit_ir_mem_reads and
 * vm_jit_ir_mem_writes).
 */
uint32_t
vm_jit_ir_marks(
	const struct vm_jit_ir_node *node)
{
	int from_opcode;

	/* Which table speaks of it. */
	from_opcode = ir_from_opcode(node->op);
	if (from_opcode)
		return vm_jit_ir_opcodes[node->opcode].marks;

	/* A node that is no instruction. */
	return ir_nodes[node->op].marks;
}

/* Tells which classes of memory a node reads. */
uint32_t
vm_jit_ir_mem_reads(
	const struct vm_jit_ir_node *node)
{
	int from_opcode;

	/* Which table speaks of it. */
	from_opcode = ir_from_opcode(node->op);
	if (from_opcode)
		return vm_jit_ir_opcodes[node->opcode].mem_reads;

	/* A node that is no instruction. */
	return ir_nodes[node->op].mem_reads;
}

/* Tells which classes of memory a node writes. */
uint32_t
vm_jit_ir_mem_writes(
	const struct vm_jit_ir_node *node)
{
	int from_opcode;

	/* Which table speaks of it. */
	from_opcode = ir_from_opcode(node->op);
	if (from_opcode)
		return vm_jit_ir_opcodes[node->opcode].mem_writes;

	/* A node that is no instruction. */
	return ir_nodes[node->op].mem_writes;
}

/* Gives a node operation's name. */
const char *
vm_jit_ir_op_name(
	uint32_t op)
{
	/* A number that names no operation. */
	if (op >= VM_JIT_IR_OP_COUNT)
		return "unknown";

	/* Succeeded: the name. */
	return ir_nodes[op].name;
}

/* Tells whether a node's marks and memory are its instruction's opcode's: the instructions' nodes but the jump. */
static int
ir_from_opcode(
	uint32_t op)
{
	/* Values the frame, the unit or another node gives. */
	if (op < VM_JIT_IR_GENERIC)
		return 0;

	/* The jump added at the end of a block is no instruction of its own; the exit and the typed operations come after the instructions' nodes. */
	if (op == VM_JIT_IR_JUMP)
		return 0;
	if (op > VM_JIT_IR_LEAVE)
		return 0;

	/* An instruction's node. */
	return 1;
}
