/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebAssembly's code units (vm/raw.h), one line each:
 *
 *	VM_RAW_OPERATION(name, words, operands)
 *
 * words is how many words the instruction has (0 for one whose length
 * depends on its own count).  operands says what the words hold, one token a
 * word, apart by spaces.  The first token is the register in the high half
 * of the first word, and every other token is a whole word: two register
 * halves (the low one first) or one number.
 *
 *	d	a number register the instruction writes
 *	r	a number register the instruction reads
 *	e	a reference register the instruction writes
 *	s	a reference register the instruction reads
 *	x	a v128 the instruction writes, in two number registers: the one named and the next
 *	y	a v128 the instruction reads
 *	-	an unused half or field, which is zero
 *	I	an immediate
 *	J	a branch target: the difference from the instruction's start
 *	G	the number of a global of numbers
 *	H	the number of a global of references
 *	F	the number of a function
 *	T	the number of a table
 *	L	the number of an element segment
 *	D	the number of a data segment
 *	X	the number of a tag
 *	C	the check is the operation's own
 *
 * The number registers are the first raw_numbers of a frame, the reference
 * registers the others (struct vm_code); the check lets no operation read or
 * write a register of the other kind.  An i32 value is in the low 32 bits of
 * a register, with the high ones zero.
 *
 * The operations from MEMORY_GROW on (VM_RAW_HOST_FIRST) are the host's: the
 * loop hands them to the host of the instance.
 */

/*
 * Control: ENTER zeroes the count number registers from a, BR_TABLE's targets
 * are count + 1 (the last for every other index).  RETURN's results, as many
 * as its unit's shape says, are the number registers from a and the reference
 * registers from the low half of the second word (the high half is zero).
 */
VM_RAW_OPERATION(ENTER, 2, "C")
VM_RAW_OPERATION(JUMP, 2, "- J")
VM_RAW_OPERATION(BR_IF, 2, "r J")
VM_RAW_OPERATION(BR_UNLESS, 2, "r J")
VM_RAW_OPERATION(BR_TABLE, 0, "C")
VM_RAW_OPERATION(RETURN, 2, "C")
VM_RAW_OPERATION(UNREACHABLE, 1, "-")

/*
 * A comparison of two i32s and the branch on it in one instruction: taken when
 * the comparison of a and the second word's register holds.
 */
VM_RAW_OPERATION(BR_I32_EQ, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_NE, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_LT_S, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_LT_U, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_GT_S, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_GT_U, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_LE_S, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_LE_U, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_GE_S, 3, "r r- J")
VM_RAW_OPERATION(BR_I32_GE_U, 3, "r r- J")

/*
 * Calls, of a function of the instance's.  CALL takes and gives numbers only:
 * a is the first register of the arguments and of the results, the second
 * word the number of each (arguments, then results), the third the function.
 * CALL_WIDE has references too: a and the second word as CALL's, the third
 * the number of reference arguments and results, the fourth the first register
 * of those (the high half zero), the fifth the function.
 */
VM_RAW_OPERATION(CALL, 3, "C")
VM_RAW_OPERATION(CALL_WIDE, 5, "C")

/*
 * Calls through a table: the function is the table's item at the index in a
 * number register, of the function type of the number.  CALL_INDIRECT: a and
 * the second word as CALL's, the third the index's register (the high half
 * zero), the fourth the type, the fifth the table.  CALL_INDIRECT_WIDE: a and
 * the second and third words as CALL_WIDE's, the fourth the first register of
 * the references and the index's register, the fifth the type, the sixth the
 * table.
 */
VM_RAW_OPERATION(CALL_INDIRECT, 5, "C")
VM_RAW_OPERATION(CALL_INDIRECT_WIDE, 6, "C")

/*
 * Calls in the place of a return: the callee's frame takes the running one's
 * place, and its results go where the running one's would.  The words are
 * those of the call of the same name; the results' counts are the unit's own.
 */
VM_RAW_OPERATION(RETURN_CALL, 3, "C")
VM_RAW_OPERATION(RETURN_CALL_WIDE, 5, "C")
VM_RAW_OPERATION(RETURN_CALL_INDIRECT, 5, "C")
VM_RAW_OPERATION(RETURN_CALL_INDIRECT_WIDE, 6, "C")

