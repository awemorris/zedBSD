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
 *	-	an unused half or field, which is zero
 *	I	an immediate
 *	J	a branch target: the difference from the instruction's start
 *	G	the number of a global of numbers
 *	H	the number of a global of references
 *	F	the number of a function
 *	T	the number of a table
 *	L	the number of an element segment
 *	D	the number of a data segment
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
 * Calls, of a function of the instance's.  CALL takes and gives numbers only:
 * a is the first register of the arguments and of the results, the second
 * word the number of each (arguments, then results), the third the function.
 * CALL_WIDE has references too: a and the second word as CALL's, the third
 * the number of reference arguments and results, the fourth the first register
 * of those (the high half zero), the fifth the function.
 */
VM_RAW_OPERATION(CALL, 3, "C")
VM_RAW_OPERATION(CALL_WIDE, 5, "C")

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
 * The host's: MEMORY_GROW grows the memory by the pages in r and gives the old
 * size in pages, or -1, in a.  CALL_HOST calls the host's function of the
 * number in the second word with the unit's own arguments (numbers from
 * register 0, references from raw_numbers) and puts the results in the same
 * places; a is zero.
 */
VM_RAW_OPERATION(MEMORY_GROW, 2, "d r-")
VM_RAW_OPERATION(CALL_HOST, 2, "C")