/* Values.  SELECT takes the first of its two registers when the third is not zero, the second when it is. */
VM_RAW_OPERATION(MOVE, 2, "d r-")
VM_RAW_OPERATION(CONST32, 2, "d I")
VM_RAW_OPERATION(CONST64, 3, "d I I")
VM_RAW_OPERATION(SELECT, 3, "d rr r-")
VM_RAW_OPERATION(GLOBAL_GET, 2, "d G")
VM_RAW_OPERATION(GLOBAL_SET, 2, "r G")

/* i32. */
VM_RAW_OPERATION(I32_ADD, 2, "d rr")
VM_RAW_OPERATION(I32_SUB, 2, "d rr")
VM_RAW_OPERATION(I32_MUL, 2, "d rr")
VM_RAW_OPERATION(I32_DIV_S, 2, "d rr")
VM_RAW_OPERATION(I32_DIV_U, 2, "d rr")
VM_RAW_OPERATION(I32_REM_S, 2, "d rr")
VM_RAW_OPERATION(I32_REM_U, 2, "d rr")
VM_RAW_OPERATION(I32_AND, 2, "d rr")
VM_RAW_OPERATION(I32_OR, 2, "d rr")
VM_RAW_OPERATION(I32_XOR, 2, "d rr")
VM_RAW_OPERATION(I32_SHL, 2, "d rr")
VM_RAW_OPERATION(I32_SHR_S, 2, "d rr")
VM_RAW_OPERATION(I32_SHR_U, 2, "d rr")
VM_RAW_OPERATION(I32_ROTL, 2, "d rr")
VM_RAW_OPERATION(I32_ROTR, 2, "d rr")
VM_RAW_OPERATION(I32_EQ, 2, "d rr")
VM_RAW_OPERATION(I32_NE, 2, "d rr")
VM_RAW_OPERATION(I32_LT_S, 2, "d rr")
VM_RAW_OPERATION(I32_LT_U, 2, "d rr")
VM_RAW_OPERATION(I32_GT_S, 2, "d rr")
VM_RAW_OPERATION(I32_GT_U, 2, "d rr")
VM_RAW_OPERATION(I32_LE_S, 2, "d rr")
VM_RAW_OPERATION(I32_LE_U, 2, "d rr")
VM_RAW_OPERATION(I32_GE_S, 2, "d rr")
VM_RAW_OPERATION(I32_GE_U, 2, "d rr")
VM_RAW_OPERATION(I32_EQZ, 2, "d r-")
VM_RAW_OPERATION(I32_CLZ, 2, "d r-")
VM_RAW_OPERATION(I32_CTZ, 2, "d r-")
VM_RAW_OPERATION(I32_POPCNT, 2, "d r-")
VM_RAW_OPERATION(I32_EXTEND8_S, 2, "d r-")
VM_RAW_OPERATION(I32_EXTEND16_S, 2, "d r-")

/*
 * i32 with an immediate on the right: the third word.  A subtraction of a
 * constant is an addition of its negation (modulo 2 to the 32nd power).
 */
VM_RAW_OPERATION(I32_ADD_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_MUL_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_AND_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_OR_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_XOR_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_SHL_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_SHR_S_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_SHR_U_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_ROTL_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_EQ_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_NE_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_LT_S_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_LT_U_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_GT_S_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_GT_U_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_LE_S_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_LE_U_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_GE_S_IMM, 3, "d r- I")
VM_RAW_OPERATION(I32_GE_U_IMM, 3, "d r- I")

/* i64; a comparison's and eqz's result is an i32. */
VM_RAW_OPERATION(I64_ADD, 2, "d rr")
VM_RAW_OPERATION(I64_SUB, 2, "d rr")
VM_RAW_OPERATION(I64_MUL, 2, "d rr")
VM_RAW_OPERATION(I64_DIV_S, 2, "d rr")
VM_RAW_OPERATION(I64_DIV_U, 2, "d rr")
VM_RAW_OPERATION(I64_REM_S, 2, "d rr")
VM_RAW_OPERATION(I64_REM_U, 2, "d rr")
VM_RAW_OPERATION(I64_AND, 2, "d rr")
VM_RAW_OPERATION(I64_OR, 2, "d rr")
VM_RAW_OPERATION(I64_XOR, 2, "d rr")
VM_RAW_OPERATION(I64_SHL, 2, "d rr")
VM_RAW_OPERATION(I64_SHR_S, 2, "d rr")
VM_RAW_OPERATION(I64_SHR_U, 2, "d rr")
VM_RAW_OPERATION(I64_ROTL, 2, "d rr")
VM_RAW_OPERATION(I64_ROTR, 2, "d rr")
VM_RAW_OPERATION(I64_EQ, 2, "d rr")
VM_RAW_OPERATION(I64_NE, 2, "d rr")
VM_RAW_OPERATION(I64_LT_S, 2, "d rr")
VM_RAW_OPERATION(I64_LT_U, 2, "d rr")
VM_RAW_OPERATION(I64_GT_S, 2, "d rr")
VM_RAW_OPERATION(I64_GT_U, 2, "d rr")
VM_RAW_OPERATION(I64_LE_S, 2, "d rr")
VM_RAW_OPERATION(I64_LE_U, 2, "d rr")
VM_RAW_OPERATION(I64_GE_S, 2, "d rr")
VM_RAW_OPERATION(I64_GE_U, 2, "d rr")
VM_RAW_OPERATION(I64_EQZ, 2, "d r-")
VM_RAW_OPERATION(I64_CLZ, 2, "d r-")
VM_RAW_OPERATION(I64_CTZ, 2, "d r-")
VM_RAW_OPERATION(I64_POPCNT, 2, "d r-")
VM_RAW_OPERATION(I64_EXTEND8_S, 2, "d r-")
VM_RAW_OPERATION(I64_EXTEND16_S, 2, "d r-")
VM_RAW_OPERATION(I64_EXTEND32_S, 2, "d r-")

/* Conversions between the widths. */
VM_RAW_OPERATION(I32_WRAP_I64, 2, "d r-")
VM_RAW_OPERATION(I64_EXTEND_I32_S, 2, "d r-")
VM_RAW_OPERATION(I64_EXTEND_I32_U, 2, "d r-")

/*
 * The memory, little endian: the second word has the register of the address
 * (an i32) and that of the value (a load writes it, a store reads it), the
 * third the offset.  MEMORY_SIZE gives the memory's size in pages of 64 KiB.
 */
VM_RAW_OPERATION(I32_LOAD8_S, 3, "- rd I")
VM_RAW_OPERATION(I32_LOAD8_U, 3, "- rd I")
VM_RAW_OPERATION(I32_LOAD16_S, 3, "- rd I")
VM_RAW_OPERATION(I32_LOAD16_U, 3, "- rd I")
VM_RAW_OPERATION(I32_LOAD, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD8_S, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD8_U, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD16_S, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD16_U, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD32_S, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD32_U, 3, "- rd I")
VM_RAW_OPERATION(I64_LOAD, 3, "- rd I")
VM_RAW_OPERATION(STORE8, 3, "- rr I")
VM_RAW_OPERATION(STORE16, 3, "- rr I")
VM_RAW_OPERATION(STORE32, 3, "- rr I")
VM_RAW_OPERATION(STORE64, 3, "- rr I")
VM_RAW_OPERATION(MEMORY_SIZE, 1, "d")

/*
 * f32 and f64 (vm/raw-float.h).  The names are the module's (wasm/opcodes.inc);
 * reinterpret, const, load and store of them have no operation of their own,
 * for the bits stay as they are in a register.
 */
VM_RAW_OPERATION(F32_ABS, 2, "d r-")
VM_RAW_OPERATION(F32_NEG, 2, "d r-")
VM_RAW_OPERATION(F32_CEIL, 2, "d r-")
VM_RAW_OPERATION(F32_FLOOR, 2, "d r-")
VM_RAW_OPERATION(F32_TRUNC, 2, "d r-")
VM_RAW_OPERATION(F32_NEAREST, 2, "d r-")
VM_RAW_OPERATION(F32_SQRT, 2, "d r-")
VM_RAW_OPERATION(F32_ADD, 2, "d rr")
VM_RAW_OPERATION(F32_SUB, 2, "d rr")
VM_RAW_OPERATION(F32_MUL, 2, "d rr")
VM_RAW_OPERATION(F32_DIV, 2, "d rr")
VM_RAW_OPERATION(F32_MIN, 2, "d rr")
VM_RAW_OPERATION(F32_MAX, 2, "d rr")
VM_RAW_OPERATION(F32_COPYSIGN, 2, "d rr")
VM_RAW_OPERATION(F32_EQ, 2, "d rr")
VM_RAW_OPERATION(F32_NE, 2, "d rr")
VM_RAW_OPERATION(F32_LT, 2, "d rr")
VM_RAW_OPERATION(F32_GT, 2, "d rr")
VM_RAW_OPERATION(F32_LE, 2, "d rr")
VM_RAW_OPERATION(F32_GE, 2, "d rr")
VM_RAW_OPERATION(F64_ABS, 2, "d r-")
VM_RAW_OPERATION(F64_NEG, 2, "d r-")
VM_RAW_OPERATION(F64_CEIL, 2, "d r-")
VM_RAW_OPERATION(F64_FLOOR, 2, "d r-")
VM_RAW_OPERATION(F64_TRUNC, 2, "d r-")
VM_RAW_OPERATION(F64_NEAREST, 2, "d r-")
VM_RAW_OPERATION(F64_SQRT, 2, "d r-")
VM_RAW_OPERATION(F64_ADD, 2, "d rr")
VM_RAW_OPERATION(F64_SUB, 2, "d rr")
VM_RAW_OPERATION(F64_MUL, 2, "d rr")
VM_RAW_OPERATION(F64_DIV, 2, "d rr")
VM_RAW_OPERATION(F64_MIN, 2, "d rr")
VM_RAW_OPERATION(F64_MAX, 2, "d rr")
VM_RAW_OPERATION(F64_COPYSIGN, 2, "d rr")
VM_RAW_OPERATION(F64_EQ, 2, "d rr")
VM_RAW_OPERATION(F64_NE, 2, "d rr")
VM_RAW_OPERATION(F64_LT, 2, "d rr")
VM_RAW_OPERATION(F64_GT, 2, "d rr")
VM_RAW_OPERATION(F64_LE, 2, "d rr")
VM_RAW_OPERATION(F64_GE, 2, "d rr")

/* The conversions, trapping and saturating. */
VM_RAW_OPERATION(I32_TRUNC_F32_S, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_F32_U, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_F64_S, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_F64_U, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_F32_S, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_F32_U, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_F64_S, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_F64_U, 2, "d r-")
VM_RAW_OPERATION(F32_CONVERT_I32_S, 2, "d r-")
VM_RAW_OPERATION(F32_CONVERT_I32_U, 2, "d r-")
VM_RAW_OPERATION(F32_CONVERT_I64_S, 2, "d r-")
VM_RAW_OPERATION(F32_CONVERT_I64_U, 2, "d r-")
VM_RAW_OPERATION(F32_DEMOTE_F64, 2, "d r-")
VM_RAW_OPERATION(F64_CONVERT_I32_S, 2, "d r-")
VM_RAW_OPERATION(F64_CONVERT_I32_U, 2, "d r-")
VM_RAW_OPERATION(F64_CONVERT_I64_S, 2, "d r-")
VM_RAW_OPERATION(F64_CONVERT_I64_U, 2, "d r-")
VM_RAW_OPERATION(F64_PROMOTE_F32, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_SAT_F32_S, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_SAT_F32_U, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_SAT_F64_S, 2, "d r-")
VM_RAW_OPERATION(I32_TRUNC_SAT_F64_U, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_SAT_F32_S, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_SAT_F32_U, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_SAT_F64_S, 2, "d r-")
VM_RAW_OPERATION(I64_TRUNC_SAT_F64_U, 2, "d r-")

/*
 * memory.copy and memory.fill: a is where to, the second word the source or
 * the byte, and the count.  Nothing is written unless every byte is in the
 * memory.
 */
VM_RAW_OPERATION(MEMORY_COPY, 2, "r rr")
VM_RAW_OPERATION(MEMORY_FILL, 2, "r rr")

/*
 * References.  REF_SELECT takes the first of its two registers when the number
 * in the third is not zero; REF_FUNC gives the function of the number, which
 * the host makes if it is not there yet (its code may stay a stub).
 */
VM_RAW_OPERATION(REF_MOVE, 2, "e s-")
VM_RAW_OPERATION(REF_NULL, 1, "e")
VM_RAW_OPERATION(REF_IS_NULL, 2, "d s-")
VM_RAW_OPERATION(REF_SELECT, 3, "e ss r-")
VM_RAW_OPERATION(REF_FUNC, 2, "e F")

/* Reading a table: TABLE_GET's second word is the index's register and the result's. */
VM_RAW_OPERATION(TABLE_GET, 3, "- re T")
VM_RAW_OPERATION(TABLE_SIZE, 2, "d T")

/*
 * Vectors (v128): a vector is two number registers, the low half in the
 * first.  The moves here, then the instructions of vm/raw-vector-ops.inc, all
 * of which vm/raw-vector.c runs: VM_RAW_VECTOR_FIRST is V128_MOVE, and the
 * last is before the host's.
 */
VM_RAW_OPERATION(V128_MOVE, 2, "x y-")
VM_RAW_OPERATION(V128_SELECT, 3, "x yy r-")
VM_RAW_OPERATION(V128_GLOBAL_GET, 2, "x G")
VM_RAW_OPERATION(V128_GLOBAL_SET, 2, "y G")
#define VM_RAW_VECTOR(code, name, text, immediate, takes, gives, words, operands) VM_RAW_OPERATION(name, words, operands)
#include "vm/raw-vector-ops.inc"
#undef VM_RAW_VECTOR

/*
 * The host's: MEMORY_GROW grows the memory by the pages in r and gives the old
 * size in pages, or -1, in a.  CALL_HOST calls the host's function of the
 * number in the second word with the unit's own arguments (numbers from
 * register 0, references from raw_numbers) and puts the results in the same
 * places; a is zero.
 */
VM_RAW_OPERATION(MEMORY_GROW, 2, "d r-")
VM_RAW_OPERATION(CALL_HOST, 2, "C")

/*
 * The host's also: what changes a table, a global of references, or what of a
 * segment is left.  The operands are in the order of the module's
 * instruction: MEMORY_INIT and TABLE_INIT take where to (a), then where from
 * and the count; TABLE_GROW gives the old size, or -1, in a.
 */
VM_RAW_OPERATION(MEMORY_INIT, 3, "r rr D")
VM_RAW_OPERATION(DATA_DROP, 2, "- D")
VM_RAW_OPERATION(TABLE_SET, 3, "- rs T")
VM_RAW_OPERATION(TABLE_GROW, 3, "d rs T")
VM_RAW_OPERATION(TABLE_FILL, 3, "r rs T")
VM_RAW_OPERATION(TABLE_COPY, 4, "r rr T T")
VM_RAW_OPERATION(TABLE_INIT, 4, "r rr T L")
VM_RAW_OPERATION(ELEM_DROP, 2, "- L")
VM_RAW_OPERATION(GLOBAL_GET_REF, 2, "e H")
VM_RAW_OPERATION(GLOBAL_SET_REF, 2, "s H")

/*
 * Exceptions, the host's.  A caught exception is a reference: any value a
 * script threw, or the object of what THROW threw; VM_VALUE_EMPTY stands for
 * a caught null, for VM_VALUE_NULL is no exception.
 *
 * THROW: the first number register (a), the numbers and the references it
 * takes (halves of the second word, the numbers first), the first reference
 * register (the third word), the tag.  THROW_REF throws the exception in a
 * reference register again.  TAG_TEST gives 1 when the exception is of the
 * tag, else 0.  TAG_TAKE writes what an exception of the tag carries: the
 * first number register (a), the counts, then the first reference register
 * and the exception's, then the tag.
 */
VM_RAW_OPERATION(THROW, 4, "C")
VM_RAW_OPERATION(THROW_REF, 1, "s")
VM_RAW_OPERATION(TAG_TEST, 3, "d s- X")
VM_RAW_OPERATION(TAG_TAKE, 4, "C")
