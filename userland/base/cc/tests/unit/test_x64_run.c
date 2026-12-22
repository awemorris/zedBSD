/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Generated x86_64 code run on the host and compared with the IR interpreter.
 *
 * An IR module is run twice: its main function in the interpreter, and the
 * same module compiled by the code generator, assembled, loaded into
 * executable memory and called as a C function.  Both runs print their
 * results with the same printf call (the host run through a function that
 * keeps the text), and the two texts, and the exit values, must be equal.
 * Where a result can be worked out by hand, the text it must have is written
 * in the test and both runs are compared with it; the interpreter alone
 * decides the rest.  The host calls generated functions directly, and
 * generated code calls host functions, to check the calling convention
 * against the host's C compiler, which follows the same convention.
 *
 * The tests need an x86_64 host.  On another host the program says "SKIP"
 * and fails, so that a skipped run is never counted as a pass.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "lib/zc_obj.h"
#include "tests/x64run.h"

/* Whether the generated code can be run here: it is x86_64 machine code. */
#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

/* The IR text of a module that converts integer constants, which the code generator moves into a register first. */
static const char *const text_float_constants[] = {
	"func $imm_a global () -> f64 {",
	"b0:",
	"  v1 = sitofp.f64.i64 0x123456789abcdef0",
	"  ret v1",
	"}",
	"func $imm_b global () -> f64 {",
	"b0:",
	"  v1 = sitofp.f64.i32 -5",
	"  ret v1",
	"}",
	"func $imm_c global () -> f32 {",
	"b0:",
	"  v1 = uitofp.f32.i64 0x8000000000000001",
	"  ret v1",
	"}",
	"func $imm_d global () -> f64 {",
	"b0:",
	"  v1 = uitofp.f64.i32 0xfffffff0",
	"  ret v1",
	"}",
	"func $imm_e global () -> f64 {",
	"b0:",
	"  v1 = sitofp.f64.i64 -4294967296",
	"  ret v1",
	"}",
	"func $imm_f global () -> f64 {",
	"b0:",
	"  v1 = sitofp.f64.i64 2147483647",
	"  ret v1",
	"}",
	"func $imm_g global () -> f64 {",
	"b0:",
	"  v1 = sitofp.f64.i64 2147483648",
	"  ret v1",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_prelude[] = {
	"object $fmt size 5 align 1 local readonly string {",
	"  bytes 25 6c 78 0a 00",
	"}",
	"declare func $printf",
	"func $show local (i64 v1) -> void {",
	"b0:",
	"  v2 = globaladdr $fmt",
	"  v3 = call.i32 $printf(i64 v2, i64 v1) fixed 1 variadic",
	"  ret",
	"}",
	"func $show32 local (i32 v1) -> void {",
	"b0:",
	"  v2 = sext.i64.i32 v1",
	"  call.void $show(i64 v2)",
	"  ret",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_memory[] = {
	"object $buf size 16 align 8 local {",
	"  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10",
	"}",
	"object $counter size 8 align 8 global {",
	"  bytes 2a 00 00 00 00 00 00 00",
	"}",
	"object $zeros size 64 align 16 global zero",
	"object $table size 24 align 8 global {",
	"  ptr $buf+4",
	"  ptr $counter+0",
	"  ptr $callee+0",
	"}",
	"func $callee local (i32 v1, i64 v2) -> i64 {",
	"b0:",
	"  v3 = sext.i64.i32 v1",
	"  v4 = add.i64 v3, v2",
	"  ret v4",
	"}",
	"func $fill local (i64 v1, i64 v2) -> void {",
	"b0:",
	"  v3 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v4 = icmp.ult.i64 v3, v2",
	"  cbr v4, b2, b3",
	"b2:",
	"  v5 = mul.i64 v3, 7",
	"  v6 = add.i64 v5, 3",
	"  v7 = add.i64 v1, v3",
	"  v8 = trunc.i8.i64 v6",
	"  store.i8 [v7+0], v8 align 1",
	"  v3 = add.i64 v3, 1",
	"  br b1",
	"b3:",
	"  ret",
	"}",
	"func $checksum local (i64 v1, i64 v2) -> i64 {",
	"b0:",
	"  v3 = copy.i64 0",
	"  v4 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v5 = icmp.ult.i64 v3, v2",
	"  cbr v5, b2, b3",
	"b2:",
	"  v6 = add.i64 v1, v3",
	"  v7 = load.i8 [v6+0] align 1",
	"  v8 = zext.i64.i8 v7",
	"  v9 = mul.i64 v4, 31",
	"  v4 = add.i64 v9, v8",
	"  v3 = add.i64 v3, 1",
	"  br b1",
	"b3:",
	"  ret v4",
	"}",
	"func $mem_ops local (i64 v1, i32 v2) -> i64 {",
	"  slot s0 size 64 align 16 taken",
	"  slot s1 size 4 align 4 local",
	"b0:",
	"  v3 = slotaddr s0",
	"  memset [v3], 0 size 64 align 16",
	"  v4 = globaladdr $buf+2",
	"  v5 = load.i8 [v4+0] align 1",
	"  v6 = load.i16 [v4+1] align 1",
	"  v7 = load.i32 [v4+3] align 1",
	"  v8 = load.i64 [v4+5] align 1",
	"  store.i8 [v3+0], v5 align 1",
	"  store.i16 [v3+2], v6 align 2",
	"  store.i32 [v3+4], v7 align 4",
	"  store.i64 [v3+8], v8 align 8",
	"  store.i32 [v3+16], 7 align 4",
	"  store.i64 [v3+24], 0x123456789 align 8",
	"  store.i8 [v3+32], -1 align 1",
	"  v9 = load.i8 [v3+0] align 1",
	"  v10 = load.i16 [v3+2] align 2",
	"  v11 = zext.i64.i8 v9",
	"  v12 = sext.i64.i16 v10",
	"  v13 = load.i64 [v3+8] align 8",
	"  v14 = add.i64 v11, v12",
	"  v15 = add.i64 v14, v13",
	"  v16 = slotaddr s1",
	"  store.i32 [v16+0], v2 align 4",
	"  v17 = load.i32 [v16+0] align 4",
	"  v18 = zext.i64.i32 v17",
	"  v19 = add.i64 v15, v18",
	"  v20 = shl.i64 v1, 3",
	"  v21 = add.i64 v3, v20",
	"  v22 = add.i64 v21, v1",
	"  v23 = load.i8 [v22+0] align 1",
	"  v24 = zext.i64.i8 v23",
	"  v25 = add.i64 v19, v24",
	"  v26 = globaladdr $counter",
	"  v27 = load.i64 [v26+0] align 8",
	"  v28 = add.i64 v27, 1",
	"  store.i64 [v26+0], v28 align 8",
	"  v29 = load.i64 [$zeros+8] align 8",
	"  v30 = add.i64 v25, v28",
	"  v31 = add.i64 v30, v29",
	"  v35 = globaladdr $table",
	"  v36 = load.i64 [v35+0] align 8",
	"  v37 = load.i8 [v36+0] align 1",
	"  v38 = zext.i64.i8 v37",
	"  v39 = add.i64 v31, v38",
	"  v40 = copy.i64 $buf+8",
	"  v41 = copy.i64 v40",
	"  v42 = load.i32 [v41+0] align 1",
	"  v43 = zext.i64.i32 v42",
	"  v44 = add.i64 v39, v43",
	"  v45 = load.i64 [v35+16] align 8",
	"  v46 = call.i64 v45(i32 5, i64 v44)",
	"  v47 = load.i64 [v35+8] align 8",
	"  v48 = load.i64 [v47+0] align 8",
	"  v49 = add.i64 v46, v48",
	"  ret v49",
	"}",
	"func $copies local (i64 v1, i64 v2) -> i64 {",
	"  slot s0 size 1024 align 16 taken",
	"  slot s1 size 64 align 8 taken",
	"b0:",
	"  v3 = slotaddr s0",
	"  v4 = slotaddr s1",
	"  memset [v3], 0 size 1024 align 16",
	"  memset [v4], 255 size 64 align 8",
	"  memset [v3], 7 size 5 align 1",
	"  v8 = add.i64 v3, 8",
	"  memcpy [v8], [v4] size 8 align 8",
	"  v9 = add.i64 v3, 16",
	"  memcpy [v9], [v4] size 16 align 8",
	"  v10 = add.i64 v3, 40",
	"  memcpy [v10], [v4] size 31 align 1",
	"  v11 = add.i64 v3, 100",
	"  memcpy [v11], [v1] size 64 align 8",
	"  v12 = add.i64 v1, 400",
	"  memcpy [v12], [v3] size 100 align 1",
	"  memcpy [v2], [v1] size 1000 align 8",
	"  v13 = add.i64 v1, 4",
	"  memset [v13], 3 size 200 align 4",
	"  v5 = load.i64 [v3+8] align 8",
	"  v6 = call.i64 $checksum(i64 v3, i64 1024)",
	"  v7 = add.i64 v5, v6",
	"  ret v7",
	"}",
	"func $folded local (i64 v1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+8], v1 align 8",
	"  v3 = slotaddr s0",
	"  v4 = load.i64 [v3+8] align 8",
	"  v5 = globaladdr $buf",
	"  v6 = load.i32 [v5+4] align 4",
	"  v7 = zext.i64.i32 v6",
	"  v8 = globaladdr $counter",
	"  v9 = load.i64 [v8+0] align 8",
	"  v10 = globaladdr $zeros+16",
	"  store.i64 [v10+16], v1 align 8",
	"  v11 = globaladdr $zeros+24",
	"  v12 = load.i64 [v11+8] align 8",
	"  v13 = globaladdr $buf+1",
	"  v14 = load.i8 [v13+2] align 1",
	"  v15 = zext.i64.i8 v14",
	"  v16 = add.i64 v4, v7",
	"  v17 = add.i64 v16, v9",
	"  v18 = add.i64 v17, v12",
	"  v19 = add.i64 v18, v15",
	"  ret v19",
	"}",
	"func $main global () -> i32 {",
	"  slot s0 size 1024 align 16 taken",
	"  slot s1 size 1024 align 16 taken",
	"b0:",
	"  v1 = slotaddr s0",
	"  v2 = slotaddr s1",
	"  call.void $fill(i64 v1, i64 1024)",
	"  memset [v2], 0 size 1024 align 16",
	"  v3 = call.i64 $mem_ops(i64 3, i32 0x12345678)",
	"  call.void $show(i64 v3)",
	"  v4 = call.i64 $mem_ops(i64 0, i32 -1)",
	"  call.void $show(i64 v4)",
	"  v5 = call.i64 $copies(i64 v1, i64 v2)",
	"  call.void $show(i64 v5)",
	"  v6 = call.i64 $checksum(i64 v1, i64 1024)",
	"  call.void $show(i64 v6)",
	"  v7 = call.i64 $checksum(i64 v2, i64 1024)",
	"  call.void $show(i64 v7)",
	"  v8 = load.i64 [$counter+0] align 8",
	"  call.void $show(i64 v8)",
	"  v9 = load.i8 [$buf+0] align 1",
	"  v10 = zext.i64.i8 v9",
	"  call.void $show(i64 v10)",
	"  v20 = call.i64 $folded(i64 12345)",
	"  call.void $show(i64 v20)",
	"  v21 = call.i64 $folded(i64 -7)",
	"  call.void $show(i64 v21)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_calls[] = {
	"object $vt size 16 align 8 local {",
	"  ptr $double_it+0",
	"  ptr $triple_it+0",
	"}",
	"func $double_it global (i64 v1) -> i64 {",
	"b0:",
	"  v2 = add.i64 v1, v1",
	"  ret v2",
	"}",
	"func $triple_it global (i64 v1) -> i64 {",
	"b0:",
	"  v2 = mul.i64 v1, 3",
	"  ret v2",
	"}",
	"func $sum12 global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i64 v9, i64 v10, i32 v11, i32 v12) -> i64 {",
	"b0:",
	"  v13 = mul.i64 v2, 2",
	"  v14 = mul.i64 v3, 3",
	"  v15 = mul.i64 v4, 4",
	"  v16 = mul.i64 v5, 5",
	"  v17 = mul.i64 v6, 6",
	"  v18 = mul.i64 v7, 7",
	"  v19 = mul.i64 v8, 8",
	"  v20 = mul.i64 v9, 9",
	"  v21 = mul.i64 v10, 10",
	"  v22 = sext.i64.i32 v11",
	"  v23 = mul.i64 v22, 11",
	"  v24 = sext.i64.i32 v12",
	"  v25 = mul.i64 v24, 12",
	"  v26 = add.i64 v1, v13",
	"  v27 = add.i64 v26, v14",
	"  v28 = add.i64 v27, v15",
	"  v29 = add.i64 v28, v16",
	"  v30 = add.i64 v29, v17",
	"  v31 = add.i64 v30, v18",
	"  v32 = add.i64 v31, v19",
	"  v33 = add.i64 v32, v20",
	"  v34 = add.i64 v33, v21",
	"  v35 = add.i64 v34, v23",
	"  v36 = add.i64 v35, v25",
	"  ret v36",
	"}",
	"func $mixed global (i32 v1, f64 v2, i64 v3, f32 v4, i8 v5, f64 v6, f64 v7, i16 v8, f64 v9, f64 v10, f64 v11, f64 v12, f64 v13, f64 v14, i64 v15, i64 v16, i64 v17, i64 v18) -> i64 {",
	"b0:",
	"  v19 = sext.i64.i32 v1",
	"  v20 = fptosi.i64.f64 v2",
	"  v21 = fpext.f64.f32 v4",
	"  v22 = fptosi.i64.f64 v21",
	"  v23 = zext.i64.i8 v5",
	"  v24 = fadd.f64 v6, v7",
	"  v25 = fptosi.i64.f64 v24",
	"  v26 = sext.i64.i16 v8",
	"  v27 = fadd.f64 v9, v10",
	"  v28 = fadd.f64 v27, v11",
	"  v29 = fadd.f64 v28, v12",
	"  v30 = fadd.f64 v29, v13",
	"  v31 = fadd.f64 v30, v14",
	"  v32 = fptosi.i64.f64 v31",
	"  v33 = mul.i64 v20, 3",
	"  v34 = mul.i64 v22, 5",
	"  v35 = mul.i64 v23, 7",
	"  v36 = mul.i64 v25, 11",
	"  v37 = mul.i64 v26, 13",
	"  v38 = mul.i64 v32, 17",
	"  v39 = mul.i64 v15, 19",
	"  v40 = mul.i64 v16, 23",
	"  v41 = mul.i64 v17, 29",
	"  v42 = mul.i64 v18, 31",
	"  v43 = mul.i64 v3, 37",
	"  v44 = add.i64 v19, v33",
	"  v45 = add.i64 v44, v34",
	"  v46 = add.i64 v45, v35",
	"  v47 = add.i64 v46, v36",
	"  v48 = add.i64 v47, v37",
	"  v49 = add.i64 v48, v38",
	"  v50 = add.i64 v49, v39",
	"  v51 = add.i64 v50, v40",
	"  v52 = add.i64 v51, v41",
	"  v53 = add.i64 v52, v42",
	"  v54 = add.i64 v53, v43",
	"  ret v54",
	"}",
	"func $fib global (i32 v1) -> i32 {",
	"b0:",
	"  v2 = icmp.slt.i32 v1, 2",
	"  cbr v2, b1, b2",
	"b1:",
	"  ret v1",
	"b2:",
	"  v3 = sub.i32 v1, 1",
	"  v4 = call.i32 $fib(i32 v3)",
	"  v5 = sub.i32 v1, 2",
	"  v6 = call.i32 $fib(i32 v5)",
	"  v7 = add.i32 v4, v6",
	"  ret v7",
	"}",
	"func $main global () -> i32 {",
	"b0:",
	"  v1 = call.i64 $sum12(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10, i32 -11, i32 12)",
	"  call.void $show(i64 v1)",
	"  v2 = const.f64 0x4008000000000000",
	"  v3 = const.f32 0x40a00000",
	"  v4 = const.f64 0x4010000000000000",
	"  v5 = const.f64 0x4014000000000000",
	"  v6 = const.f64 0x4018000000000000",
	"  v7 = const.f64 0x401c000000000000",
	"  v8 = const.f64 0x4020000000000000",
	"  v9 = const.f64 0x4022000000000000",
	"  v10 = const.f64 0x4024000000000000",
	"  v11 = const.f64 0x4026000000000000",
	"  v12 = const.f64 0x4028000000000000",
	"  v13 = call.i64 $mixed(i32 -1, f64 v2, i64 3, f32 v3, i8 200, f64 v4, f64 v5, i16 -300, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11, i64 15, i64 16, i64 17, i64 18)",
	"  call.void $show(i64 v13)",
	"  v14 = globaladdr $vt",
	"  v15 = load.i64 [v14+0] align 8",
	"  v16 = call.i64 v15(i64 21)",
	"  call.void $show(i64 v16)",
	"  v17 = load.i64 [v14+8] align 8",
	"  v18 = call.i64 v17(i64 v16)",
	"  call.void $show(i64 v18)",
	"  v19 = call.i32 $fib(i32 20)",
	"  v20 = sext.i64.i32 v19",
	"  call.void $show(i64 v20)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_struct[] = {
	"agg A0 size 16 align 8 leaves 0:i64 8:i64",
	"agg A1 size 16 align 8 leaves 0:i64 8:f64",
	"agg A2 size 8 align 4 leaves 0:f32 4:f32",
	"agg A3 size 16 align 8 leaves 0:f64 8:f64",
	"agg A4 size 24 align 8",
	"agg A5 size 8 align 4 leaves 0:i32 4:f32",
	"agg A6 size 8 align 4 leaves 0:i32 4:i32",
	"agg A7 size 3 align 1 leaves 0:i8 1:i8 2:i8",
	"agg A8 size 5 align 1 leaves 0:i8 1:i8 2:i8 3:i8 4:i8",
	"agg A9 size 6 align 2 leaves 0:i16 2:i16 4:i16",
	"agg A10 size 12 align 1 leaves 0:i8 1:i8 2:i8 3:i8 4:i8 5:i8 6:i8 7:i8 8:i8 9:i8 10:i8 11:i8",
	"agg A11 size 7 align 1 leaves 0:i8 1:i32 5:i16",
	"func $take global (blk A0 s0, blk A1 s1, blk A2 s2, blk A3 s3, blk A4 s4, blk A5 s5, i32 v1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 16 align 8 taken",
	"  slot s2 size 8 align 4 taken",
	"  slot s3 size 16 align 8 taken",
	"  slot s4 size 24 align 8 taken",
	"  slot s5 size 8 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = load.i64 [v2+0] align 8",
	"  v4 = load.i64 [v2+8] align 8",
	"  v5 = mul.i64 v4, 2",
	"  v6 = add.i64 v3, v5",
	"  v7 = slotaddr s1",
	"  v8 = load.i64 [v7+0] align 8",
	"  v9 = load.f64 [v7+8] align 8",
	"  v10 = fptosi.i64.f64 v9",
	"  v11 = mul.i64 v8, 3",
	"  v12 = mul.i64 v10, 4",
	"  v13 = add.i64 v6, v11",
	"  v14 = add.i64 v13, v12",
	"  v15 = slotaddr s2",
	"  v16 = load.f32 [v15+0] align 4",
	"  v17 = load.f32 [v15+4] align 4",
	"  v18 = fadd.f32 v16, v17",
	"  v19 = fptosi.i64.f32 v18",
	"  v20 = mul.i64 v19, 5",
	"  v21 = add.i64 v14, v20",
	"  v22 = slotaddr s3",
	"  v23 = load.f64 [v22+0] align 8",
	"  v24 = load.f64 [v22+8] align 8",
	"  v25 = fsub.f64 v24, v23",
	"  v26 = fptosi.i64.f64 v25",
	"  v27 = mul.i64 v26, 6",
	"  v28 = add.i64 v21, v27",
	"  v29 = slotaddr s4",
	"  v30 = load.i64 [v29+0] align 8",
	"  v31 = load.i64 [v29+8] align 8",
	"  v32 = load.i64 [v29+16] align 8",
	"  v33 = add.i64 v30, v31",
	"  v34 = add.i64 v33, v32",
	"  v35 = mul.i64 v34, 7",
	"  v36 = add.i64 v28, v35",
	"  v37 = slotaddr s5",
	"  v38 = load.i32 [v37+0] align 4",
	"  v39 = load.f32 [v37+4] align 4",
	"  v40 = fptosi.i64.f32 v39",
	"  v41 = sext.i64.i32 v38",
	"  v42 = mul.i64 v41, 8",
	"  v43 = mul.i64 v40, 9",
	"  v44 = add.i64 v36, v42",
	"  v45 = add.i64 v44, v43",
	"  v46 = sext.i64.i32 v1",
	"  v47 = mul.i64 v46, 10",
	"  v48 = add.i64 v45, v47",
	"  ret v48",
	"}",
	"func $take_stack global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, blk A0 s0, i64 v6, blk A6 s1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 8 align 4 taken",
	"b0:",
	"  v7 = slotaddr s0",
	"  v8 = load.i64 [v7+0] align 8",
	"  v9 = load.i64 [v7+8] align 8",
	"  v10 = slotaddr s1",
	"  v11 = load.i32 [v10+0] align 4",
	"  v12 = load.i32 [v10+4] align 4",
	"  v13 = sext.i64.i32 v11",
	"  v14 = sext.i64.i32 v12",
	"  v15 = add.i64 v1, v2",
	"  v16 = add.i64 v15, v3",
	"  v17 = add.i64 v16, v4",
	"  v18 = add.i64 v17, v5",
	"  v19 = mul.i64 v8, 100",
	"  v20 = mul.i64 v9, 1000",
	"  v21 = mul.i64 v6, 10000",
	"  v22 = mul.i64 v13, 100000",
	"  v23 = mul.i64 v14, 1000000",
	"  v24 = add.i64 v18, v19",
	"  v25 = add.i64 v24, v20",
	"  v26 = add.i64 v25, v21",
	"  v27 = add.i64 v26, v22",
	"  v28 = add.i64 v27, v23",
	"  ret v28",
	"}",
	"func $ret_ii global (i64 v1) -> blk A0 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], v1 align 8",
	"  v3 = add.i64 v1, 1",
	"  store.i64 [v2+8], v3 align 8",
	"  ret v2",
	"}",
	"func $ret_id global (i64 v1) -> blk A1 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], v1 align 8",
	"  v3 = sitofp.f64.i64 v1",
	"  v4 = fmul.f64 v3, v3",
	"  store.f64 [v2+8], v4 align 8",
	"  ret v2",
	"}",
	"func $ret_ff global (i64 v1) -> blk A2 {",
	"  slot s0 size 8 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = sitofp.f32.i64 v1",
	"  store.f32 [v2+0], v3 align 4",
	"  v4 = fadd.f32 v3, v3",
	"  store.f32 [v2+4], v4 align 4",
	"  ret v2",
	"}",
	"func $ret_dd global (i64 v1) -> blk A3 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = sitofp.f64.i64 v1",
	"  store.f64 [v2+0], v3 align 8",
	"  v4 = fneg.f64 v3",
	"  store.f64 [v2+8], v4 align 8",
	"  ret v2",
	"}",
	"func $ret_big global (i64 v1) -> blk A4 {",
	"  slot s0 size 24 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], v1 align 8",
	"  v3 = mul.i64 v1, 2",
	"  store.i64 [v2+8], v3 align 8",
	"  v4 = mul.i64 v1, 3",
	"  store.i64 [v2+16], v4 align 8",
	"  ret v2",
	"}",
	"func $ret_if global (i64 v1) -> blk A5 {",
	"  slot s0 size 8 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i32.i64 v1",
	"  store.i32 [v2+0], v3 align 4",
	"  v4 = sitofp.f32.i64 v1",
	"  store.f32 [v2+4], v4 align 4",
	"  ret v2",
	"}",
	"func $take_odd global (blk A7 s0, blk A8 s1, blk A9 s2, blk A10 s3) -> i64 {",
	"  slot s0 size 3 align 1 taken",
	"  slot s1 size 5 align 1 taken",
	"  slot s2 size 6 align 2 taken",
	"  slot s3 size 12 align 1 taken",
	"b0:",
	"  v1 = slotaddr s0",
	"  v2 = load.i8 [v1+0] align 1",
	"  v3 = load.i8 [v1+1] align 1",
	"  v4 = load.i8 [v1+2] align 1",
	"  v5 = zext.i64.i8 v2",
	"  v6 = zext.i64.i8 v3",
	"  v7 = zext.i64.i8 v4",
	"  v8 = mul.i64 v6, 3",
	"  v9 = mul.i64 v7, 5",
	"  v10 = add.i64 v5, v8",
	"  v11 = add.i64 v10, v9",
	"  v12 = slotaddr s1",
	"  v13 = load.i8 [v12+0] align 1",
	"  v14 = load.i8 [v12+4] align 1",
	"  v15 = zext.i64.i8 v13",
	"  v16 = zext.i64.i8 v14",
	"  v17 = mul.i64 v15, 7",
	"  v18 = mul.i64 v16, 11",
	"  v19 = add.i64 v11, v17",
	"  v20 = add.i64 v19, v18",
	"  v21 = slotaddr s2",
	"  v22 = load.i16 [v21+0] align 2",
	"  v23 = load.i16 [v21+2] align 2",
	"  v24 = load.i16 [v21+4] align 2",
	"  v25 = sext.i64.i16 v22",
	"  v26 = sext.i64.i16 v23",
	"  v27 = sext.i64.i16 v24",
	"  v28 = mul.i64 v25, 13",
	"  v29 = mul.i64 v26, 17",
	"  v30 = mul.i64 v27, 19",
	"  v31 = add.i64 v20, v28",
	"  v32 = add.i64 v31, v29",
	"  v33 = add.i64 v32, v30",
	"  v34 = slotaddr s3",
	"  v35 = load.i8 [v34+0] align 1",
	"  v36 = load.i8 [v34+7] align 1",
	"  v37 = load.i8 [v34+8] align 1",
	"  v38 = load.i8 [v34+11] align 1",
	"  v39 = zext.i64.i8 v35",
	"  v40 = zext.i64.i8 v36",
	"  v41 = zext.i64.i8 v37",
	"  v42 = zext.i64.i8 v38",
	"  v43 = mul.i64 v39, 23",
	"  v44 = mul.i64 v40, 29",
	"  v45 = mul.i64 v41, 31",
	"  v46 = mul.i64 v42, 37",
	"  v47 = add.i64 v33, v43",
	"  v48 = add.i64 v47, v44",
	"  v49 = add.i64 v48, v45",
	"  v50 = add.i64 v49, v46",
	"  ret v50",
	"}",
	"func $ret_c3 global (i64 v1) -> blk A7 {",
	"  slot s0 size 3 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i8.i64 v1",
	"  store.i8 [v2+0], v3 align 1",
	"  v4 = add.i64 v1, 1",
	"  v5 = trunc.i8.i64 v4",
	"  store.i8 [v2+1], v5 align 1",
	"  v6 = add.i64 v1, 2",
	"  v7 = trunc.i8.i64 v6",
	"  store.i8 [v2+2], v7 align 1",
	"  ret v2",
	"}",
	"func $ret_c5 global (i64 v1) -> blk A8 {",
	"  slot s0 size 5 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i8.i64 v1",
	"  store.i8 [v2+0], v3 align 1",
	"  v4 = add.i64 v1, 4",
	"  v5 = trunc.i8.i64 v4",
	"  store.i8 [v2+4], v5 align 1",
	"  ret v2",
	"}",
	"func $ret_c6 global (i64 v1) -> blk A9 {",
	"  slot s0 size 6 align 2 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i16.i64 v1",
	"  store.i16 [v2+0], v3 align 2",
	"  v4 = mul.i64 v1, 3",
	"  v5 = trunc.i16.i64 v4",
	"  store.i16 [v2+2], v5 align 2",
	"  v6 = mul.i64 v1, 5",
	"  v7 = trunc.i16.i64 v6",
	"  store.i16 [v2+4], v7 align 2",
	"  ret v2",
	"}",
	"func $ret_c12 global (i64 v1) -> blk A10 {",
	"  slot s0 size 12 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i8.i64 v1",
	"  store.i8 [v2+0], v3 align 1",
	"  v4 = add.i64 v1, 7",
	"  v5 = trunc.i8.i64 v4",
	"  store.i8 [v2+7], v5 align 1",
	"  v6 = add.i64 v1, 8",
	"  v7 = trunc.i8.i64 v6",
	"  store.i8 [v2+8], v7 align 1",
	"  v8 = add.i64 v1, 11",
	"  v9 = trunc.i8.i64 v8",
	"  store.i8 [v2+11], v9 align 1",
	"  ret v2",
	"}",
	"func $take_packed global (blk A11 s0, i32 v1) -> i64 {",
	"  slot s0 size 7 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = load.i8 [v2+0] align 1",
	"  v4 = load.i32 [v2+1] align 1",
	"  v5 = load.i16 [v2+5] align 1",
	"  v6 = sext.i64.i8 v3",
	"  v7 = sext.i64.i32 v4",
	"  v8 = sext.i64.i16 v5",
	"  v9 = mul.i64 v7, 2",
	"  v10 = mul.i64 v8, 3",
	"  v11 = sext.i64.i32 v1",
	"  v12 = mul.i64 v11, 4",
	"  v13 = add.i64 v6, v9",
	"  v14 = add.i64 v13, v10",
	"  v15 = add.i64 v14, v12",
	"  ret v15",
	"}",
	"func $ret_packed global (i64 v1) -> blk A11 {",
	"  slot s0 size 7 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i8.i64 v1",
	"  store.i8 [v2+0], v3 align 1",
	"  v4 = mul.i64 v1, 10",
	"  v5 = trunc.i32.i64 v4",
	"  store.i32 [v2+1], v5 align 1",
	"  v6 = mul.i64 v1, 100",
	"  v7 = trunc.i16.i64 v6",
	"  store.i16 [v2+5], v7 align 1",
	"  ret v2",
	"}",
	"func $main global () -> i32 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 16 align 8 taken",
	"  slot s2 size 8 align 4 taken",
	"  slot s3 size 16 align 8 taken",
	"  slot s4 size 24 align 8 taken",
	"  slot s5 size 8 align 4 taken",
	"  slot s6 size 8 align 4 taken",
	"  slot s7 size 16 align 8 taken",
	"  slot s8 size 24 align 8 taken",
	"  slot s9 size 3 align 1 taken",
	"  slot s10 size 5 align 1 taken",
	"  slot s11 size 6 align 2 taken",
	"  slot s12 size 12 align 1 taken",
	"  slot s13 size 7 align 1 taken",
	"b0:",
	"  v1 = slotaddr s0",
	"  v2 = slotaddr s1",
	"  v3 = slotaddr s2",
	"  v4 = slotaddr s3",
	"  v5 = slotaddr s4",
	"  v6 = slotaddr s5",
	"  store.i64 [v1+0], 11 align 8",
	"  store.i64 [v1+8], -22 align 8",
	"  store.i64 [v2+0], 33 align 8",
	"  v7 = const.f64 0x4045000000000000",
	"  store.f64 [v2+8], v7 align 8",
	"  v8 = const.f32 0x40a00000",
	"  v9 = const.f32 0x40c00000",
	"  store.f32 [v3+0], v8 align 4",
	"  store.f32 [v3+4], v9 align 4",
	"  v10 = const.f64 0x4020000000000000",
	"  v11 = const.f64 0x4028000000000000",
	"  store.f64 [v4+0], v10 align 8",
	"  store.f64 [v4+8], v11 align 8",
	"  store.i64 [v5+0], 1 align 8",
	"  store.i64 [v5+8], 2 align 8",
	"  store.i64 [v5+16], 3 align 8",
	"  store.i32 [v6+0], -44 align 4",
	"  store.f32 [v6+4], v8 align 4",
	"  v12 = call.i64 $take(blk A0 v1, blk A1 v2, blk A2 v3, blk A3 v4, blk A4 v5, blk A5 v6, i32 -55)",
	"  call.void $show(i64 v12)",
	"  v13 = slotaddr s6",
	"  store.i32 [v13+0], 66 align 4",
	"  store.i32 [v13+4], -77 align 4",
	"  v14 = call.i64 $take_stack(i64 1, i64 2, i64 3, i64 4, i64 5, blk A0 v1, i64 99, blk A6 v13)",
	"  call.void $show(i64 v14)",
	"  v15 = slotaddr s7",
	"  call.blk $ret_ii(i64 40) ret A0 [v15]",
	"  v16 = load.i64 [v15+0] align 8",
	"  v17 = load.i64 [v15+8] align 8",
	"  call.void $show(i64 v16)",
	"  call.void $show(i64 v17)",
	"  call.blk $ret_id(i64 7) ret A1 [v15]",
	"  v18 = load.i64 [v15+0] align 8",
	"  v19 = load.f64 [v15+8] align 8",
	"  v20 = fptosi.i64.f64 v19",
	"  call.void $show(i64 v18)",
	"  call.void $show(i64 v20)",
	"  call.blk $ret_ff(i64 5) ret A2 [v15]",
	"  v21 = load.f32 [v15+0] align 4",
	"  v22 = load.f32 [v15+4] align 4",
	"  v23 = fptosi.i64.f32 v21",
	"  v24 = fptosi.i64.f32 v22",
	"  call.void $show(i64 v23)",
	"  call.void $show(i64 v24)",
	"  call.blk $ret_dd(i64 9) ret A3 [v15]",
	"  v25 = load.f64 [v15+0] align 8",
	"  v26 = load.f64 [v15+8] align 8",
	"  v27 = fptosi.i64.f64 v25",
	"  v28 = fptosi.i64.f64 v26",
	"  call.void $show(i64 v27)",
	"  call.void $show(i64 v28)",
	"  v29 = slotaddr s8",
	"  call.blk $ret_big(i64 13) ret A4 [v29]",
	"  v30 = load.i64 [v29+0] align 8",
	"  v31 = load.i64 [v29+8] align 8",
	"  v32 = load.i64 [v29+16] align 8",
	"  call.void $show(i64 v30)",
	"  call.void $show(i64 v31)",
	"  call.void $show(i64 v32)",
	"  call.blk $ret_if(i64 -6) ret A5 [v15]",
	"  v33 = load.i32 [v15+0] align 4",
	"  v34 = sext.i64.i32 v33",
	"  v35 = load.f32 [v15+4] align 4",
	"  v36 = fptosi.i64.f32 v35",
	"  call.void $show(i64 v34)",
	"  call.void $show(i64 v36)",
	"  v50 = slotaddr s9",
	"  v51 = slotaddr s10",
	"  v52 = slotaddr s11",
	"  v53 = slotaddr s12",
	"  store.i8 [v50+0], 2 align 1",
	"  store.i8 [v50+1], 3 align 1",
	"  store.i8 [v50+2], 4 align 1",
	"  store.i8 [v51+0], 5 align 1",
	"  store.i8 [v51+4], 6 align 1",
	"  store.i16 [v52+0], -7 align 2",
	"  store.i16 [v52+2], 8 align 2",
	"  store.i16 [v52+4], -9 align 2",
	"  store.i8 [v53+0], 10 align 1",
	"  store.i8 [v53+7], 11 align 1",
	"  store.i8 [v53+8], 12 align 1",
	"  store.i8 [v53+11], 13 align 1",
	"  v54 = call.i64 $take_odd(blk A7 v50, blk A8 v51, blk A9 v52, blk A10 v53)",
	"  call.void $show(i64 v54)",
	"  call.blk $ret_c3(i64 100) ret A7 [v50]",
	"  v55 = load.i8 [v50+0] align 1",
	"  v56 = load.i8 [v50+1] align 1",
	"  v57 = load.i8 [v50+2] align 1",
	"  v58 = zext.i64.i8 v55",
	"  v59 = zext.i64.i8 v56",
	"  v60 = zext.i64.i8 v57",
	"  call.void $show(i64 v58)",
	"  call.void $show(i64 v59)",
	"  call.void $show(i64 v60)",
	"  call.blk $ret_c5(i64 20) ret A8 [v51]",
	"  v61 = load.i8 [v51+0] align 1",
	"  v62 = load.i8 [v51+4] align 1",
	"  v63 = zext.i64.i8 v61",
	"  v64 = zext.i64.i8 v62",
	"  call.void $show(i64 v63)",
	"  call.void $show(i64 v64)",
	"  call.blk $ret_c6(i64 1000) ret A9 [v52]",
	"  v65 = load.i16 [v52+0] align 2",
	"  v66 = load.i16 [v52+2] align 2",
	"  v67 = load.i16 [v52+4] align 2",
	"  v68 = zext.i64.i16 v65",
	"  v69 = zext.i64.i16 v66",
	"  v70 = zext.i64.i16 v67",
	"  call.void $show(i64 v68)",
	"  call.void $show(i64 v69)",
	"  call.void $show(i64 v70)",
	"  call.blk $ret_c12(i64 50) ret A10 [v53]",
	"  v71 = load.i8 [v53+0] align 1",
	"  v72 = load.i8 [v53+7] align 1",
	"  v73 = load.i8 [v53+8] align 1",
	"  v74 = load.i8 [v53+11] align 1",
	"  v75 = zext.i64.i8 v71",
	"  v76 = zext.i64.i8 v72",
	"  v77 = zext.i64.i8 v73",
	"  v78 = zext.i64.i8 v74",
	"  call.void $show(i64 v75)",
	"  call.void $show(i64 v76)",
	"  call.void $show(i64 v77)",
	"  call.void $show(i64 v78)",
	"  v80 = slotaddr s13",
	"  store.i8 [v80+0], -3 align 1",
	"  store.i32 [v80+1], 100000 align 1",
	"  store.i16 [v80+5], -200 align 1",
	"  v81 = call.i64 $take_packed(blk A11 v80, i32 -9)",
	"  call.void $show(i64 v81)",
	"  call.blk $ret_packed(i64 7) ret A11 [v80]",
	"  v82 = load.i8 [v80+0] align 1",
	"  v83 = load.i32 [v80+1] align 1",
	"  v84 = load.i16 [v80+5] align 1",
	"  v85 = zext.i64.i8 v82",
	"  v86 = zext.i64.i32 v83",
	"  v87 = zext.i64.i16 v84",
	"  call.void $show(i64 v85)",
	"  call.void $show(i64 v86)",
	"  call.void $show(i64 v87)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_varargs[] = {
	"func $va_sum global (i32 v1, ...) -> i64 {",
	"  slot s0 size 24 align 8 taken \"ap\"",
	"b0:",
	"  v2 = slotaddr s0",
	"  vastart [v2]",
	"  v3 = copy.i32 0",
	"  v4 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v5 = icmp.slt.i32 v3, v1",
	"  cbr v5, b2, b3",
	"b2:",
	"  v6 = vaarg.i64 [v2]",
	"  v4 = add.i64 v4, v6",
	"  v3 = add.i32 v3, 1",
	"  br b1",
	"b3:",
	"  vaend [v2]",
	"  ret v4",
	"}",
	"func $va_mix global (i32 v1, ...) -> i64 {",
	"  slot s0 size 24 align 8 taken \"ap\"",
	"b0:",
	"  v2 = slotaddr s0",
	"  vastart [v2]",
	"  v3 = copy.i32 0",
	"  v4 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v5 = icmp.slt.i32 v3, v1",
	"  cbr v5, b2, b3",
	"b2:",
	"  v6 = and.i32 v3, 1",
	"  v7 = icmp.eq.i32 v6, 0",
	"  cbr v7, b4, b5",
	"b3:",
	"  vaend [v2]",
	"  ret v4",
	"b4:",
	"  v8 = vaarg.i64 [v2]",
	"  v9 = mul.i64 v8, 3",
	"  v4 = add.i64 v4, v9",
	"  br b6",
	"b5:",
	"  v10 = vaarg.f64 [v2]",
	"  v11 = fptosi.i64.f64 v10",
	"  v12 = mul.i64 v11, 5",
	"  v4 = add.i64 v4, v12",
	"  br b6",
	"b6:",
	"  v3 = add.i32 v3, 1",
	"  br b1",
	"}",
	"func $va_copy global (i32 v1, ...) -> i64 {",
	"  slot s0 size 24 align 8 taken \"ap\"",
	"  slot s1 size 24 align 8 taken \"ap2\"",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  vastart [v2]",
	"  vacopy [v3], [v2]",
	"  v4 = copy.i32 0",
	"  v5 = copy.i64 0",
	"  v6 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v7 = icmp.slt.i32 v4, v1",
	"  cbr v7, b2, b3",
	"b2:",
	"  v8 = vaarg.i64 [v2]",
	"  v5 = add.i64 v5, v8",
	"  v9 = vaarg.i64 [v3]",
	"  v6 = add.i64 v6, v9",
	"  v4 = add.i32 v4, 1",
	"  br b1",
	"b3:",
	"  vaend [v2]",
	"  vaend [v3]",
	"  v10 = mul.i64 v5, 7",
	"  v11 = add.i64 v10, v6",
	"  ret v11",
	"}",
	"func $main global () -> i32 {",
	"b0:",
	"  v1 = call.i64 $va_sum(i32 3, i64 10, i64 20, i64 30) fixed 1 variadic",
	"  call.void $show(i64 v1)",
	"  v2 = call.i64 $va_sum(i32 10, i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10) fixed 1 variadic",
	"  call.void $show(i64 v2)",
	"  v3 = const.f64 0x4004000000000000",
	"  v4 = const.f64 0x4012000000000000",
	"  v5 = const.f64 0x401a000000000000",
	"  v6 = call.i64 $va_mix(i32 6, i64 1, f64 v3, i64 3, f64 v4, i64 5, f64 v5) fixed 1 variadic",
	"  call.void $show(i64 v6)",
	"  v7 = const.f64 0x4020000000000000",
	"  v8 = call.i64 $va_mix(i32 12, i64 1, f64 v3, i64 3, f64 v4, i64 5, f64 v5, i64 7, f64 v7, i64 9, f64 v3, i64 11, f64 v4) fixed 1 variadic",
	"  call.void $show(i64 v8)",
	"  v9 = call.i64 $va_copy(i32 8, i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8) fixed 1 variadic",
	"  call.void $show(i64 v9)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_alloca[] = {
	"func $alloca_fn global (i64 v1, i32 v2) -> i64 {",
	"b0:",
	"  v3 = alloca v1 align 16",
	"  v4 = alloca 24 align 8",
	"  v5 = alloca 100 align 16",
	"  v6 = sub.i64 v1, 1",
	"  v7 = add.i64 v3, v6",
	"  v8 = trunc.i8.i32 v2",
	"  store.i8 [v3+0], v8 align 1",
	"  store.i8 [v7+0], 77 align 1",
	"  store.i64 [v4+8], v1 align 8",
	"  store.i8 [v5+99], 5 align 1",
	"  v9 = load.i8 [v3+0] align 1",
	"  v10 = load.i8 [v7+0] align 1",
	"  v11 = load.i64 [v4+8] align 8",
	"  v12 = load.i8 [v5+99] align 1",
	"  v13 = zext.i64.i8 v9",
	"  v14 = zext.i64.i8 v10",
	"  v15 = zext.i64.i8 v12",
	"  v16 = add.i64 v13, v14",
	"  v17 = add.i64 v16, v11",
	"  v18 = add.i64 v17, v15",
	"  v19 = and.i64 v3, 15",
	"  v20 = and.i64 v5, 15",
	"  v21 = add.i64 v18, v19",
	"  v22 = add.i64 v21, v20",
	"  ret v22",
	"}",
	"func $alloca_loop global (i32 v1) -> i64 {",
	"b0:",
	"  v2 = copy.i32 0",
	"  v3 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v4 = icmp.slt.i32 v2, v1",
	"  cbr v4, b2, b3",
	"b2:",
	"  v5 = alloca 64 align 16",
	"  v6 = sext.i64.i32 v2",
	"  store.i64 [v5+56], v6 align 8",
	"  v7 = load.i64 [v5+56] align 8",
	"  v3 = add.i64 v3, v7",
	"  v8 = and.i64 v5, 15",
	"  v3 = add.i64 v3, v8",
	"  v2 = add.i32 v2, 1",
	"  br b1",
	"b3:",
	"  ret v3",
	"}",
	"func $main global () -> i32 {",
	"b0:",
	"  v1 = call.i64 $alloca_fn(i64 40, i32 0x1ff)",
	"  call.void $show(i64 v1)",
	"  v2 = call.i64 $alloca_fn(i64 1, i32 3)",
	"  call.void $show(i64 v2)",
	"  v3 = call.i64 $alloca_loop(i32 100)",
	"  call.void $show(i64 v3)",
	"  v4 = call.i64 $alloca_fn(i64 4096, i32 -2)",
	"  call.void $show(i64 v4)",
	"  v5 = call.i64 $alloca_loop(i32 3)",
	"  call.void $show(i64 v5)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_switch[] = {
	"func $sw_table global (i32 v1) -> i32 {",
	"b0:",
	"  switch.i32 v1 [0: b1, 1: b2, 2: b1, 3: b2, 4: b1, 5: b2, 6: b1] default b3",
	"b1:",
	"  ret 1",
	"b2:",
	"  ret 2",
	"b3:",
	"  ret 3",
	"}",
	"func $sw_neg global (i32 v1) -> i32 {",
	"b0:",
	"  switch.i32 v1 [0: b1, 1: b2, 2: b1, 0xfffffffc: b1, 0xfffffffd: b2, 0xfffffffe: b1, 0xffffffff: b2] default b3",
	"b1:",
	"  ret 10",
	"b2:",
	"  ret 20",
	"b3:",
	"  ret 30",
	"}",
	"func $sw_chain global (i64 v1) -> i32 {",
	"b0:",
	"  switch.i64 v1 [1: b1, 1000: b2, 0x100000000: b2, 0xffffffffffffffff: b1] default b3",
	"b1:",
	"  ret 11",
	"b2:",
	"  ret 22",
	"b3:",
	"  ret 33",
	"}",
	"func $sw_narrow global (i8 v1) -> i32 {",
	"b0:",
	"  switch.i8 v1 [0: b1, 1: b2, 2: b1, 3: b2, 4: b1, 5: b2, 0xfe: b1, 0xff: b2] default b3",
	"b1:",
	"  ret 7",
	"b2:",
	"  ret 8",
	"b3:",
	"  ret 9",
	"}",
	"func $sw_empty global (i32 v1) -> i32 {",
	"b0:",
	"  switch.i32 v1 [] default b1",
	"b1:",
	"  ret 5",
	"}",
	"func $sw_one global (i32 v1) -> i32 {",
	"b0:",
	"  switch.i32 v1 [42: b1] default b2",
	"b1:",
	"  ret 1",
	"b2:",
	"  ret 2",
	"}",
	"func $sw_wide global (i64 v1) -> i32 {",
	"b0:",
	"  switch.i64 v1 [0x7ffffffffffffffe: b1, 0x7fffffffffffffff: b2, 0x8000000000000000: b1, 0x8000000000000001: b2] default b3",
	"b1:",
	"  ret 41",
	"b2:",
	"  ret 42",
	"b3:",
	"  ret 43",
	"}",
	"func $main global () -> i32 {",
	"b0:",
	"  v1 = copy.i32 -3",
	"  br b1",
	"b1:",
	"  v2 = icmp.slt.i32 v1, 10",
	"  cbr v2, b2, b3",
	"b2:",
	"  v3 = call.i32 $sw_table(i32 v1)",
	"  v4 = sext.i64.i32 v3",
	"  call.void $show(i64 v4)",
	"  v5 = call.i32 $sw_neg(i32 v1)",
	"  v6 = sext.i64.i32 v5",
	"  call.void $show(i64 v6)",
	"  v7 = call.i32 $sw_one(i32 v1)",
	"  v8 = sext.i64.i32 v7",
	"  call.void $show(i64 v8)",
	"  v9 = call.i32 $sw_empty(i32 v1)",
	"  v10 = sext.i64.i32 v9",
	"  call.void $show(i64 v10)",
	"  v1 = add.i32 v1, 1",
	"  br b1",
	"b3:",
	"  v11 = call.i32 $sw_one(i32 42)",
	"  v12 = sext.i64.i32 v11",
	"  call.void $show(i64 v12)",
	"  v13 = copy.i32 0",
	"  br b4",
	"b4:",
	"  v14 = icmp.slt.i32 v13, 256",
	"  cbr v14, b5, b6",
	"b5:",
	"  v15 = trunc.i8.i32 v13",
	"  v16 = call.i32 $sw_narrow(i8 v15)",
	"  v17 = sext.i64.i32 v16",
	"  call.void $show(i64 v17)",
	"  v13 = add.i32 v13, 1",
	"  br b4",
	"b6:",
	"  v18 = call.i32 $sw_chain(i64 0)",
	"  call.void $show32(i32 v18)",
	"  v19 = call.i32 $sw_chain(i64 1)",
	"  call.void $show32(i32 v19)",
	"  v20 = call.i32 $sw_chain(i64 1000)",
	"  call.void $show32(i32 v20)",
	"  v21 = call.i32 $sw_chain(i64 0x100000000)",
	"  call.void $show32(i32 v21)",
	"  v22 = call.i32 $sw_chain(i64 0xffffffffffffffff)",
	"  call.void $show32(i32 v22)",
	"  v23 = call.i32 $sw_chain(i64 0x1ffffffff)",
	"  call.void $show32(i32 v23)",
	"  v24 = call.i32 $sw_wide(i64 0x7ffffffffffffffe)",
	"  call.void $show32(i32 v24)",
	"  v25 = call.i32 $sw_wide(i64 0x7fffffffffffffff)",
	"  call.void $show32(i32 v25)",
	"  v26 = call.i32 $sw_wide(i64 0x8000000000000000)",
	"  call.void $show32(i32 v26)",
	"  v27 = call.i32 $sw_wide(i64 0x8000000000000001)",
	"  call.void $show32(i32 v27)",
	"  v28 = call.i32 $sw_wide(i64 5)",
	"  call.void $show32(i32 v28)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_float_show[] = {
	"func $show_f64 local (f64 v1) -> void {",
	"  slot s0 size 8 align 8 taken",
	"b0:",
	"  v2 = fcmp.fne.f64 v1, v1",
	"  cbr v2, b1, b2",
	"b1:",
	"  call.void $show(i64 0xdeadbeef)",
	"  ret",
	"b2:",
	"  v3 = slotaddr s0",
	"  store.f64 [v3+0], v1 align 8",
	"  v4 = load.i64 [v3+0] align 8",
	"  call.void $show(i64 v4)",
	"  ret",
	"}",
	"func $show_f32 local (f32 v1) -> void {",
	"  slot s0 size 4 align 4 taken",
	"b0:",
	"  v2 = fcmp.fne.f32 v1, v1",
	"  cbr v2, b1, b2",
	"b1:",
	"  call.void $show(i64 0xdeadbeef)",
	"  ret",
	"b2:",
	"  v3 = slotaddr s0",
	"  store.f32 [v3+0], v1 align 4",
	"  v4 = load.i32 [v3+0] align 4",
	"  v5 = zext.i64.i32 v4",
	"  call.void $show(i64 v5)",
	"  ret",
	"}",
	"func $show_f80 local (f80 v1) -> void {",
	"  slot s0 size 16 align 16 taken",
	"b0:",
	"  v2 = fcmp.fne.f80 v1, v1",
	"  cbr v2, b1, b2",
	"b1:",
	"  call.void $show(i64 0xdeadbeef)",
	"  ret",
	"b2:",
	"  v3 = slotaddr s0",
	"  store.f80 [v3+0], v1 align 16",
	"  v4 = load.i64 [v3+0] align 8",
	"  v5 = load.i16 [v3+8] align 2",
	"  v6 = zext.i64.i16 v5",
	"  call.void $show(i64 v4)",
	"  call.void $show(i64 v6)",
	"  ret",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_narrow[] = {
	"declare func $host_uc_value",
	"declare func $host_ss_value",
	"declare func $host_uc_ret",
	"declare func $host_ss_ret",
	"func $gen_uc_ret global (i32 v1) -> i8 {",
	"b0:",
	"  v2 = trunc.i8.i32 v1",
	"  ret v2",
	"}",
	"func $gen_ss_ret global (i32 v1) -> i16 {",
	"b0:",
	"  v2 = trunc.i16.i32 v1",
	"  ret v2",
	"}",
	"func $gen_uc_arg global (i8 v1) -> i32 {",
	"b0:",
	"  v2 = zext.i32.i8 v1",
	"  ret v2",
	"}",
	"func $gen_ss_arg global (i16 v1) -> i32 {",
	"b0:",
	"  v2 = sext.i32.i16 v1",
	"  ret v2",
	"}",
	"func $call_uc global (i32 v1) -> i32 {",
	"b0:",
	"  v2 = trunc.i8.i32 v1",
	"  v3 = call.i32 $host_uc_value(i8 v2)",
	"  ret v3",
	"}",
	"func $call_ss global (i32 v1) -> i32 {",
	"b0:",
	"  v2 = trunc.i16.i32 v1",
	"  v3 = call.i32 $host_ss_value(i16 v2)",
	"  ret v3",
	"}",
	"func $call_uc_ret global (i32 v1) -> i32 {",
	"b0:",
	"  v2 = call.i8 $host_uc_ret(i32 v1)",
	"  v3 = zext.i32.i8 v2",
	"  ret v3",
	"}",
	"func $call_ss_ret global (i32 v1) -> i32 {",
	"b0:",
	"  v2 = call.i16 $host_ss_ret(i32 v1)",
	"  v3 = sext.i32.i16 v2",
	"  ret v3",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_struct_host[] = {
	"agg A0 size 16 align 8 leaves 0:i64 8:i64",
	"agg A1 size 16 align 8 leaves 0:i64 8:f64",
	"agg A2 size 8 align 4 leaves 0:f32 4:f32",
	"agg A3 size 16 align 8 leaves 0:f64 8:f64",
	"agg A4 size 24 align 8",
	"agg A5 size 8 align 4 leaves 0:i32 4:f32",
	"agg A6 size 8 align 4 leaves 0:i32 4:i32",
	"agg A7 size 3 align 1 leaves 0:i8 1:i8 2:i8",
	"agg A8 size 5 align 1 leaves 0:i8 1:i8 2:i8 3:i8 4:i8",
	"agg A9 size 6 align 2 leaves 0:i16 2:i16 4:i16",
	"agg A10 size 12 align 1 leaves 0:i8 1:i8 2:i8 3:i8 4:i8 5:i8 6:i8 7:i8 8:i8 9:i8 10:i8 11:i8",
	"declare func $host_take_odd",
	"declare func $host_make_c3",
	"declare func $host_make_c5",
	"declare func $host_make_c6",
	"declare func $host_make_c12",
	"agg A11 size 7 align 1 leaves 0:i8 1:i32 5:i16",
	"declare func $host_take_packed",
	"declare func $host_make_packed",
	"declare func $host_take_structs",
	"declare func $host_make_pair",
	"declare func $host_make_mixed",
	"declare func $host_make_big",
	"declare func $host_make_floats",
	"declare func $host_make_doubles",
	"declare func $host_make_int_float",
	"func $call_take global (i64 v1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 16 align 8 taken",
	"  slot s2 size 8 align 4 taken",
	"  slot s3 size 16 align 8 taken",
	"  slot s4 size 24 align 8 taken",
	"  slot s5 size 8 align 4 taken",
	"  slot s6 size 8 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = slotaddr s2",
	"  v5 = slotaddr s3",
	"  v6 = slotaddr s4",
	"  v7 = slotaddr s5",
	"  v8 = slotaddr s6",
	"  store.i64 [v2+0], v1 align 8",
	"  v9 = mul.i64 v1, 2",
	"  store.i64 [v2+8], v9 align 8",
	"  v10 = mul.i64 v1, 3",
	"  store.i64 [v3+0], v10 align 8",
	"  v11 = mul.i64 v1, 5",
	"  v12 = sitofp.f64.i64 v11",
	"  store.f64 [v3+8], v12 align 8",
	"  v13 = sitofp.f32.i64 v1",
	"  store.f32 [v4+0], v13 align 4",
	"  v14 = add.i64 v1, 1",
	"  v15 = sitofp.f32.i64 v14",
	"  store.f32 [v4+4], v15 align 4",
	"  v16 = sitofp.f64.i64 v1",
	"  store.f64 [v5+0], v16 align 8",
	"  v17 = mul.i64 v1, 2",
	"  v18 = sitofp.f64.i64 v17",
	"  store.f64 [v5+8], v18 align 8",
	"  store.i64 [v6+0], v1 align 8",
	"  store.i64 [v6+8], v14 align 8",
	"  v19 = add.i64 v1, 2",
	"  store.i64 [v6+16], v19 align 8",
	"  v20 = trunc.i32.i64 v1",
	"  store.i32 [v7+0], v20 align 4",
	"  store.f32 [v7+4], v13 align 4",
	"  store.i32 [v8+0], v20 align 4",
	"  v21 = add.i64 v1, 7",
	"  v22 = trunc.i32.i64 v21",
	"  store.i32 [v8+4], v22 align 4",
	"  v23 = mul.i64 v1, 11",
	"  v24 = call.i64 $host_take_structs(blk A0 v2, blk A1 v3, blk A2 v4, blk A3 v5, blk A4 v6, blk A5 v7, blk A6 v8, i64 v23)",
	"  ret v24",
	"}",
	"func $call_make global (i64 v1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 16 align 8 taken",
	"  slot s2 size 24 align 8 taken",
	"  slot s3 size 8 align 4 taken",
	"  slot s4 size 16 align 8 taken",
	"  slot s5 size 8 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = slotaddr s2",
	"  v5 = slotaddr s3",
	"  v6 = slotaddr s4",
	"  v7 = slotaddr s5",
	"  call.blk $host_make_pair(i64 v1) ret A0 [v2]",
	"  call.blk $host_make_mixed(i64 v1) ret A1 [v3]",
	"  call.blk $host_make_big(i64 v1) ret A4 [v4]",
	"  call.blk $host_make_floats(i64 v1) ret A2 [v5]",
	"  call.blk $host_make_doubles(i64 v1) ret A3 [v6]",
	"  call.blk $host_make_int_float(i64 v1) ret A5 [v7]",
	"  v8 = load.i64 [v2+0] align 8",
	"  v9 = load.i64 [v2+8] align 8",
	"  v10 = mul.i64 v8, 3",
	"  v11 = add.i64 v10, v9",
	"  v12 = load.i64 [v3+0] align 8",
	"  v13 = load.f64 [v3+8] align 8",
	"  v14 = fptosi.i64.f64 v13",
	"  v15 = mul.i64 v12, 3",
	"  v16 = add.i64 v15, v14",
	"  v17 = load.i64 [v4+0] align 8",
	"  v18 = load.i64 [v4+8] align 8",
	"  v19 = load.i64 [v4+16] align 8",
	"  v20 = add.i64 v17, v18",
	"  v21 = add.i64 v20, v19",
	"  v22 = load.f32 [v5+0] align 4",
	"  v23 = load.f32 [v5+4] align 4",
	"  v24 = fptosi.i64.f32 v22",
	"  v25 = fptosi.i64.f32 v23",
	"  v26 = mul.i64 v24, 3",
	"  v27 = add.i64 v26, v25",
	"  v28 = load.f64 [v6+0] align 8",
	"  v29 = load.f64 [v6+8] align 8",
	"  v30 = fptosi.i64.f64 v28",
	"  v31 = fptosi.i64.f64 v29",
	"  v32 = mul.i64 v30, 3",
	"  v33 = add.i64 v32, v31",
	"  v34 = load.i32 [v7+0] align 4",
	"  v35 = load.f32 [v7+4] align 4",
	"  v36 = sext.i64.i32 v34",
	"  v37 = fptosi.i64.f32 v35",
	"  v38 = mul.i64 v36, 3",
	"  v39 = add.i64 v38, v37",
	"  v40 = mul.i64 v11, 1",
	"  v41 = mul.i64 v16, 7",
	"  v42 = mul.i64 v21, 13",
	"  v43 = mul.i64 v27, 17",
	"  v44 = mul.i64 v33, 19",
	"  v45 = mul.i64 v39, 23",
	"  v46 = add.i64 v40, v41",
	"  v47 = add.i64 v46, v42",
	"  v48 = add.i64 v47, v43",
	"  v49 = add.i64 v48, v44",
	"  v50 = add.i64 v49, v45",
	"  ret v50",
	"}",
	"func $call_odd global (i64 v1) -> i64 {",
	"  slot s0 size 3 align 1 taken",
	"  slot s1 size 5 align 1 taken",
	"  slot s2 size 6 align 2 taken",
	"  slot s3 size 12 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = slotaddr s2",
	"  v5 = slotaddr s3",
	"  v6 = trunc.i8.i64 v1",
	"  store.i8 [v2+0], v6 align 1",
	"  v7 = add.i64 v1, 1",
	"  v8 = trunc.i8.i64 v7",
	"  store.i8 [v2+1], v8 align 1",
	"  v9 = add.i64 v1, 2",
	"  v10 = trunc.i8.i64 v9",
	"  store.i8 [v2+2], v10 align 1",
	"  v11 = add.i64 v1, 3",
	"  v12 = trunc.i8.i64 v11",
	"  store.i8 [v3+0], v12 align 1",
	"  v13 = add.i64 v1, 4",
	"  v14 = trunc.i8.i64 v13",
	"  store.i8 [v3+1], v14 align 1",
	"  v15 = add.i64 v1, 5",
	"  v16 = trunc.i8.i64 v15",
	"  store.i8 [v3+2], v16 align 1",
	"  v17 = add.i64 v1, 6",
	"  v18 = trunc.i8.i64 v17",
	"  store.i8 [v3+3], v18 align 1",
	"  v19 = add.i64 v1, 7",
	"  v20 = trunc.i8.i64 v19",
	"  store.i8 [v3+4], v20 align 1",
	"  v21 = trunc.i16.i64 v1",
	"  store.i16 [v4+0], v21 align 2",
	"  v22 = mul.i64 v1, 3",
	"  v23 = trunc.i16.i64 v22",
	"  store.i16 [v4+2], v23 align 2",
	"  v24 = mul.i64 v1, 5",
	"  v25 = trunc.i16.i64 v24",
	"  store.i16 [v4+4], v25 align 2",
	"  v26 = copy.i64 0",
	"  br b1",
	"b1:",
	"  v27 = icmp.slt.i64 v26, 12",
	"  cbr v27, b2, b3",
	"b2:",
	"  v28 = add.i64 v5, v26",
	"  v29 = mul.i64 v26, 3",
	"  v30 = add.i64 v29, v1",
	"  v31 = trunc.i8.i64 v30",
	"  store.i8 [v28+0], v31 align 1",
	"  v26 = add.i64 v26, 1",
	"  br b1",
	"b3:",
	"  v32 = call.i64 $host_take_odd(blk A7 v2, blk A8 v3, blk A9 v4, blk A10 v5)",
	"  ret v32",
	"}",
	"func $call_make_odd global (i64 v1) -> i64 {",
	"  slot s0 size 3 align 1 taken",
	"  slot s1 size 5 align 1 taken",
	"  slot s2 size 6 align 2 taken",
	"  slot s3 size 12 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = slotaddr s2",
	"  v5 = slotaddr s3",
	"  call.blk $host_make_c3(i64 v1) ret A7 [v2]",
	"  call.blk $host_make_c5(i64 v1) ret A8 [v3]",
	"  call.blk $host_make_c6(i64 v1) ret A9 [v4]",
	"  call.blk $host_make_c12(i64 v1) ret A10 [v5]",
	"  v6 = load.i8 [v2+0] align 1",
	"  v7 = load.i8 [v2+2] align 1",
	"  v8 = load.i8 [v3+0] align 1",
	"  v9 = load.i8 [v3+4] align 1",
	"  v10 = load.i16 [v4+0] align 2",
	"  v11 = load.i16 [v4+4] align 2",
	"  v12 = load.i8 [v5+0] align 1",
	"  v13 = load.i8 [v5+7] align 1",
	"  v14 = load.i8 [v5+11] align 1",
	"  v15 = zext.i64.i8 v6",
	"  v16 = zext.i64.i8 v7",
	"  v17 = zext.i64.i8 v8",
	"  v18 = zext.i64.i8 v9",
	"  v19 = sext.i64.i16 v10",
	"  v20 = sext.i64.i16 v11",
	"  v21 = zext.i64.i8 v12",
	"  v22 = zext.i64.i8 v13",
	"  v23 = zext.i64.i8 v14",
	"  v24 = mul.i64 v16, 3",
	"  v25 = mul.i64 v17, 5",
	"  v26 = mul.i64 v18, 7",
	"  v27 = mul.i64 v19, 11",
	"  v28 = mul.i64 v20, 13",
	"  v29 = mul.i64 v21, 17",
	"  v30 = mul.i64 v22, 19",
	"  v31 = mul.i64 v23, 23",
	"  v32 = add.i64 v15, v24",
	"  v33 = add.i64 v32, v25",
	"  v34 = add.i64 v33, v26",
	"  v35 = add.i64 v34, v27",
	"  v36 = add.i64 v35, v28",
	"  v37 = add.i64 v36, v29",
	"  v38 = add.i64 v37, v30",
	"  v39 = add.i64 v38, v31",
	"  ret v39",
	"}",
	"func $call_packed global (i64 v1) -> i64 {",
	"  slot s0 size 7 align 1 taken",
	"  slot s1 size 7 align 1 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = trunc.i8.i64 v1",
	"  store.i8 [v2+0], v4 align 1",
	"  v5 = mul.i64 v1, 7",
	"  v6 = trunc.i32.i64 v5",
	"  store.i32 [v2+1], v6 align 1",
	"  v7 = mul.i64 v1, 9",
	"  v8 = trunc.i16.i64 v7",
	"  store.i16 [v2+5], v8 align 1",
	"  v9 = call.i64 $host_take_packed(blk A11 v2, i32 5)",
	"  call.blk $host_make_packed(i64 v1) ret A11 [v3]",
	"  v10 = load.i8 [v3+0] align 1",
	"  v11 = load.i32 [v3+1] align 1",
	"  v12 = load.i16 [v3+5] align 1",
	"  v13 = sext.i64.i8 v10",
	"  v14 = sext.i64.i32 v11",
	"  v15 = sext.i64.i16 v12",
	"  v16 = mul.i64 v14, 3",
	"  v17 = mul.i64 v15, 5",
	"  v18 = add.i64 v13, v16",
	"  v19 = add.i64 v18, v17",
	"  v20 = mul.i64 v9, 1000",
	"  v21 = add.i64 v19, v20",
	"  ret v21",
	"}",
	NULL
};

/*
 * The IR text of a module whose functions take an aggregate larger than the
 * inline copy on the stack, with scalars in registers after it: the copy in
 * the entry calls memcpy, which must not destroy the registers still unread.
 */
static const char *const text_struct_large[] = {
	"agg A0 size 160 align 8",
	"func $take_large global (blk A0 s0, i64 v1, f64 v2, i64 v3) -> i64 {",
	"  slot s0 size 160 align 8 taken",
	"b0:",
	"  v4 = slotaddr s0",
	"  v5 = load.i64 [v4+0] align 8",
	"  v6 = load.i64 [v4+152] align 8",
	"  v7 = mul.i64 v1, 10",
	"  v8 = fptosi.i64.f64 v2",
	"  v9 = mul.i64 v8, 100",
	"  v10 = mul.i64 v3, 1000",
	"  v11 = add.i64 v5, v6",
	"  v12 = add.i64 v11, v7",
	"  v13 = add.i64 v12, v9",
	"  v14 = add.i64 v13, v10",
	"  ret v14",
	"}",
	"func $ret_large global (blk A0 s0, i64 v1) -> blk A0 {",
	"  slot s0 size 160 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+8], v1 align 8",
	"  ret v2",
	"}",
	"func $main global () -> i32 {",
	"  slot s0 size 160 align 8 taken",
	"  slot s1 size 160 align 8 taken",
	"b0:",
	"  v1 = slotaddr s0",
	"  v2 = slotaddr s1",
	"  store.i64 [v1+0], 7 align 8",
	"  store.i64 [v1+8], 0 align 8",
	"  store.i64 [v1+152], -3 align 8",
	"  v3 = const.f64 0x4000000000000000",
	"  v4 = call.i64 $take_large(blk A0 v1, i64 5, f64 v3, i64 -4)",
	"  call.void $show(i64 v4)",
	"  call.blk $ret_large(blk A0 v1, i64 9) ret A0 [v2]",
	"  v5 = load.i64 [v2+0] align 8",
	"  v6 = load.i64 [v2+8] align 8",
	"  v7 = load.i64 [v2+152] align 8",
	"  call.void $show(i64 v5)",
	"  call.void $show(i64 v6)",
	"  call.void $show(i64 v7)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_x87[] = {
	"func $ld_add global (f80 v1, f80 v2) -> f80 {",
	"b0:",
	"  v3 = fadd.f80 v1, v2",
	"  ret v3",
	"}",
	"func $ld_sub global (f80 v1, f80 v2) -> f80 {",
	"b0:",
	"  v3 = fsub.f80 v1, v2",
	"  ret v3",
	"}",
	"func $ld_mul global (f80 v1, f80 v2) -> f80 {",
	"b0:",
	"  v3 = fmul.f80 v1, v2",
	"  ret v3",
	"}",
	"func $ld_div global (f80 v1, f80 v2) -> f80 {",
	"b0:",
	"  v3 = fdiv.f80 v1, v2",
	"  ret v3",
	"}",
	"func $ld_neg global (f80 v1) -> f80 {",
	"b0:",
	"  v2 = fneg.f80 v1",
	"  ret v2",
	"}",
	"func $ld_lt global (f80 v1, f80 v2) -> i32 {",
	"b0:",
	"  v3 = fcmp.flt.f80 v1, v2",
	"  ret v3",
	"}",
	"func $ld_eq global (f80 v1, f80 v2) -> i32 {",
	"b0:",
	"  v3 = fcmp.feq.f80 v1, v2",
	"  ret v3",
	"}",
	"func $ld_chain global (f80 v1, f80 v2, f80 v3) -> f80 {",
	"b0:",
	"  v4 = call.f80 $ld_add(f80 v1, f80 v2)",
	"  v5 = call.f80 $ld_mul(f80 v4, f80 v3)",
	"  v6 = call.f80 $ld_div(f80 v5, f80 v1)",
	"  v7 = call.f80 $ld_neg(f80 v6)",
	"  ret v7",
	"}",
	"func $ld_from_i64 global (i64 v1) -> f80 {",
	"b0:",
	"  v2 = sitofp.f80.i64 v1",
	"  ret v2",
	"}",
	"func $ld_to_i64 global (f80 v1) -> i64 {",
	"b0:",
	"  v2 = fptosi.i64.f80 v1",
	"  ret v2",
	"}",
	"func $ld_from_double global (f64 v1) -> f80 {",
	"b0:",
	"  v2 = fpext.f80.f64 v1",
	"  ret v2",
	"}",
	"func $ld_to_double global (f80 v1) -> f64 {",
	"b0:",
	"  v2 = fptrunc.f64.f80 v1",
	"  ret v2",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_sse[] = {
	"agg A0 size 8 align 4 leaves 0:f32 4:f32",
	"agg A1 size 16 align 8 leaves 0:f64 8:f64",
	"func $sse_many global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f32 v11, i32 v12) -> f64 {",
	"b0:",
	"  v13 = fmul.f64 v2, v1",
	"  v14 = fadd.f64 v13, v3",
	"  v15 = fmul.f64 v14, v4",
	"  v16 = fadd.f64 v15, v5",
	"  v17 = fmul.f64 v16, v6",
	"  v18 = fadd.f64 v17, v7",
	"  v19 = fmul.f64 v18, v8",
	"  v20 = fadd.f64 v19, v9",
	"  v21 = fmul.f64 v20, v10",
	"  v22 = fpext.f64.f32 v11",
	"  v23 = fadd.f64 v21, v22",
	"  v24 = sitofp.f64.i32 v12",
	"  v25 = fadd.f64 v23, v24",
	"  ret v25",
	"}",
	"func $sse_struct global (blk A0 s0, blk A1 s1, f32 v1, f64 v2) -> f64 {",
	"  slot s0 size 8 align 4 taken",
	"  slot s1 size 16 align 8 taken",
	"b0:",
	"  v3 = slotaddr s0",
	"  v4 = load.f32 [v3+0] align 4",
	"  v5 = load.f32 [v3+4] align 4",
	"  v6 = fpext.f64.f32 v4",
	"  v7 = fpext.f64.f32 v5",
	"  v8 = slotaddr s1",
	"  v9 = load.f64 [v8+0] align 8",
	"  v10 = load.f64 [v8+8] align 8",
	"  v11 = fpext.f64.f32 v1",
	"  v12 = fmul.f64 v6, v9",
	"  v13 = fmul.f64 v7, v10",
	"  v14 = fadd.f64 v12, v13",
	"  v15 = fadd.f64 v14, v11",
	"  v16 = fsub.f64 v15, v2",
	"  ret v16",
	"}",
	"func $sse_unary global (f32 v1, f64 v2) -> f64 {",
	"b0:",
	"  v3 = fneg.f32 v1",
	"  v4 = fpext.f64.f32 v3",
	"  v5 = fneg.f64 v2",
	"  v6 = fadd.f64 v4, v5",
	"  ret v6",
	"}",
	"func $sse_float_ret global (f64 v1) -> f32 {",
	"b0:",
	"  v2 = fptrunc.f32.f64 v1",
	"  ret v2",
	"}",
	"func $sse_to_int global (f64 v1, f32 v2) -> i64 {",
	"b0:",
	"  v3 = fptosi.i64.f64 v1",
	"  v4 = fptosi.i64.f32 v2",
	"  v5 = mul.i64 v3, 1000",
	"  v6 = add.i64 v5, v4",
	"  ret v6",
	"}",
	"func $sse_reuse global (f64 v1, i32 v2, f32 v5) -> f64 {",
	"b0:",
	"  v3 = const.f64 0x4000000000000000",
	"  v6 = const.f32 0x40400000",
	"  v4 = copy.i32 0",
	"  br b1",
	"b1:",
	"  v7 = icmp.slt.i32 v4, v2",
	"  cbr v7, b2, b3",
	"b2:",
	"  v3 = fsub.f64 v1, v3",
	"  v3 = fdiv.f64 v1, v3",
	"  v6 = fsub.f32 v5, v6",
	"  v6 = fadd.f32 v5, v6",
	"  v6 = fmul.f32 v6, v5",
	"  v4 = add.i32 v4, 1",
	"  br b1",
	"b3:",
	"  v8 = fpext.f64.f32 v6",
	"  v9 = fadd.f64 v3, v8",
	"  ret v9",
	"}",
	"func $main global () -> i32 {",
	"b0:",
	"  v1 = const.f64 0x3ff0000000000000",
	"  v2 = const.f64 0x4000000000000000",
	"  v3 = const.f64 0x4008000000000000",
	"  v4 = const.f64 0x4010000000000000",
	"  v5 = const.f64 0x4014000000000000",
	"  v6 = const.f64 0x4018000000000000",
	"  v7 = const.f64 0x401c000000000000",
	"  v8 = const.f64 0x4020000000000000",
	"  v9 = const.f64 0x4022000000000000",
	"  v10 = const.f64 0x4024000000000000",
	"  v11 = const.f32 0x3fc00000",
	"  v12 = call.f64 $sse_many(f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f32 v11, i32 -7)",
	"  call.void $show_f64(f64 v12)",
	"  v13 = call.f64 $sse_unary(f32 v11, f64 v2)",
	"  call.void $show_f64(f64 v13)",
	"  v14 = call.f32 $sse_float_ret(f64 v3)",
	"  call.void $show_f32(f32 v14)",
	"  v15 = call.i64 $sse_to_int(f64 v4, f32 v11)",
	"  call.void $show(i64 v15)",
	"  v16 = const.f64 0x4014000000000000",
	"  v17 = const.f32 0x3fc00000",
	"  v18 = call.f64 $sse_reuse(f64 v16, i32 0, f32 v17)",
	"  call.void $show_f64(f64 v18)",
	"  v19 = call.f64 $sse_reuse(f64 v16, i32 1, f32 v17)",
	"  call.void $show_f64(f64 v19)",
	"  v20 = call.f64 $sse_reuse(f64 v16, i32 7, f32 v17)",
	"  call.void $show_f64(f64 v20)",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_snprintf[] = {
	"declare func $snprintf",
	"func $one global (i64 v1) -> i32 {",
	"b0:",
	"  v2 = globaladdr $fmt1",
	"  v3 = globaladdr $str1",
	"  v4 = const.f64 0x400921f9f01b866e",
	"  v5 = call.i32 $snprintf(i64 v1, i64 64, i64 v2, i32 -42, i64 v3, i64 123456789012, f64 v4, i32 120) fixed 3 variadic",
	"  ret v5",
	"}",
	"func $small global (i64 v1) -> i32 {",
	"b0:",
	"  v2 = globaladdr $fmt1",
	"  v3 = globaladdr $str1",
	"  v4 = const.f64 0x400921f9f01b866e",
	"  v5 = call.i32 $snprintf(i64 v1, i64 8, i64 v2, i32 -42, i64 v3, i64 123456789012, f64 v4, i32 120) fixed 3 variadic",
	"  ret v5",
	"}",
	"func $nine global (i64 v1) -> i32 {",
	"b0:",
	"  v2 = globaladdr $fmt2",
	"  v3 = const.f64 0x3ff0000000000000",
	"  v4 = const.f64 0x4000000000000000",
	"  v5 = const.f64 0x4008000000000000",
	"  v6 = const.f64 0x4010000000000000",
	"  v7 = const.f64 0x4014000000000000",
	"  v8 = const.f64 0x4018000000000000",
	"  v9 = const.f64 0x401c000000000000",
	"  v10 = const.f64 0x4020000000000000",
	"  v11 = const.f64 0x4022000000000000",
	"  v12 = call.i32 $snprintf(i64 v1, i64 128, i64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f64 v11) fixed 3 variadic",
	"  ret v12",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const text_far[] = {
	"declare func $host_add3",
	"declare func $host_sum10",
	"declare object $host_counter",
	"object $ptrs size 16 align 8 global {",
	"  ptr $host_add3+0",
	"  ptr $host_sum10+0",
	"}",
	"func $far global (i64 v1) -> i64 {",
	"b0:",
	"  v2 = call.i64 $host_add3(i64 v1, i64 2, i64 3)",
	"  v3 = globaladdr $ptrs",
	"  v4 = load.i64 [v3+0] align 8",
	"  v5 = call.i64 v4(i64 4, i64 5, i64 6)",
	"  v6 = load.i64 [v3+8] align 8",
	"  v7 = call.i64 v6(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 8, i64 9, i64 10)",
	"  v8 = call.i64 $host_sum10(i64 10, i64 9, i64 8, i64 7, i64 6, i64 5, i64 4, i64 3, i64 2, i64 1)",
	"  v9 = globaladdr $host_counter",
	"  v10 = load.i32 [v9+0] align 4",
	"  v11 = add.i32 v10, 100",
	"  store.i32 [v9+0], v11 align 4",
	"  v12 = sext.i64.i32 v10",
	"  v13 = mul.i64 v5, 1000",
	"  v14 = mul.i64 v7, 1000000",
	"  v15 = mul.i64 v8, 1000000000",
	"  v16 = mul.i64 v12, 1000000000000",
	"  v17 = add.i64 v2, v13",
	"  v18 = add.i64 v17, v14",
	"  v19 = add.i64 v18, v15",
	"  v20 = add.i64 v19, v16",
	"  ret v20",
	"}",
	NULL
};

/* The text the code of the generated module printed, kept for the comparison. */
static char captured[1 << 18];

/* How many characters of captured are used. */
static size_t captured_length;

/* A pair of integers, passed and returned in two general registers. */
struct host_pair {
	int64_t a;
	int64_t b;
};

/* An integer and a double, in a general register and an SSE register. */
struct host_mixed {
	int64_t i;
	double d;
};

/* Two floats, in one SSE register. */
struct host_floats {
	float x;
	float y;
};

/* Two doubles, in two SSE registers. */
struct host_doubles {
	double x;
	double y;
};

/* Three integers: too big for registers, passed in memory. */
struct host_big {
	int64_t a;
	int64_t b;
	int64_t c;
};

/* Twenty integers: in memory, and larger than the inline copy. */
struct host_large {
	int64_t a[20];
};

/* An integer and a float in one eightbyte each half: class INTEGER. */
struct host_int_float {
	int32_t i;
	float f;
};

/* Two integers in one eightbyte. */
struct host_ints {
	int32_t a;
	int32_t b;
};

/* A packed structure: a field that is not at a multiple of its alignment makes it travel in memory. */
struct __attribute__((__packed__)) host_packed {
	signed char a;
	int32_t b;
	short c;
};

/* Three bytes: passed in the low bytes of a register. */
struct host_c3 {
	signed char b[3];
};

/* Five bytes. */
struct host_c5 {
	signed char b[5];
};

/* Three shorts: six bytes. */
struct host_c6 {
	short s[3];
};

/* Twelve bytes: a full register and the low half of a second. */
struct host_c12 {
	signed char b[12];
};

/*
 * A host function that every kind of host function pointer can be made from,
 * to call generated code with the exact C types of its signature.
 */
union host_function {
	void *address;
	int (*main_function)(void);
	int (*int_of_int)(int);
	int (*int_of_uchar)(unsigned char);
	int (*int_of_short)(short);
	int (*int_of_i64)(int64_t);
	int (*int_of_ptr)(char *);
	int64_t (*i64_of_i64)(int64_t);
	int64_t (*i64_of_i64_i32)(int64_t, int32_t);
	int64_t (*many)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int32_t, int32_t);
	int64_t (*mixed)(int32_t, double, int64_t, float, signed char, double, double, short, double, double, double, double, double, double, int64_t, int64_t, int64_t, int64_t);
	int64_t (*variadic)(int, ...);
	int64_t (*take)(struct host_pair, struct host_mixed, struct host_floats, struct host_doubles, struct host_big, struct host_int_float, int32_t);
	int64_t (*take_stack)(int64_t, int64_t, int64_t, int64_t, int64_t, struct host_pair, int64_t, struct host_ints);
	struct host_pair (*ret_pair)(int64_t);
	struct host_mixed (*ret_mixed)(int64_t);
	struct host_floats (*ret_floats)(int64_t);
	struct host_doubles (*ret_doubles)(int64_t);
	struct host_big (*ret_big)(int64_t);
	struct host_int_float (*ret_int_float)(int64_t);
	int64_t (*take_packed)(struct host_packed, int32_t);
	struct host_packed (*ret_packed)(int64_t);
	int64_t (*take_odd)(struct host_c3, struct host_c5, struct host_c6, struct host_c12);
	struct host_c3 (*ret_c3)(int64_t);
	struct host_c5 (*ret_c5)(int64_t);
	struct host_c6 (*ret_c6)(int64_t);
	struct host_c12 (*ret_c12)(int64_t);
	int64_t (*take_large)(struct host_large, int64_t, double, int64_t);
	struct host_large (*ret_large)(struct host_large, int64_t);
	double (*sse_reuse)(double, int, float);
	double (*double_of_void)(void);
	float (*float_of_void)(void);
	double (*sse_many)(double, double, double, double, double, double, double, double, double, double, float, int);
	double (*sse_struct)(struct host_floats, struct host_doubles, float, double);
	double (*sse_unary)(float, double);
	float (*float_ret)(double);
	int64_t (*sse_to_int)(double, float);
	long double (*ld_binary)(long double, long double);
	long double (*ld_unary)(long double);
	int (*ld_compare)(long double, long double);
	long double (*ld_chain)(long double, long double, long double);
	long double (*ld_of_i64)(int64_t);
	int64_t (*i64_of_ld)(long double);
	long double (*ld_of_double)(double);
	double (*double_of_ld)(long double);
};

/* The host variable that generated code reaches through the table of addresses. */
static int host_counter_variable = 5;

/* Writes what the generated code prints; a host function the module calls as printf. */
static int
host_printf(
	const char *format,
	...)
{
	va_list arguments;
	int count;

	va_start(arguments, format);
	count = vsnprintf(captured + captured_length, sizeof(captured) - captured_length, format, arguments);
	va_end(arguments);
	if (count > 0)
		captured_length += (size_t)count;

	return count;
}

/* Writes one character the generated code prints; a host function the module calls as putchar. */
static int
host_putchar(
	int character)
{
	if (captured_length + 1 < sizeof(captured)) {
		captured[captured_length] = (char)character;
		captured_length++;
		captured[captured_length] = '\0';
	}

	return character & 0xff;
}

/* Returns a base-10 digit weighted sum of three values, so that argument order shows. */
static int64_t
host_add3(
	int64_t a,
	int64_t b,
	int64_t c)
{
	return a * 100 + b * 10 + c;
}

/* Returns the weighted sum of ten values, the last four of which are on the stack. */
static int64_t
host_sum10(
	int64_t a,
	int64_t b,
	int64_t c,
	int64_t d,
	int64_t e,
	int64_t f,
	int64_t g,
	int64_t h,
	int64_t i,
	int64_t j)
{
	return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * j;
}

/* Takes an unsigned char and returns it as an int: right only when the caller widened it. */
static int
host_uc_value(
	unsigned char value)
{
	return value;
}

/* Takes a signed char and returns it as an int. */
static int
host_sc_value(
	signed char value)
{
	return value;
}

/* Takes an unsigned short and returns it as an int. */
static int
host_us_value(
	unsigned short value)
{
	return value;
}

/* Takes a short and returns it as an int. */
static int
host_ss_value(
	short value)
{
	return value;
}

/* Returns the low byte of an int as an unsigned char. */
static unsigned char
host_uc_ret(
	int value)
{
	return (unsigned char)value;
}

/* Returns the low half of an int as a short. */
static short
host_ss_ret(
	int value)
{
	return (short)value;
}

/* Takes a pair, an integer and a mixed pair, and returns one number. */
static int64_t
host_take_structs(
	struct host_pair pair,
	struct host_mixed mixed,
	struct host_floats floats,
	struct host_doubles doubles,
	struct host_big big,
	struct host_int_float int_float,
	struct host_ints ints,
	int64_t last)
{
	return pair.a + 2 * pair.b + 3 * mixed.i + 4 * (int64_t)mixed.d + 5 * (int64_t)(floats.x + floats.y) + 6 * (int64_t)(doubles.y - doubles.x) + 7 * (big.a + big.b + big.c) + 8 * int_float.i + 9 * (int64_t)int_float.f + 10 * ints.a + 11 * ints.b + 12 * last;
}

/* Makes a pair. */
static struct host_pair
host_make_pair(
	int64_t value)
{
	struct host_pair result;

	result.a = value;
	result.b = value + 1;
	return result;
}

/* Makes a mixed pair. */
static struct host_mixed
host_make_mixed(
	int64_t value)
{
	struct host_mixed result;

	result.i = value;
	result.d = (double)(value * value);
	return result;
}

/* Makes a big structure. */
static struct host_big
host_make_big(
	int64_t value)
{
	struct host_big result;

	result.a = value;
	result.b = value * 2;
	result.c = value * 3;
	return result;
}

/* Makes two floats. */
static struct host_floats
host_make_floats(
	int64_t value)
{
	struct host_floats result;

	result.x = (float)value;
	result.y = (float)(value + value);
	return result;
}

/* Makes two doubles. */
static struct host_doubles
host_make_doubles(
	int64_t value)
{
	struct host_doubles result;

	result.x = (double)value;
	result.y = -(double)value;
	return result;
}

/* Makes an integer and a float in one eightbyte. */
static struct host_int_float
host_make_int_float(
	int64_t value)
{
	struct host_int_float result;

	result.i = (int32_t)value;
	result.f = (float)value;
	return result;
}

/* Takes four structures of odd sizes and returns a number that depends on every byte, weighted by position. */
static int64_t
host_take_odd(
	struct host_c3 a,
	struct host_c5 b,
	struct host_c6 c,
	struct host_c12 d)
{
	int64_t sum;
	unsigned index;

	sum = 0;
	for (index = 0;
	     index < 3;
	     index++)
		sum += (int64_t)(unsigned char)a.b[index] * (int64_t)(index + 1);

	for (index = 0;
	     index < 5;
	     index++)
		sum += (int64_t)(unsigned char)b.b[index] * (int64_t)(index + 4);

	for (index = 0;
	     index < 3;
	     index++)
		sum += (int64_t)c.s[index] * (int64_t)(index + 9);

	for (index = 0;
	     index < 12;
	     index++)
		sum += (int64_t)(unsigned char)d.b[index] * (int64_t)(index + 12);

	return sum;
}

/* Takes a packed structure and an integer. */
static int64_t
host_take_packed(
	struct host_packed packed,
	int32_t value)
{
	return packed.a + 2 * (int64_t)packed.b + 3 * (int64_t)packed.c + 4 * (int64_t)value;
}

/* Makes a packed structure from a base value. */
static struct host_packed
host_make_packed(
	int64_t value)
{
	struct host_packed result;

	result.a = (signed char)value;
	result.b = (int32_t)(value * 10);
	result.c = (short)(value * 100);
	return result;
}

/* Makes three bytes from a base value. */
static struct host_c3
host_make_c3(
	int64_t value)
{
	struct host_c3 result;
	unsigned index;

	for (index = 0;
	     index < 3;
	     index++)
		result.b[index] = (signed char)(value + (int64_t)index);

	return result;
}

/* Makes five bytes. */
static struct host_c5
host_make_c5(
	int64_t value)
{
	struct host_c5 result;
	unsigned index;

	for (index = 0;
	     index < 5;
	     index++)
		result.b[index] = (signed char)(value + 2 * (int64_t)index);

	return result;
}

/* Makes three shorts. */
static struct host_c6
host_make_c6(
	int64_t value)
{
	struct host_c6 result;
	unsigned index;

	for (index = 0;
	     index < 3;
	     index++)
		result.s[index] = (short)(value * (int64_t)(index + 1));

	return result;
}

/* Makes twelve bytes. */
static struct host_c12
host_make_c12(
	int64_t value)
{
	struct host_c12 result;
	unsigned index;

	for (index = 0;
	     index < 12;
	     index++)
		result.b[index] = (signed char)(value + 3 * (int64_t)index);

	return result;
}

/* Returns the address of a host function as an ordinary pointer. */
static void *
function_address(
	void (*function)(void))
{
	void *address;

	/* A function pointer cannot be converted to an object pointer in strict C; the bytes can be copied. */
	memcpy(&address, &function, sizeof(address));
	return address;
}

/*
 * The host functions the loaded code may call by name, filled before the first
 * load.  The functions that print write to the captured text.
 */
static struct x64run_import imports[40];

/* How many entries of imports are filled. */
static size_t import_count;

/* Adds a host function to the import table. */
static void
add_import(
	const char *name,
	void (*function)(void))
{
	imports[import_count].name = name;
	imports[import_count].address = function_address(function);
	import_count++;
}

/* Fills the import table once. */
static void
fill_imports(void)
{
	/* Only the first call fills it. */
	if (import_count != 0)
		return;

	add_import("printf", (void (*)(void))host_printf);
	add_import("putchar", (void (*)(void))host_putchar);
	add_import("memcpy", (void (*)(void))memcpy);
	add_import("memset", (void (*)(void))memset);
	add_import("snprintf", (void (*)(void))snprintf);
	add_import("abort", (void (*)(void))abort);
	add_import("host_add3", (void (*)(void))host_add3);
	add_import("host_sum10", (void (*)(void))host_sum10);
	add_import("host_uc_value", (void (*)(void))host_uc_value);
	add_import("host_sc_value", (void (*)(void))host_sc_value);
	add_import("host_us_value", (void (*)(void))host_us_value);
	add_import("host_ss_value", (void (*)(void))host_ss_value);
	add_import("host_uc_ret", (void (*)(void))host_uc_ret);
	add_import("host_ss_ret", (void (*)(void))host_ss_ret);
	add_import("host_take_structs", (void (*)(void))host_take_structs);
	add_import("host_make_pair", (void (*)(void))host_make_pair);
	add_import("host_make_mixed", (void (*)(void))host_make_mixed);
	add_import("host_make_big", (void (*)(void))host_make_big);
	add_import("host_make_floats", (void (*)(void))host_make_floats);
	add_import("host_make_doubles", (void (*)(void))host_make_doubles);
	add_import("host_make_int_float", (void (*)(void))host_make_int_float);
	add_import("host_take_odd", (void (*)(void))host_take_odd);
	add_import("host_take_packed", (void (*)(void))host_take_packed);
	add_import("host_make_packed", (void (*)(void))host_make_packed);
	add_import("host_make_c3", (void (*)(void))host_make_c3);
	add_import("host_make_c5", (void (*)(void))host_make_c5);
	add_import("host_make_c6", (void (*)(void))host_make_c6);
	add_import("host_make_c12", (void (*)(void))host_make_c12);
	imports[import_count].name = "host_counter";
	imports[import_count].address = &host_counter_variable;
	import_count++;
}

/*
 * An IR module taken through the code generator and the assembler and loaded
 * into memory, with everything it holds.
 */
struct unit {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
	int has_module;
	int has_object;
	int loaded;
};

/* What the interpreter did with a module: how it ended, its exit value and what it printed. */
struct interp_outcome {
	enum ir_interp_status status;
	int exit_code;
	struct zc_buf output;
};

/* Joins the lines of a fixed module into text. */
static void
join_lines(
	struct zc_buf *out,
	const char *const *lines)
{
	size_t index;

	/* A line each, ended by a newline. */
	for (index = 0;
	     lines[index] != NULL;
	     index++) {
		zc_buf_puts(out, lines[index]);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Applies the widening the C types unsigned char and signed short ask for to
 * every narrow integer parameter, argument and result of a module: eight-bit
 * values are zero-extended, sixteen-bit values sign-extended.
 */
static void
apply_narrow_extensions(
	struct ir_module *module)
{
	struct ir_symbol *symbol;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_param *param;
	struct ir_call *call;
	uint32_t symbol_number;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned index;

	for (symbol_number = 0;
	     symbol_number < ir_symbol_count(module);
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		func = symbol->func;
		if (func == NULL)
			continue;

		/* The function's own parameters and result. */
		for (index = 0;
		     index < func->params.count;
		     index++) {
			param = zc_vec_at(&func->params, index);
			if (param->type == IR_I8)
				param->ext = IR_EXT_ZERO;
			else if (param->type == IR_I16)
				param->ext = IR_EXT_SIGN;
		}

		if (func->ret_type == IR_I8)
			func->ret_ext = IR_EXT_ZERO;
		else if (func->ret_type == IR_I16)
			func->ret_ext = IR_EXT_SIGN;

		/* The calls it makes. */
		for (block_number = 0;
		     block_number < ir_block_count(func);
		     block_number++) {
			block = ir_block_at(func, block_number);
			for (inst_number = 0;
			     inst_number < ir_inst_count(block);
			     inst_number++) {
				inst = (struct ir_inst *)ir_inst_at(block, inst_number);
				if (inst->op != IR_CALL)
					continue;

				call = inst->call;
				for (index = 0;
				     index < call->arg_count;
				     index++) {
					if (call->args[index].type == IR_I8)
						call->args[index].ext = IR_EXT_ZERO;
					else if (call->args[index].type == IR_I16)
						call->args[index].ext = IR_EXT_SIGN;
				}

				if (call->ret_type == IR_I8)
					call->ret_ext = IR_EXT_ZERO;
				else if (call->ret_type == IR_I16)
					call->ret_ext = IR_EXT_SIGN;
			}
		}
	}
}

/*
 * Compiles a module's text and loads it: each step is checked.  narrow says
 * whether the narrow integers carry the extensions of unsigned char and
 * signed short.  Returns 0 when the module is loaded.
 */
static int
unit_open(
	struct unit *unit,
	const char *text,
	int optimize,
	int narrow)
{
	char message[256];
	int status;

	/* Starts with nothing built, and diagnostics that go to the error output. */
	memset(unit, 0, sizeof(*unit));
	fill_imports();
	zc_diag_init(&unit->diag, "test_x64_run", stderr);
	zc_buf_init(&unit->text);
	zc_obj_init(&unit->obj, &zc_target_x86_64);
	ir_module_init(&unit->module, &zc_target_x86_64, &unit->diag);
	unit->has_module = 1;

	/* Reads and verifies the IR text. */
	status = ir_parse(text, strlen(text), "unit.ir", &unit->module);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	if (narrow)
		apply_narrow_extensions(&unit->module);

	status = ir_verify(&unit->module, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* Compiles it, assembles the text and loads the object. */
	status = cg_compile(&unit->module, optimize, &unit->text, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = as_assemble("unit.s", (const char *)unit->text.data, unit->text.length, &zc_target_x86_64, &unit->obj, &unit->diag);
	CHECK_I64(status, 0);
	CHECK_U64(unit->diag.error_count, 0);
	if (status != 0)
		return -1;

	unit->has_object = 1;
	message[0] = '\0';
	status = x64run_load(&unit->obj, imports, import_count, &unit->image, message, sizeof(message));
	if (status != 0)
		printf("  load: %s\n", message);

	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	unit->loaded = 1;
	return 0;
}

/* Returns the host address of a function or object of a loaded unit. */
static void *
unit_symbol(
	const struct unit *unit,
	const char *name)
{
	void *address;

	address = x64run_symbol(&unit->image, &unit->obj, name);
	if (address == NULL)
		printf("  no symbol %s\n", name);

	CHECK(address != NULL);
	return address;
}

/* Frees a unit and unmaps its code. */
static void
unit_close(
	struct unit *unit)
{
	if (unit->loaded)
		x64run_unload(&unit->image);

	zc_obj_free(&unit->obj);
	zc_buf_free(&unit->text);
	if (unit->has_module)
		ir_module_free(&unit->module);
}

/* Runs the main function of a module in the interpreter; the module is read, verified and run, each step checked. */
static void
interp_run_main(
	const char *text,
	struct interp_outcome *outcome)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;

	memset(outcome, 0, sizeof(*outcome));
	zc_buf_init(&outcome->output);
	zc_diag_init(&diag, "test_x64_run", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	status = ir_parse(text, strlen(text), "interp.ir", &module);
	CHECK_I64(status, 0);
	if (status == 0)
		status = ir_verify(&module, &diag);

	CHECK_I64(status, 0);
	if (status == 0) {
		ir_interp_options_init(&options);
		status = ir_interp_run(&module, &options, &result);
		CHECK_I64(status, 0);
		if (status == 0) {
			outcome->status = result.status;
			outcome->exit_code = result.exit_code;
			if (result.status != IR_INTERP_EXIT)
				printf("  interpreter: %s\n", result.message);

			zc_buf_append(&outcome->output, result.output.data, result.output.length);
			ir_interp_result_free(&result);
		} else {
			outcome->status = IR_INTERP_TRAP;
		}
	} else {
		outcome->status = IR_INTERP_TRAP;
	}

	ir_module_free(&module);
}

/*
 * Compares two texts line by line: counts one check, and on a difference
 * prints the first differing line of each, under a name.
 */
static void
expect_same_text(
	const char *name,
	const char *what,
	const char *actual,
	const char *expected)
{
	const char *left;
	const char *right;
	unsigned line;
	size_t length_left;
	size_t length_right;

	check_count++;
	if (strcmp(actual, expected) == 0)
		return;

	/* Finds the first line that differs. */
	left = actual;
	right = expected;
	line = 1;
	for (;;) {
		length_left = strcspn(left, "\n");
		length_right = strcspn(right, "\n");
		if (length_left != length_right || memcmp(left, right, length_left) != 0)
			break;

		if (left[length_left] == '\0' || right[length_right] == '\0')
			break;

		left += length_left + 1;
		right += length_right + 1;
		line++;
	}

	check_failures++;
	printf("FAIL %s: %s differs at line %u: \"%.*s\" instead of \"%.*s\"\n", name, what, line, (int)length_left, left, (int)length_right, right);
}

/*
 * Runs the main function of a module in the interpreter and, at both
 * allocation levels, as generated code, and compares what they print and
 * return.  When expected is not NULL the text must also be what it says.
 */
static void
compare_main(
	const char *name,
	const char *text,
	const char *expected)
{
	struct interp_outcome outcome;
	struct unit unit;
	union host_function entry;
	int optimize;
	int result;
	int status;

	interp_run_main(text, &outcome);
	check_count++;
	if (outcome.status != IR_INTERP_EXIT || outcome.exit_code != 0) {
		check_failures++;
		printf("FAIL %s: the interpreter ended with status %d, exit %d\n", name, (int)outcome.status, outcome.exit_code);
	}

	CHECK(outcome.output.length > 0);
	zc_buf_putc(&outcome.output, '\0');
	if (expected != NULL)
		expect_same_text(name, "the interpreter's text", (const char *)outcome.output.data, expected);

	/* The generated code, at the plain and at the optimizing allocation. */
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		status = unit_open(&unit, text, optimize, 0);
		if (status == 0) {
			entry.address = unit_symbol(&unit, "main");
			if (entry.address != NULL) {
				captured_length = 0;
				captured[0] = '\0';
				result = entry.main_function();
				CHECK_I64(result, outcome.exit_code);
				expect_same_text(name, optimize ? "the generated code (optimized)" : "the generated code", captured, (const char *)outcome.output.data);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&outcome.output);
}

/* Joins the shared prelude and a fixed module into one text. */
static void
fixed_module(
	struct zc_buf *out,
	const char *const *lines)
{
	join_lines(out, text_prelude);
	join_lines(out, lines);
}

/* The bit widths of the integer types the generated tests walk through. */
static const unsigned widths[4] = { 8, 16, 32, 64 };

/* Returns the mask of the low width bits. */
static uint64_t
width_mask(
	unsigned width)
{
	if (width == 64)
		return ~(uint64_t)0;

	return ((uint64_t)1 << width) - 1;
}

/* Returns the IR name of the integer type of width bits. */
static const char *
width_type(
	unsigned width)
{
	switch (width) {
	case 8:
		return "i8";

	case 16:
		return "i16";

	case 32:
		return "i32";

	default:
		return "i64";
	}
}

/*
 * Fills eight values that sit on the edges of an integer type of width bits:
 * zero, one, two, all ones, the largest and the smallest signed value, and
 * the two alternating patterns.
 */
static void
edge_values(
	unsigned width,
	uint64_t *values)
{
	uint64_t mask;

	mask = width_mask(width);
	values[0] = 0;
	values[1] = 1;
	values[2] = 2;
	values[3] = mask;
	values[4] = mask >> 1;
	values[5] = (mask >> 1) + 1;
	values[6] = 0x5555555555555555 & mask;
	values[7] = 0xaaaaaaaaaaaaaaaa & mask;
}

/*
 * The state of a generated main function: the text of its body and the
 * number of the next register.
 */
struct generator {
	struct zc_buf body;
	unsigned next;
};

/* Starts a generator. */
static void
generator_init(
	struct generator *generator)
{
	zc_buf_init(&generator->body);
	generator->next = 0;
}

/* Returns the number of a new register. */
static unsigned
generator_register(
	struct generator *generator)
{
	generator->next++;
	return generator->next;
}

/* Appends a call that prints an integer result held in a register of width bits (a 32-bit result is printed sign-extended by its width). */
static void
generator_show(
	struct generator *generator,
	unsigned width,
	unsigned reg)
{
	unsigned wide;

	/* A narrow value is first widened by zero extension, so that only its own bits are shown. */
	if (width == 64) {
		zc_buf_printf(&generator->body, "  call.void $show(i64 v%u)\n", reg);
		return;
	}

	wide = generator_register(generator);
	zc_buf_printf(&generator->body, "  v%u = zext.i64.%s v%u\n", wide, width_type(width), reg);
	zc_buf_printf(&generator->body, "  call.void $show(i64 v%u)\n", wide);
}

/* Appends "name(args)" as a call of the generated function and prints the result of width bits. */
static void
generator_call(
	struct generator *generator,
	const char *name,
	unsigned result_width,
	const char *arguments)
{
	unsigned reg;

	reg = generator_register(generator);
	zc_buf_printf(&generator->body, "  v%u = call.%s $%s(%s)\n", reg, width_type(result_width), name, arguments);
	generator_show(generator, result_width, reg);
}

/* Finishes a module: its main function around the generated body. */
static void
generator_finish(
	struct generator *generator,
	struct zc_buf *module)
{
	zc_buf_puts(module, "func $main global () -> i32 {\nb0:\n");
	zc_buf_append(module, generator->body.data, generator->body.length);
	zc_buf_puts(module, "  ret 0\n}\n");
	zc_buf_free(&generator->body);
}

/* Formats the arguments "T a, T b" of a call into text. */
static void
format_arguments(
	char *out,
	size_t size,
	unsigned width,
	uint64_t a,
	int has_b,
	uint64_t b)
{
	if (has_b)
		snprintf(out, size, "%s 0x%lx, %s 0x%lx", width_type(width), (unsigned long)a, width_type(width), (unsigned long)b);
	else
		snprintf(out, size, "%s 0x%lx", width_type(width), (unsigned long)a);
}

/* The binary integer operations the generated tests walk through. */
struct binary_operation {
	const char *name;
	int is_division;
	int is_signed_division;
	int is_shift;
};

/* The operations that wrap or select bits. */
static const struct binary_operation plain_operations[] = {
	{ "add", 0, 0, 0 }, { "sub", 0, 0, 0 }, { "mul", 0, 0, 0 },
	{ "and", 0, 0, 0 }, { "or", 0, 0, 0 }, { "xor", 0, 0, 0 }
};

/* The divisions and remainders. */
static const struct binary_operation division_operations[] = {
	{ "sdiv", 1, 1, 0 }, { "udiv", 1, 0, 0 }, { "srem", 1, 1, 0 }, { "urem", 1, 0, 0 }
};

/* The shifts. */
static const struct binary_operation shift_operations[] = {
	{ "shl", 0, 0, 1 }, { "lshr", 0, 0, 1 }, { "ashr", 0, 0, 1 }
};

/*
 * Writes the functions of one operation at one width: the two-register form,
 * the forms with an immediate on the right (two of them) and on the left (two
 * of them).  Divisions have no left form, for a zero divisor would be
 * undefined.
 */
static void
generate_operation_functions(
	struct zc_buf *module,
	const struct binary_operation *operation,
	unsigned width,
	const uint64_t *immediates)
{
	const char *type;
	unsigned form;

	type = width_type(width);
	zc_buf_printf(module, "func $f_%s local (%s v1, %s v2) -> %s {\nb0:\n  v3 = %s.%s v1, v2\n  ret v3\n}\n", operation->name, type, type, type, operation->name, type);
	for (form = 0;
	     form < 2;
	     form++) {
		zc_buf_printf(module, "func $r%u_%s local (%s v1) -> %s {\nb0:\n  v2 = %s.%s v1, 0x%lx\n  ret v2\n}\n", form, operation->name, type, type, operation->name, type, (unsigned long)immediates[form]);
		if (operation->is_division)
			continue;

		zc_buf_printf(module, "func $l%u_%s local (%s v1) -> %s {\nb0:\n  v2 = %s.%s 0x%lx, v1\n  ret v2\n}\n", form, operation->name, type, type, operation->name, type, (unsigned long)immediates[form]);
	}
}

/*
 * Writes the calls of one operation at one width.  A division skips the zero
 * divisor and the overflow of the smallest value by minus one; a shift takes
 * its counts below the width.
 */
static void
generate_operation_calls(
	struct generator *generator,
	const struct binary_operation *operation,
	unsigned width,
	const uint64_t *values,
	const uint64_t *immediates)
{
	uint64_t counts[4];
	uint64_t mask;
	uint64_t smallest;
	char arguments[96];
	char name[32];
	unsigned first;
	unsigned second;
	unsigned form;

	mask = width_mask(width);
	smallest = (mask >> 1) + 1;
	counts[0] = 0;
	counts[1] = 1;
	counts[2] = width / 2;
	counts[3] = width - 1;

	/* The register form. */
	snprintf(name, sizeof(name), "f_%s", operation->name);
	for (first = 0;
	     first < 8;
	     first++) {
		for (second = 0;
		     second < (operation->is_shift ? 4U : 8U);
		     second++) {
			uint64_t a;
			uint64_t b;

			a = values[first];
			b = operation->is_shift ? counts[second] : values[second];
			if (operation->is_division) {
				if (b == 0)
					continue;

				if (operation->is_signed_division && a == smallest && b == mask)
					continue;
			}

			format_arguments(arguments, sizeof(arguments), width, a, 1, b);
			generator_call(generator, name, width, arguments);
		}
	}

	/* The forms with an immediate: the value is the register, or (for the left form) the count or operand. */
	for (form = 0;
	     form < 2;
	     form++) {
		snprintf(name, sizeof(name), "r%u_%s", form, operation->name);
		for (first = 0;
		     first < 8;
		     first++) {
			/* A signed division of the smallest value by minus one is undefined. */
			if (operation->is_signed_division && values[first] == smallest && immediates[form] == mask)
				continue;

			format_arguments(arguments, sizeof(arguments), width, values[first], 0, 0);
			generator_call(generator, name, width, arguments);
		}

		if (operation->is_division)
			continue;

		snprintf(name, sizeof(name), "l%u_%s", form, operation->name);
		for (first = 0;
		     first < (operation->is_shift ? 4U : 8U);
		     first++) {
			format_arguments(arguments, sizeof(arguments), width, operation->is_shift ? counts[first] : values[first], 0, 0);
			generator_call(generator, name, width, arguments);
		}
	}
}

/*
 * Makes a module of a group of operations at one width, with the prelude: the
 * functions of each operation and the main function that calls them with the
 * edge values.
 */
static void
generate_operation_module(
	struct zc_buf *module,
	const struct binary_operation *operations,
	unsigned count,
	unsigned width,
	int with_unary)
{
	struct generator generator;
	uint64_t values[8];
	uint64_t immediates[2];
	uint64_t mask;
	char arguments[96];
	unsigned index;

	mask = width_mask(width);
	edge_values(width, values);
	generator_init(&generator);
	join_lines(module, text_prelude);

	for (index = 0;
	     index < count;
	     index++) {
		/* The two immediates: small, and wide (for sixty-four bits one that needs a full-width move); shifts and divisions take counts and divisors. */
		if (operations[index].is_shift) {
			immediates[0] = 1;
			immediates[1] = width - 1;
		} else if (operations[index].is_division) {
			immediates[0] = 7;
			immediates[1] = (uint64_t)(-3) & mask;
		} else {
			immediates[0] = (uint64_t)(-3) & mask;
			immediates[1] = 0x123456789abcdef0 & mask;
		}

		generate_operation_functions(module, &operations[index], width, immediates);
		generate_operation_calls(&generator, &operations[index], width, values, immediates);
	}

	/* The unary operations. */
	if (with_unary) {
		zc_buf_printf(module, "func $u_neg local (%s v1) -> %s {\nb0:\n  v2 = neg.%s v1\n  ret v2\n}\n", width_type(width), width_type(width), width_type(width));
		zc_buf_printf(module, "func $u_not local (%s v1) -> %s {\nb0:\n  v2 = not.%s v1\n  ret v2\n}\n", width_type(width), width_type(width), width_type(width));
		for (index = 0;
		     index < 8;
		     index++) {
			format_arguments(arguments, sizeof(arguments), width, values[index], 0, 0);
			generator_call(&generator, "u_neg", width, arguments);
			generator_call(&generator, "u_not", width, arguments);
		}
	}

	generator_finish(&generator, module);
}

/* The comparison conditions of the integer comparison, by name. */
static const char *const compare_conditions[10] = {
	"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge"
};

/* Makes a module that compares the edge values of one width under every condition, as a value and as a branch, with and without an immediate. */
static void
generate_compare_module(
	struct zc_buf *module,
	unsigned width)
{
	struct generator generator;
	uint64_t values[8];
	char arguments[96];
	char name[32];
	const char *type;
	unsigned condition;
	unsigned first;
	unsigned second;
	unsigned reg;

	type = width_type(width);
	edge_values(width, values);
	generator_init(&generator);
	join_lines(module, text_prelude);
	for (condition = 0;
	     condition < 10;
	     condition++) {
		zc_buf_printf(module, "func $c_%s local (%s v1, %s v2) -> i32 {\nb0:\n  v3 = icmp.%s.%s v1, v2\n  ret v3\n}\n", compare_conditions[condition], type, type, compare_conditions[condition], type);
		zc_buf_printf(module, "func $b_%s local (%s v1, %s v2) -> i32 {\nb0:\n  v3 = icmp.%s.%s v1, v2\n  cbr v3, b1, b2\nb1:\n  ret 111\nb2:\n  ret 222\n}\n", compare_conditions[condition], type, type, compare_conditions[condition], type);
		zc_buf_printf(module, "func $i_%s local (%s v1) -> i32 {\nb0:\n  v2 = icmp.%s.%s v1, 0x%lx\n  ret v2\n}\n", compare_conditions[condition], type, compare_conditions[condition], type, (unsigned long)(values[5] ^ 1));
		zc_buf_printf(module, "func $j_%s local (%s v1) -> i32 {\nb0:\n  v2 = icmp.%s.%s 0x%lx, v1\n  cbr v2, b1, b2\nb1:\n  ret 333\nb2:\n  ret 444\n}\n", compare_conditions[condition], type, compare_conditions[condition], type, (unsigned long)(values[3] - 1));
		for (first = 0;
		     first < 8;
		     first++) {
			for (second = 0;
			     second < 8;
			     second++) {
				format_arguments(arguments, sizeof(arguments), width, values[first], 1, values[second]);
				snprintf(name, sizeof(name), "c_%s", compare_conditions[condition]);
				reg = generator_register(&generator);
				zc_buf_printf(&generator.body, "  v%u = call.i32 $%s(%s)\n  call.void $show32(i32 v%u)\n", reg, name, arguments, reg);
				snprintf(name, sizeof(name), "b_%s", compare_conditions[condition]);
				reg = generator_register(&generator);
				zc_buf_printf(&generator.body, "  v%u = call.i32 $%s(%s)\n  call.void $show32(i32 v%u)\n", reg, name, arguments, reg);
			}

			format_arguments(arguments, sizeof(arguments), width, values[first], 0, 0);
			snprintf(name, sizeof(name), "i_%s", compare_conditions[condition]);
			reg = generator_register(&generator);
			zc_buf_printf(&generator.body, "  v%u = call.i32 $%s(%s)\n  call.void $show32(i32 v%u)\n", reg, name, arguments, reg);
			snprintf(name, sizeof(name), "j_%s", compare_conditions[condition]);
			reg = generator_register(&generator);
			zc_buf_printf(&generator.body, "  v%u = call.i32 $%s(%s)\n  call.void $show32(i32 v%u)\n", reg, name, arguments, reg);
		}
	}

	generator_finish(&generator, module);
}

/*
 * One case worked out by hand: an operation on one or two values of width
 * bits and the value it must give.  The conversions give a result of
 * result_width bits; a comparison gives a 32-bit zero or one.
 */
struct hand_case {
	const char *operation;		/* "add", "icmp.slt", "sext" ... */
	unsigned width;
	unsigned result_width;		/* 0 when the result has the operand's width */
	uint64_t a;
	uint64_t b;
	uint64_t expected;
};

/* Tells whether an operation takes one operand. */
static int
hand_is_unary(
	const char *operation)
{
	return strcmp(operation, "neg") == 0 || strcmp(operation, "not") == 0 || strcmp(operation, "sext") == 0 || strcmp(operation, "zext") == 0 || strcmp(operation, "trunc") == 0;
}

/* Tells whether an operation changes the width. */
static int
hand_is_conversion(
	const char *operation)
{
	return strcmp(operation, "sext") == 0 || strcmp(operation, "zext") == 0 || strcmp(operation, "trunc") == 0;
}

/*
 * Runs a table of hand cases: a module with a function for each case and a
 * main that prints each result.  The text both runs must print is made from
 * the expected values.
 */
static void
run_hand_cases(
	const char *name,
	const struct hand_case *cases,
	unsigned count)
{
	struct zc_buf module;
	struct zc_buf expected;
	struct generator generator;
	const struct hand_case *item;
	char arguments[96];
	char function[24];
	unsigned result_width;
	unsigned index;
	int unary;

	zc_buf_init(&module);
	zc_buf_init(&expected);
	generator_init(&generator);
	join_lines(&module, text_prelude);
	for (index = 0;
	     index < count;
	     index++) {
		item = &cases[index];
		unary = hand_is_unary(item->operation);
		result_width = item->result_width;
		if (result_width == 0)
			result_width = item->width;

		/* The function does the one operation with the two arguments in registers. */
		if (hand_is_conversion(item->operation)) {
			zc_buf_printf(&module, "func $h%u local (%s v1) -> %s {\nb0:\n  v2 = %s.%s.%s v1\n  ret v2\n}\n", index, width_type(item->width), width_type(result_width), item->operation, width_type(result_width), width_type(item->width));
		} else if (strncmp(item->operation, "icmp", 4) == 0) {
			zc_buf_printf(&module, "func $h%u local (%s v1, %s v2) -> i32 {\nb0:\n  v3 = %s.%s v1, v2\n  ret v3\n}\n", index, width_type(item->width), width_type(item->width), item->operation, width_type(item->width));
		} else if (unary) {
			zc_buf_printf(&module, "func $h%u local (%s v1) -> %s {\nb0:\n  v2 = %s.%s v1\n  ret v2\n}\n", index, width_type(item->width), width_type(item->width), item->operation, width_type(item->width));
		} else {
			zc_buf_printf(&module, "func $h%u local (%s v1, %s v2) -> %s {\nb0:\n  v3 = %s.%s v1, v2\n  ret v3\n}\n", index, width_type(item->width), width_type(item->width), width_type(item->width), item->operation, width_type(item->width));
		}

		/* The call and the line it must print. */
		format_arguments(arguments, sizeof(arguments), item->width, item->a, !unary, item->b);
		snprintf(function, sizeof(function), "h%u", index);
		generator_call(&generator, function, result_width, arguments);
		zc_buf_printf(&expected, "%lx\n", (unsigned long)(item->expected & width_mask(result_width)));
	}

	generator_finish(&generator, &module);
	zc_buf_putc(&module, '\0');
	zc_buf_putc(&expected, '\0');
	compare_main(name, (const char *)module.data, (const char *)expected.data);
	zc_buf_free(&module);
	zc_buf_free(&expected);
}

/* Hand cases of the plain integer operations; every expected value is worked out from the rules of two's complement arithmetic. */
static const struct hand_case integer_cases[] = {
	/* 0x7fffffff + 1 wraps to the smallest 32-bit value. */
	{ "add", 32, 0, 0x7fffffff, 1, 0x80000000 },
	{ "add", 8, 0, 0xff, 1, 0 },
	{ "add", 16, 0, 0x7fff, 0x7fff, 0xfffe },
	{ "add", 64, 0, 0xffffffffffffffff, 2, 1 },
	/* 0 - 1 is all ones. */
	{ "sub", 8, 0, 0, 1, 0xff },
	{ "sub", 32, 0, 0x80000000, 1, 0x7fffffff },
	{ "sub", 64, 0, 0, 1, 0xffffffffffffffff },
	{ "sub", 16, 0, 5, 7, 0xfffe },
	/* 0x100 * 0x100 is 0x10000: zero in 16 bits, and 0x10000 in 32. */
	{ "mul", 16, 0, 0x100, 0x100, 0 },
	{ "mul", 32, 0, 0x100, 0x100, 0x10000 },
	{ "mul", 64, 0, 0x100000000, 0x100000000, 0 },
	{ "mul", 8, 0, 0xfd, 3, 0xf7 },
	{ "mul", 32, 0, 0xffffffff, 0xffffffff, 1 },
	{ "and", 32, 0, 0xff00ff00, 0x0ff00ff0, 0x0f000f00 },
	{ "or", 32, 0, 0xf0, 0x0f, 0xff },
	{ "xor", 16, 0, 0xaaaa, 0xffff, 0x5555 },
	{ "xor", 64, 0, 0xffffffffffffffff, 0xffffffffffffffff, 0 },
	{ "neg", 32, 0, 1, 0, 0xffffffff },
	{ "neg", 8, 0, 0x80, 0, 0x80 },
	{ "neg", 64, 0, 0x8000000000000000, 0, 0x8000000000000000 },
	{ "neg", 16, 0, 0, 0, 0 },
	{ "not", 64, 0, 0, 0, 0xffffffffffffffff },
	{ "not", 8, 0, 0x0f, 0, 0xf0 },
	{ "not", 32, 0, 0xffffffff, 0, 0 }
};

/* Hand cases of division and remainder: the quotient is cut toward zero and the remainder takes the dividend's sign. */
static const struct hand_case division_cases[] = {
	{ "sdiv", 32, 0, 0xfffffff9, 2, 0xfffffffd },
	{ "sdiv", 32, 0, 7, 0xfffffffe, 0xfffffffd },
	{ "sdiv", 32, 0, 0xfffffff9, 0xfffffffe, 3 },
	{ "srem", 32, 0, 0xfffffff9, 2, 0xffffffff },
	{ "srem", 32, 0, 7, 0xfffffffe, 1 },
	{ "srem", 32, 0, 0xfffffff9, 0xfffffffe, 0xffffffff },
	{ "udiv", 32, 0, 0xfffffff9, 2, 0x7ffffffc },
	{ "urem", 32, 0, 0xfffffff9, 2, 1 },
	{ "sdiv", 8, 0, 0x80, 3, 0xd6 },
	{ "srem", 8, 0, 0x80, 3, 0xfe },
	{ "udiv", 8, 0, 0x80, 3, 0x2a },
	{ "urem", 8, 0, 0xff, 0x10, 0x0f },
	{ "sdiv", 16, 0, 0x8000, 2, 0xc000 },
	{ "srem", 16, 0, 0x7fff, 0x100, 0xff },
	{ "udiv", 16, 0, 0xffff, 0x100, 0xff },
	{ "sdiv", 64, 0, 0x8000000000000000, 2, 0xc000000000000000 },
	{ "sdiv", 64, 0, 0xfffffffffffffff9, 2, 0xfffffffffffffffd },
	{ "srem", 64, 0, 0xfffffffffffffff9, 2, 0xffffffffffffffff },
	{ "udiv", 64, 0, 0xffffffffffffffff, 10, 0x1999999999999999 },
	{ "urem", 64, 0, 0xffffffffffffffff, 10, 5 },
	{ "udiv", 64, 0, 0x8000000000000000, 0x8000000000000000, 1 },
	{ "urem", 64, 0, 0x8000000000000001, 0x8000000000000000, 1 },
	{ "sdiv", 64, 0, 100, 0xffffffffffffffff, 0xffffffffffffff9c }
};

/* Hand cases of shifts: a left shift drops the top bits, a logical right shift brings in zeros and an arithmetic one the sign. */
static const struct hand_case shift_cases[] = {
	{ "shl", 32, 0, 1, 31, 0x80000000 },
	{ "shl", 32, 0, 0xffffffff, 4, 0xfffffff0 },
	{ "lshr", 32, 0, 0x80000000, 31, 1 },
	{ "ashr", 32, 0, 0x80000000, 31, 0xffffffff },
	{ "ashr", 32, 0, 0x7fffffff, 31, 0 },
	{ "shl", 8, 0, 0x81, 1, 0x02 },
	{ "lshr", 8, 0, 0x81, 7, 1 },
	{ "ashr", 8, 0, 0x80, 7, 0xff },
	{ "ashr", 8, 0, 0xf0, 4, 0xff },
	{ "shl", 16, 0, 0x00ff, 8, 0xff00 },
	{ "lshr", 16, 0, 0xff00, 8, 0x00ff },
	{ "ashr", 16, 0, 0x8000, 15, 0xffff },
	{ "shl", 64, 0, 1, 63, 0x8000000000000000 },
	{ "lshr", 64, 0, 0x8000000000000000, 63, 1 },
	{ "ashr", 64, 0, 0x8000000000000000, 63, 0xffffffffffffffff },
	{ "ashr", 64, 0, 0x4000000000000000, 62, 1 },
	{ "shl", 64, 0, 0xffffffffffffffff, 32, 0xffffffff00000000 },
	{ "shl", 32, 0, 5, 0, 5 },
	{ "lshr", 64, 0, 0xffffffffffffffff, 0, 0xffffffffffffffff },
	{ "ashr", 16, 0, 0x8000, 1, 0xc000 }
};

/* Hand cases of comparisons: the result is a 32-bit one or zero. */
static const struct hand_case compare_cases[] = {
	{ "icmp.slt", 32, 32, 0xffffffff, 0, 1 },
	{ "icmp.ult", 32, 32, 0xffffffff, 0, 0 },
	{ "icmp.ugt", 32, 32, 0xffffffff, 0, 1 },
	{ "icmp.sgt", 32, 32, 0xffffffff, 0, 0 },
	{ "icmp.slt", 8, 32, 0x80, 0x7f, 1 },
	{ "icmp.ult", 8, 32, 0x80, 0x7f, 0 },
	{ "icmp.sle", 8, 32, 0x80, 0x80, 1 },
	{ "icmp.uge", 8, 32, 0x80, 0x80, 1 },
	{ "icmp.eq", 16, 32, 0x1234, 0x1234, 1 },
	{ "icmp.ne", 16, 32, 0x1234, 0x1234, 0 },
	{ "icmp.slt", 16, 32, 0x8000, 0x7fff, 1 },
	{ "icmp.ugt", 16, 32, 0x8000, 0x7fff, 1 },
	{ "icmp.slt", 64, 32, 0x8000000000000000, 0x7fffffffffffffff, 1 },
	{ "icmp.ult", 64, 32, 0x8000000000000000, 0x7fffffffffffffff, 0 },
	{ "icmp.sge", 64, 32, 0xffffffffffffffff, 0xffffffffffffffff, 1 },
	{ "icmp.ne", 64, 32, 0x100000000, 0, 1 },
	{ "icmp.ule", 64, 32, 1, 0xffffffffffffffff, 1 },
	{ "icmp.sgt", 16, 32, 0, 0xffff, 1 },
	{ "icmp.ule", 32, 32, 0x80000000, 0x7fffffff, 0 }
};

/* Hand cases of conversions between integer widths. */
static const struct hand_case conversion_cases[] = {
	{ "sext", 8, 32, 0x80, 0, 0xffffff80 },
	{ "sext", 8, 16, 0x7f, 0, 0x007f },
	{ "sext", 8, 64, 0xff, 0, 0xffffffffffffffff },
	{ "sext", 16, 32, 0x8000, 0, 0xffff8000 },
	{ "sext", 16, 64, 0x7fff, 0, 0x7fff },
	{ "sext", 32, 64, 0x80000000, 0, 0xffffffff80000000 },
	{ "sext", 32, 64, 0x7fffffff, 0, 0x7fffffff },
	{ "zext", 8, 32, 0x80, 0, 0x80 },
	{ "zext", 8, 16, 0xff, 0, 0x00ff },
	{ "zext", 16, 64, 0xffff, 0, 0xffff },
	{ "zext", 32, 64, 0xffffffff, 0, 0xffffffff },
	{ "zext", 8, 64, 0xfe, 0, 0xfe },
	{ "trunc", 32, 8, 0x12345678, 0, 0x78 },
	{ "trunc", 32, 16, 0x12345678, 0, 0x5678 },
	{ "trunc", 64, 32, 0x123456789abcdef0, 0, 0x9abcdef0 },
	{ "trunc", 64, 8, 0xffffffffffffff80, 0, 0x80 },
	{ "trunc", 16, 8, 0xabcd, 0, 0xcd },
	{ "trunc", 64, 16, 0x0001000200030004, 0, 0x0004 },
	{ "sext", 16, 32, 0xffff, 0, 0xffffffff },
	{ "trunc", 32, 8, 0x100, 0, 0 }
};

/* Checks run integer ops: the plain operations at every width, worked out by hand and compared with the interpreter. */
static void
test_run_integer_ops(void)
{
	struct zc_buf module;
	char name[48];
	unsigned index;

	/* The hand cases give the text both runs must print. */
	run_hand_cases("integer hand cases", integer_cases, sizeof(integer_cases) / sizeof(integer_cases[0]));

	/* Each width: every operation with two registers and with an immediate, and the unary ones, against the interpreter. */
	for (index = 0;
	     index < 4;
	     index++) {
		zc_buf_init(&module);
		generate_operation_module(&module, plain_operations, sizeof(plain_operations) / sizeof(plain_operations[0]), widths[index], 1);
		zc_buf_putc(&module, '\0');
		snprintf(name, sizeof(name), "integer operations of %u bits", widths[index]);
		compare_main(name, (const char *)module.data, NULL);
		zc_buf_free(&module);
	}
}

/* Checks run division signs: quotients and remainders of every sign, at every width. */
static void
test_run_division_signs(void)
{
	struct zc_buf module;
	char name[48];
	unsigned index;

	run_hand_cases("division hand cases", division_cases, sizeof(division_cases) / sizeof(division_cases[0]));
	for (index = 0;
	     index < 4;
	     index++) {
		zc_buf_init(&module);
		generate_operation_module(&module, division_operations, sizeof(division_operations) / sizeof(division_operations[0]), widths[index], 0);
		zc_buf_putc(&module, '\0');
		snprintf(name, sizeof(name), "divisions of %u bits", widths[index]);
		compare_main(name, (const char *)module.data, NULL);
		zc_buf_free(&module);
	}
}

/* Checks run shifts: counts from zero to the width less one, with the count in a register and as a constant. */
static void
test_run_shifts(void)
{
	struct zc_buf module;
	char name[48];
	unsigned index;

	run_hand_cases("shift hand cases", shift_cases, sizeof(shift_cases) / sizeof(shift_cases[0]));
	for (index = 0;
	     index < 4;
	     index++) {
		zc_buf_init(&module);
		generate_operation_module(&module, shift_operations, sizeof(shift_operations) / sizeof(shift_operations[0]), widths[index], 0);
		zc_buf_putc(&module, '\0');
		snprintf(name, sizeof(name), "shifts of %u bits", widths[index]);
		compare_main(name, (const char *)module.data, NULL);
		zc_buf_free(&module);
	}
}

/* Checks run compares: every condition, as a value and as a branch. */
static void
test_run_compares(void)
{
	struct zc_buf module;
	char name[48];
	unsigned index;

	run_hand_cases("comparison hand cases", compare_cases, sizeof(compare_cases) / sizeof(compare_cases[0]));
	for (index = 0;
	     index < 4;
	     index++) {
		zc_buf_init(&module);
		generate_compare_module(&module, widths[index]);
		zc_buf_putc(&module, '\0');
		snprintf(name, sizeof(name), "comparisons of %u bits", widths[index]);
		compare_main(name, (const char *)module.data, NULL);
		zc_buf_free(&module);
	}
}

/* One value of a floating-point type: for f32 and f64 the object bits in low; for f80 the sign and exponent in high and the significand in low. */
struct fp_bits {
	uint64_t high;
	uint64_t low;
};

/* Tells whether a type name is an integer type. */
static int
type_is_integer(
	const char *type)
{
	return type[0] == 'i';
}

/* Returns the width of an integer type name. */
static unsigned
type_width(
	const char *type)
{
	return (unsigned)atoi(type + 1);
}

/*
 * Appends the argument text "type value" of one value to arguments, making
 * the register that holds it when it is a floating-point one.
 */
static void
generator_argument(
	struct generator *generator,
	const char *type,
	struct fp_bits value,
	char *arguments,
	size_t size)
{
	unsigned reg;
	size_t used;

	used = strlen(arguments);
	if (used > 0) {
		snprintf(arguments + used, size - used, ", ");
		used = strlen(arguments);
	}

	/* An integer is an immediate. */
	if (type_is_integer(type)) {
		snprintf(arguments + used, size - used, "%s 0x%lx", type, (unsigned long)value.low);
		return;
	}

	/* A floating value is made in a register first. */
	reg = generator_register(generator);
	if (strcmp(type, "f80") == 0)
		zc_buf_printf(&generator->body, "  v%u = const.f80 0x%lx:0x%lx\n", reg, (unsigned long)value.high, (unsigned long)value.low);
	else if (strcmp(type, "f64") == 0)
		zc_buf_printf(&generator->body, "  v%u = const.f64 0x%lx\n", reg, (unsigned long)value.low);
	else
		zc_buf_printf(&generator->body, "  v%u = const.f32 0x%lx\n", reg, (unsigned long)value.low);

	snprintf(arguments + used, size - used, "%s v%u", type, reg);
}

/* Appends the call that prints a result of the given type held in a register. */
static void
generator_show_typed(
	struct generator *generator,
	const char *type,
	unsigned reg)
{
	if (type_is_integer(type)) {
		generator_show(generator, type_width(type), reg);
		return;
	}

	zc_buf_printf(&generator->body, "  call.void $show_%s(%s v%u)\n", type, type, reg);
}

/* Appends a call of a generated function with the arguments and prints its result. */
static void
generator_call_typed(
	struct generator *generator,
	const char *function,
	const char *result_type,
	const char *arguments)
{
	unsigned reg;

	reg = generator_register(generator);
	zc_buf_printf(&generator->body, "  v%u = call.%s $%s(%s)\n", reg, result_type, function, arguments);
	generator_show_typed(generator, result_type, reg);
}

/* Appends to expected the text the printing of a result of the given type must make for the bits. */
static void
append_expected(
	struct zc_buf *expected,
	const char *type,
	struct fp_bits value,
	int is_nan)
{
	/* A NaN prints a marker. */
	if (is_nan) {
		zc_buf_printf(expected, "deadbeef\n");
		return;
	}

	if (type_is_integer(type))
		zc_buf_printf(expected, "%lx\n", (unsigned long)(value.low & width_mask(type_width(type))));
	else if (strcmp(type, "f80") == 0)
		zc_buf_printf(expected, "%lx\n%lx\n", (unsigned long)value.low, (unsigned long)(value.high & 0xffff));
	else
		zc_buf_printf(expected, "%lx\n", (unsigned long)value.low);
}

/* One case of floating-point behaviour worked out by hand. */
struct fp_case {
	const char *opcode;		/* "fadd.f64", "sitofp.f64.i32" ... */
	const char *a_type;
	struct fp_bits a;
	const char *b_type;		/* NULL for one operand */
	struct fp_bits b;
	const char *result_type;
	struct fp_bits expected;
	int expected_nan;
};

/*
 * Runs a table of floating-point cases: one function each, a main that calls
 * them with constants and prints the results; the text must be the expected
 * values worked out by hand.
 */
static void
run_fp_cases(
	const char *name,
	const struct fp_case *cases,
	unsigned count)
{
	struct zc_buf module;
	struct zc_buf expected;
	struct generator generator;
	const struct fp_case *item;
	char arguments[160];
	char function[24];
	unsigned index;

	zc_buf_init(&module);
	zc_buf_init(&expected);
	generator_init(&generator);
	join_lines(&module, text_prelude);
	join_lines(&module, text_float_show);
	for (index = 0;
	     index < count;
	     index++) {
		item = &cases[index];
		if (item->b_type != NULL)
			zc_buf_printf(&module, "func $h%u local (%s v1, %s v2) -> %s {\nb0:\n  v3 = %s v1, v2\n  ret v3\n}\n", index, item->a_type, item->b_type, item->result_type, item->opcode);
		else
			zc_buf_printf(&module, "func $h%u local (%s v1) -> %s {\nb0:\n  v2 = %s v1\n  ret v2\n}\n", index, item->a_type, item->result_type, item->opcode);

		arguments[0] = '\0';
		generator_argument(&generator, item->a_type, item->a, arguments, sizeof(arguments));
		if (item->b_type != NULL)
			generator_argument(&generator, item->b_type, item->b, arguments, sizeof(arguments));

		snprintf(function, sizeof(function), "h%u", index);
		generator_call_typed(&generator, function, item->result_type, arguments);
		append_expected(&expected, item->result_type, item->expected, item->expected_nan);
	}

	generator_finish(&generator, &module);
	zc_buf_putc(&module, '\0');
	zc_buf_putc(&expected, '\0');
	compare_main(name, (const char *)module.data, (const char *)expected.data);
	zc_buf_free(&module);
	zc_buf_free(&expected);
}

/*
 * The values the generated floating-point tests walk through: zero, minus
 * zero, one, minus one, a half, three, the largest finite value, the
 * smallest positive denormal, infinity and a quiet NaN.
 */
static const struct fp_bits f64_values[10] = {
	{ 0, 0x0000000000000000 }, { 0, 0x8000000000000000 }, { 0, 0x3ff0000000000000 }, { 0, 0xbff0000000000000 },
	{ 0, 0x3fe0000000000000 }, { 0, 0x4008000000000000 }, { 0, 0x7fefffffffffffff }, { 0, 0x0000000000000001 },
	{ 0, 0x7ff0000000000000 }, { 0, 0x7ff8000000000000 }
};

/* The same ten values as single-precision bits. */
static const struct fp_bits f32_values[10] = {
	{ 0, 0x00000000 }, { 0, 0x80000000 }, { 0, 0x3f800000 }, { 0, 0xbf800000 },
	{ 0, 0x3f000000 }, { 0, 0x40400000 }, { 0, 0x7f7fffff }, { 0, 0x00000001 },
	{ 0, 0x7f800000 }, { 0, 0x7fc00000 }
};

/* The same ten values as extended-precision bits (sign and exponent, then the significand). */
static const struct fp_bits f80_values[10] = {
	{ 0x0000, 0x0000000000000000 }, { 0x8000, 0x0000000000000000 }, { 0x3fff, 0x8000000000000000 }, { 0xbfff, 0x8000000000000000 },
	{ 0x3ffe, 0x8000000000000000 }, { 0x4000, 0xc000000000000000 }, { 0x7ffe, 0xffffffffffffffff }, { 0x0000, 0x0000000000000001 },
	{ 0x7fff, 0x8000000000000000 }, { 0x7fff, 0xc000000000000000 }
};

/* The floating-point types of the generated tests, and their values. */
struct fp_type {
	const char *name;
	const struct fp_bits *values;
};

static const struct fp_type fp_types[3] = {
	{ "f64", f64_values }, { "f32", f32_values }, { "f80", f80_values }
};

/* The arithmetic operations of a floating-point type. */
static const char *const fp_arithmetic[4] = { "fadd", "fsub", "fmul", "fdiv" };

/* The comparison conditions of a floating-point type. */
static const char *const fp_conditions[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };

/*
 * Makes a module that does the arithmetic and the comparisons of one
 * floating-point type on its ten values: each operation on every pair, the
 * negation of each value, and each comparison as a value and as a branch.
 */
static void
generate_float_module(
	struct zc_buf *module,
	const struct fp_type *type)
{
	struct generator generator;
	char arguments[160];
	char function[32];
	unsigned operation;
	unsigned first;
	unsigned second;
	unsigned reg;

	generator_init(&generator);
	join_lines(module, text_prelude);
	join_lines(module, text_float_show);
	for (operation = 0;
	     operation < 4;
	     operation++)
		zc_buf_printf(module, "func $a_%s local (%s v1, %s v2) -> %s {\nb0:\n  v3 = %s.%s v1, v2\n  ret v3\n}\n", fp_arithmetic[operation], type->name, type->name, type->name, fp_arithmetic[operation], type->name);

	zc_buf_printf(module, "func $a_neg local (%s v1) -> %s {\nb0:\n  v2 = fneg.%s v1\n  ret v2\n}\n", type->name, type->name, type->name);
	for (operation = 0;
	     operation < 6;
	     operation++) {
		zc_buf_printf(module, "func $q_%s local (%s v1, %s v2) -> i32 {\nb0:\n  v3 = fcmp.%s.%s v1, v2\n  ret v3\n}\n", fp_conditions[operation], type->name, type->name, fp_conditions[operation], type->name);
		zc_buf_printf(module, "func $w_%s local (%s v1, %s v2) -> i32 {\nb0:\n  v3 = fcmp.%s.%s v1, v2\n  cbr v3, b1, b2\nb1:\n  ret 111\nb2:\n  ret 222\n}\n", fp_conditions[operation], type->name, type->name, fp_conditions[operation], type->name);
	}

	for (first = 0;
	     first < 10;
	     first++) {
		arguments[0] = '\0';
		generator_argument(&generator, type->name, type->values[first], arguments, sizeof(arguments));
		generator_call_typed(&generator, "a_neg", type->name, arguments);
		for (second = 0;
		     second < 10;
		     second++) {
			for (operation = 0;
			     operation < 4;
			     operation++) {
				arguments[0] = '\0';
				generator_argument(&generator, type->name, type->values[first], arguments, sizeof(arguments));
				generator_argument(&generator, type->name, type->values[second], arguments, sizeof(arguments));
				snprintf(function, sizeof(function), "a_%s", fp_arithmetic[operation]);
				generator_call_typed(&generator, function, type->name, arguments);
			}

			for (operation = 0;
			     operation < 6;
			     operation++) {
				arguments[0] = '\0';
				generator_argument(&generator, type->name, type->values[first], arguments, sizeof(arguments));
				generator_argument(&generator, type->name, type->values[second], arguments, sizeof(arguments));
				snprintf(function, sizeof(function), "q_%s", fp_conditions[operation]);
				reg = generator_register(&generator);
				zc_buf_printf(&generator.body, "  v%u = call.i32 $%s(%s)\n  call.void $show32(i32 v%u)\n", reg, function, arguments, reg);
				snprintf(function, sizeof(function), "w_%s", fp_conditions[operation]);
				reg = generator_register(&generator);
				zc_buf_printf(&generator.body, "  v%u = call.i32 $%s(%s)\n  call.void $show32(i32 v%u)\n", reg, function, arguments, reg);
			}
		}
	}

	generator_finish(&generator, module);
}

/* One family of conversions: the operation, the result and operand types and the values the operand takes. */
struct conversion_family {
	const char *operation;
	const char *to;
	const char *from;
	const struct fp_bits *samples;
	unsigned count;
};

/* Integer operands that sit on the edges of a 32-bit integer, and where a float of 24 bits rounds. */
static const struct fp_bits samples_i32[] = {
	{ 0, 0 }, { 0, 1 }, { 0, 0xffffffff }, { 0, 0x7fffffff }, { 0, 0x80000000 }, { 0, 0x01000001 }, { 0, 0x7fffff80 }, { 0, 0x00ffffff }
};

/* Integer operands that sit on the edges of a 64-bit integer, and where a double of 53 bits rounds. */
static const struct fp_bits samples_i64[] = {
	{ 0, 0 }, { 0, 1 }, { 0, 0xffffffffffffffff }, { 0, 0x7fffffffffffffff }, { 0, 0x8000000000000000 }, { 0, 0x0020000000000001 }, { 0, 0x8000000000000401 }, { 0, 0x0000000100000001 }, { 0, 0x4000000000000001 }
};

/* Double operands that a signed 32-bit integer can take: zero, halves, ones and the limits. */
static const struct fp_bits samples_f64_i32[] = {
	{ 0, 0 }, { 0, 0x3fe0000000000000 }, { 0, 0xbfe0000000000000 }, { 0, 0x3ff0000000000000 }, { 0, 0xbff8000000000000 }, { 0, 0x41dfffffffc00000 }, { 0, 0xc1e0000000000000 }
};

/* Double operands that a signed 64-bit integer can take. */
static const struct fp_bits samples_f64_i64[] = {
	{ 0, 0 }, { 0, 0x3fe0000000000000 }, { 0, 0xbff8000000000000 }, { 0, 0x41dfffffffc00000 }, { 0, 0x43dfffffffffffff }, { 0, 0xc3e0000000000000 }, { 0, 0x4340000000000001 }
};

/* Double operands that an unsigned 32-bit integer can take. */
static const struct fp_bits samples_f64_u32[] = {
	{ 0, 0 }, { 0, 0x3fe0000000000000 }, { 0, 0x3ff0000000000000 }, { 0, 0x41efffffffe00000 }, { 0, 0x41dfffffffc00000 }
};

/* Double operands that an unsigned 64-bit integer can take. */
static const struct fp_bits samples_f64_u64[] = {
	{ 0, 0 }, { 0, 0x3fe0000000000000 }, { 0, 0x3ff0000000000000 }, { 0, 0x41efffffffe00000 }, { 0, 0x43e0000000000000 }, { 0, 0x43efffffffffffff }, { 0, 0x43dfffffffffffff }
};

/* Single operands for the signed 32-bit integer. */
static const struct fp_bits samples_f32_i32[] = {
	{ 0, 0 }, { 0, 0x3f000000 }, { 0, 0xbf000000 }, { 0, 0x3f800000 }, { 0, 0xbfc00000 }, { 0, 0x4effffff }, { 0, 0xcf000000 }
};

/* Single operands for the signed 64-bit integer. */
static const struct fp_bits samples_f32_i64[] = {
	{ 0, 0 }, { 0, 0xbfc00000 }, { 0, 0x4effffff }, { 0, 0x5effffff }, { 0, 0xdf000000 }
};

/* Single operands for the unsigned 32-bit integer. */
static const struct fp_bits samples_f32_u32[] = {
	{ 0, 0 }, { 0, 0x3f000000 }, { 0, 0x3f800000 }, { 0, 0x4f7fffff }
};

/* Single operands for the unsigned 64-bit integer. */
static const struct fp_bits samples_f32_u64[] = {
	{ 0, 0 }, { 0, 0x3f800000 }, { 0, 0x4f7fffff }, { 0, 0x5f000000 }, { 0, 0x5f7fffff }
};

/* Extended operands for the signed 32-bit integer. */
static const struct fp_bits samples_f80_i32[] = {
	{ 0, 0 }, { 0x3ffe, 0x8000000000000000 }, { 0xbfff, 0xc000000000000000 }, { 0x401d, 0xffffffff80000000 }, { 0xc01e, 0x8000000000000000 }
};

/* Extended operands for the signed 64-bit integer. */
static const struct fp_bits samples_f80_i64[] = {
	{ 0, 0 }, { 0xbfff, 0xc000000000000000 }, { 0x403d, 0xffffffffffffffff }, { 0xc03e, 0x8000000000000000 }, { 0x401d, 0xffffffff80000000 }
};

/* Extended operands for the unsigned 32-bit integer. */
static const struct fp_bits samples_f80_u32[] = {
	{ 0, 0 }, { 0x3fff, 0x8000000000000000 }, { 0x401e, 0xffffffff00000000 }
};

/* Extended operands for the unsigned 64-bit integer. */
static const struct fp_bits samples_f80_u64[] = {
	{ 0, 0 }, { 0x3fff, 0x8000000000000000 }, { 0x401e, 0xffffffff00000000 }, { 0x403e, 0x8000000000000000 }, { 0x403e, 0xffffffffffffffff }
};

/* Single operands for the widening conversions: the ten values. */
static const struct fp_bits samples_f32_all[] = {
	{ 0, 0x00000000 }, { 0, 0x80000000 }, { 0, 0x3f800000 }, { 0, 0xbf800000 }, { 0, 0x00000001 }, { 0, 0x007fffff }, { 0, 0x7f7fffff }, { 0, 0x7f800000 }, { 0, 0x7fc00000 }
};

/* Double operands for narrowing: values around the edges of a single, with ties. */
static const struct fp_bits samples_f64_narrow[] = {
	{ 0, 0x0000000000000000 }, { 0, 0x8000000000000000 }, { 0, 0x3ff0000000000000 }, { 0, 0x47efffffe0000000 }, { 0, 0x47effffff0000000 }, { 0, 0x3810000000000000 },
	{ 0, 0x36a0000000000000 }, { 0, 0x3690000000000000 }, { 0, 0x7e37e43c8800759c }, { 0, 0x3ff0000010000000 }, { 0, 0x3ff0000030000000 }, { 0, 0x7ff0000000000000 }, { 0, 0x7ff8000000000000 }, { 0, 0x4340000000000001 }
};

/* Double operands for widening to extended. */
static const struct fp_bits samples_f64_all[] = {
	{ 0, 0x0000000000000000 }, { 0, 0x8000000000000000 }, { 0, 0x3ff8000000000000 }, { 0, 0x0000000000000001 }, { 0, 0x000fffffffffffff }, { 0, 0x7fefffffffffffff }, { 0, 0x7ff0000000000000 }, { 0, 0xfff0000000000000 }, { 0, 0x7ff8000000000000 }
};

/* Extended operands for narrowing to double or single: ties, overflow and underflow. */
static const struct fp_bits samples_f80_narrow[] = {
	{ 0x0000, 0 }, { 0x3fff, 0x8000000000000000 }, { 0x3fff, 0x8000000000000400 }, { 0x3fff, 0x8000000000000c00 }, { 0x3fff, 0x8000008000000000 }, { 0x7ffe, 0xffffffffffffffff }, { 0x7fff, 0x8000000000000000 }, { 0x0001, 0x8000000000000000 }, { 0x3bff, 0x8000000000000000 }, { 0x4380, 0x8000000000000000 }, { 0xbfff, 0xc000000000000000 }, { 0x7fff, 0xc000000000000000 }
};

/* All the families of conversions the test walks through. */
static const struct conversion_family conversion_families[] = {
	{ "sitofp", "f64", "i32", samples_i32, 8 }, { "sitofp", "f64", "i64", samples_i64, 9 },
	{ "sitofp", "f32", "i32", samples_i32, 8 }, { "sitofp", "f32", "i64", samples_i64, 9 },
	{ "sitofp", "f80", "i32", samples_i32, 8 }, { "sitofp", "f80", "i64", samples_i64, 9 },
	{ "uitofp", "f64", "i32", samples_i32, 8 }, { "uitofp", "f64", "i64", samples_i64, 9 },
	{ "uitofp", "f32", "i32", samples_i32, 8 }, { "uitofp", "f32", "i64", samples_i64, 9 },
	{ "uitofp", "f80", "i32", samples_i32, 8 }, { "uitofp", "f80", "i64", samples_i64, 9 },
	{ "fptosi", "i32", "f64", samples_f64_i32, 7 }, { "fptosi", "i64", "f64", samples_f64_i64, 7 },
	{ "fptoui", "i32", "f64", samples_f64_u32, 5 }, { "fptoui", "i64", "f64", samples_f64_u64, 7 },
	{ "fptosi", "i32", "f32", samples_f32_i32, 7 }, { "fptosi", "i64", "f32", samples_f32_i64, 5 },
	{ "fptoui", "i32", "f32", samples_f32_u32, 4 }, { "fptoui", "i64", "f32", samples_f32_u64, 5 },
	{ "fptosi", "i32", "f80", samples_f80_i32, 5 }, { "fptosi", "i64", "f80", samples_f80_i64, 5 },
	{ "fptoui", "i32", "f80", samples_f80_u32, 3 }, { "fptoui", "i64", "f80", samples_f80_u64, 5 },
	{ "fpext", "f64", "f32", samples_f32_all, 9 }, { "fpext", "f80", "f32", samples_f32_all, 9 },
	{ "fpext", "f80", "f64", samples_f64_all, 9 },
	{ "fptrunc", "f32", "f64", samples_f64_narrow, 14 },
	{ "fptrunc", "f64", "f80", samples_f80_narrow, 12 }, { "fptrunc", "f32", "f80", samples_f80_narrow, 12 }
};

/* Makes a module of the conversions: one function per family and a main that calls each with its operands. */
static void
generate_conversion_module(
	struct zc_buf *module)
{
	struct generator generator;
	char arguments[160];
	char function[32];
	unsigned family;
	unsigned sample;

	generator_init(&generator);
	join_lines(module, text_prelude);
	join_lines(module, text_float_show);
	for (family = 0;
	     family < sizeof(conversion_families) / sizeof(conversion_families[0]);
	     family++) {
		zc_buf_printf(module, "func $cv%u local (%s v1) -> %s {\nb0:\n  v2 = %s.%s.%s v1\n  ret v2\n}\n", family, conversion_families[family].from, conversion_families[family].to, conversion_families[family].operation, conversion_families[family].to, conversion_families[family].from);
		snprintf(function, sizeof(function), "cv%u", family);
		for (sample = 0;
		     sample < conversion_families[family].count;
		     sample++) {
			arguments[0] = '\0';
			generator_argument(&generator, conversion_families[family].from, conversion_families[family].samples[sample], arguments, sizeof(arguments));
			generator_call_typed(&generator, function, conversion_families[family].to, arguments);
		}
	}

	generator_finish(&generator, module);
}

/* Hand-worked cases of single and double arithmetic and comparison, by the rules of IEEE 754 (round to nearest even). */
static const struct fp_case sse_cases[] = {
	/* 1.0 + 2.0 = 3.0. */
	{ "fadd.f64", "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x4000000000000000 }, "f64", { 0, 0x4008000000000000 }, 0 },
	/* +0 + -0 is +0, and -0 + -0 is -0. */
	{ "fadd.f64", "f64", { 0, 0x0000000000000000 }, "f64", { 0, 0x8000000000000000 }, "f64", { 0, 0x0000000000000000 }, 0 },
	{ "fadd.f64", "f64", { 0, 0x8000000000000000 }, "f64", { 0, 0x8000000000000000 }, "f64", { 0, 0x8000000000000000 }, 0 },
	{ "fsub.f64", "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x0000000000000000 }, 0 },
	/* 3.0 * 0.5 = 1.5. */
	{ "fmul.f64", "f64", { 0, 0x4008000000000000 }, "f64", { 0, 0x3fe0000000000000 }, "f64", { 0, 0x3ff8000000000000 }, 0 },
	{ "fmul.f64", "f64", { 0, 0x8000000000000000 }, "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x8000000000000000 }, 0 },
	/* Division by zero gives an infinity of the quotient's sign; zero over zero is not a number. */
	{ "fdiv.f64", "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x0000000000000000 }, "f64", { 0, 0x7ff0000000000000 }, 0 },
	{ "fdiv.f64", "f64", { 0, 0xbff0000000000000 }, "f64", { 0, 0x0000000000000000 }, "f64", { 0, 0xfff0000000000000 }, 0 },
	{ "fdiv.f64", "f64", { 0, 0x0000000000000000 }, "f64", { 0, 0x0000000000000000 }, "f64", { 0, 0 }, 1 },
	/* 1/3 rounded to nearest. */
	{ "fdiv.f64", "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x4008000000000000 }, "f64", { 0, 0x3fd5555555555555 }, 0 },
	/* The largest value doubled overflows to infinity; two smallest denormals make the next one. */
	{ "fmul.f64", "f64", { 0, 0x7fefffffffffffff }, "f64", { 0, 0x4000000000000000 }, "f64", { 0, 0x7ff0000000000000 }, 0 },
	{ "fadd.f64", "f64", { 0, 0x0000000000000001 }, "f64", { 0, 0x0000000000000001 }, "f64", { 0, 0x0000000000000002 }, 0 },
	{ "fneg.f64", "f64", { 0, 0x0000000000000000 }, NULL, { 0, 0 }, "f64", { 0, 0x8000000000000000 }, 0 },
	{ "fneg.f64", "f64", { 0, 0x3ff0000000000000 }, NULL, { 0, 0 }, "f64", { 0, 0xbff0000000000000 }, 0 },
	{ "fadd.f32", "f32", { 0, 0x3f800000 }, "f32", { 0, 0x40000000 }, "f32", { 0, 0x40400000 }, 0 },
	{ "fdiv.f32", "f32", { 0, 0x3f800000 }, "f32", { 0, 0x40400000 }, "f32", { 0, 0x3eaaaaab }, 0 },
	{ "fmul.f32", "f32", { 0, 0x7f7fffff }, "f32", { 0, 0x40000000 }, "f32", { 0, 0x7f800000 }, 0 },
	{ "fsub.f32", "f32", { 0, 0x3f800000 }, "f32", { 0, 0x3f800000 }, "f32", { 0, 0 }, 0 },
	{ "fneg.f32", "f32", { 0, 0x00000000 }, NULL, { 0, 0 }, "f32", { 0, 0x80000000 }, 0 },
	/* Comparisons: a NaN is unordered, so only "not equal" holds; plus and minus zero are equal. */
	{ "fcmp.feq.f64", "f64", { 0, 0x7ff8000000000000 }, "f64", { 0, 0x7ff8000000000000 }, "i32", { 0, 0 }, 0 },
	{ "fcmp.fne.f64", "f64", { 0, 0x7ff8000000000000 }, "f64", { 0, 0x7ff8000000000000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.flt.f64", "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x4000000000000000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.flt.f64", "f64", { 0, 0x7ff8000000000000 }, "f64", { 0, 0x3ff0000000000000 }, "i32", { 0, 0 }, 0 },
	{ "fcmp.fge.f64", "f64", { 0, 0x3ff0000000000000 }, "f64", { 0, 0x7ff8000000000000 }, "i32", { 0, 0 }, 0 },
	{ "fcmp.feq.f64", "f64", { 0, 0x0000000000000000 }, "f64", { 0, 0x8000000000000000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.fle.f64", "f64", { 0, 0x8000000000000000 }, "f64", { 0, 0x0000000000000000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.fgt.f64", "f64", { 0, 0x7ff0000000000000 }, "f64", { 0, 0x7fefffffffffffff }, "i32", { 0, 1 }, 0 },
	{ "fcmp.fne.f32", "f32", { 0, 0x7fc00000 }, "f32", { 0, 0x3f800000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.fle.f32", "f32", { 0, 0x3f800000 }, "f32", { 0, 0x7fc00000 }, "i32", { 0, 0 }, 0 },
	{ "fcmp.fgt.f32", "f32", { 0, 0x80000000 }, "f32", { 0, 0x00000000 }, "i32", { 0, 0 }, 0 }
};

/* Hand-worked conversions between integers and floats and between float formats. */
static const struct fp_case conversion_fp_cases[] = {
	{ "sitofp.f64.i32", "i32", { 0, 0xffffffff }, NULL, { 0, 0 }, "f64", { 0, 0xbff0000000000000 }, 0 },
	{ "sitofp.f64.i64", "i64", { 0, 0x8000000000000000 }, NULL, { 0, 0 }, "f64", { 0, 0xc3e0000000000000 }, 0 },
	{ "uitofp.f64.i32", "i32", { 0, 0xffffffff }, NULL, { 0, 0 }, "f64", { 0, 0x41efffffffe00000 }, 0 },
	{ "uitofp.f64.i64", "i64", { 0, 0xffffffffffffffff }, NULL, { 0, 0 }, "f64", { 0, 0x43f0000000000000 }, 0 },
	{ "uitofp.f64.i64", "i64", { 0, 0x8000000000000000 }, NULL, { 0, 0 }, "f64", { 0, 0x43e0000000000000 }, 0 },
	/* 16777217 needs 25 bits: it rounds to even, 16777216. */
	{ "sitofp.f32.i32", "i32", { 0, 0x01000001 }, NULL, { 0, 0 }, "f32", { 0, 0x4b800000 }, 0 },
	{ "sitofp.f32.i64", "i64", { 0, 0xffffffffffffffff }, NULL, { 0, 0 }, "f32", { 0, 0xbf800000 }, 0 },
	{ "uitofp.f32.i32", "i32", { 0, 0xffffffff }, NULL, { 0, 0 }, "f32", { 0, 0x4f800000 }, 0 },
	/* Cut toward zero. */
	{ "fptosi.i32.f64", "f64", { 0, 0xbff8000000000000 }, NULL, { 0, 0 }, "i32", { 0, 0xffffffff }, 0 },
	{ "fptosi.i32.f64", "f64", { 0, 0xbfe0000000000000 }, NULL, { 0, 0 }, "i32", { 0, 0 }, 0 },
	{ "fptosi.i64.f64", "f64", { 0, 0x43dfffffffffffff }, NULL, { 0, 0 }, "i64", { 0, 0x7ffffffffffffc00 }, 0 },
	{ "fptoui.i32.f64", "f64", { 0, 0x41efffffffe00000 }, NULL, { 0, 0 }, "i32", { 0, 0xffffffff }, 0 },
	{ "fptoui.i64.f64", "f64", { 0, 0x43e0000000000000 }, NULL, { 0, 0 }, "i64", { 0, 0x8000000000000000 }, 0 },
	{ "fptoui.i64.f64", "f64", { 0, 0x43efffffffffffff }, NULL, { 0, 0 }, "i64", { 0, 0xfffffffffffff800 }, 0 },
	{ "fptosi.i32.f32", "f32", { 0, 0xcf000000 }, NULL, { 0, 0 }, "i32", { 0, 0x80000000 }, 0 },
	{ "fptoui.i64.f32", "f32", { 0, 0x5f000000 }, NULL, { 0, 0 }, "i64", { 0, 0x8000000000000000 }, 0 },
	/* The smallest single denormal, 2^-149, widens exactly. */
	{ "fpext.f64.f32", "f32", { 0, 0x00000001 }, NULL, { 0, 0 }, "f64", { 0, 0x36a0000000000000 }, 0 },
	{ "fpext.f64.f32", "f32", { 0, 0x7f800000 }, NULL, { 0, 0 }, "f64", { 0, 0x7ff0000000000000 }, 0 },
	{ "fpext.f64.f32", "f32", { 0, 0xbf800000 }, NULL, { 0, 0 }, "f64", { 0, 0xbff0000000000000 }, 0 },
	/* Narrowing: 1e300 overflows, the largest single is exact, 2^-149 is the denormal, and 2^-150 is a tie that goes to even, zero. */
	{ "fptrunc.f32.f64", "f64", { 0, 0x7e37e43c8800759c }, NULL, { 0, 0 }, "f32", { 0, 0x7f800000 }, 0 },
	{ "fptrunc.f32.f64", "f64", { 0, 0x3ff0000000000000 }, NULL, { 0, 0 }, "f32", { 0, 0x3f800000 }, 0 },
	{ "fptrunc.f32.f64", "f64", { 0, 0x47efffffe0000000 }, NULL, { 0, 0 }, "f32", { 0, 0x7f7fffff }, 0 },
	{ "fptrunc.f32.f64", "f64", { 0, 0x36a0000000000000 }, NULL, { 0, 0 }, "f32", { 0, 0x00000001 }, 0 },
	{ "fptrunc.f32.f64", "f64", { 0, 0x3690000000000000 }, NULL, { 0, 0 }, "f32", { 0, 0x00000000 }, 0 }
};

/* Hand-worked cases of extended-precision arithmetic and conversions. */
static const struct fp_case x87_cases[] = {
	/* 1.0 + 1.0 = 2.0: exponent 0x4000, significand 0x8000000000000000. */
	{ "fadd.f80", "f80", { 0x3fff, 0x8000000000000000 }, "f80", { 0x3fff, 0x8000000000000000 }, "f80", { 0x4000, 0x8000000000000000 }, 0 },
	/* 1/3 with a 64-bit significand: 0xaaaaaaaaaaaaaaab (rounded up) at exponent 0x3ffd. */
	{ "fdiv.f80", "f80", { 0x3fff, 0x8000000000000000 }, "f80", { 0x4000, 0xc000000000000000 }, "f80", { 0x3ffd, 0xaaaaaaaaaaaaaaab }, 0 },
	{ "fneg.f80", "f80", { 0x3fff, 0x8000000000000000 }, NULL, { 0, 0 }, "f80", { 0xbfff, 0x8000000000000000 }, 0 },
	{ "fmul.f80", "f80", { 0x4000, 0xc000000000000000 }, "f80", { 0x3ffe, 0x8000000000000000 }, "f80", { 0x3fff, 0xc000000000000000 }, 0 },
	{ "fsub.f80", "f80", { 0x3fff, 0x8000000000000000 }, "f80", { 0x3fff, 0x8000000000000000 }, "f80", { 0x0000, 0 }, 0 },
	{ "fpext.f80.f64", "f64", { 0, 0x3ff8000000000000 }, NULL, { 0, 0 }, "f80", { 0x3fff, 0xc000000000000000 }, 0 },
	{ "fptrunc.f64.f80", "f80", { 0x3fff, 0x8000000000000000 }, NULL, { 0, 0 }, "f64", { 0, 0x3ff0000000000000 }, 0 },
	{ "sitofp.f80.i64", "i64", { 0, 0xffffffffffffffff }, NULL, { 0, 0 }, "f80", { 0xbfff, 0x8000000000000000 }, 0 },
	{ "uitofp.f80.i64", "i64", { 0, 0xffffffffffffffff }, NULL, { 0, 0 }, "f80", { 0x403e, 0xffffffffffffffff }, 0 },
	{ "fptosi.i64.f80", "f80", { 0x403d, 0xffffffffffffffff }, NULL, { 0, 0 }, "i64", { 0, 0x7fffffffffffffff }, 0 },
	{ "fptoui.i64.f80", "f80", { 0x403e, 0xffffffffffffffff }, NULL, { 0, 0 }, "i64", { 0, 0xffffffffffffffff }, 0 },
	{ "fcmp.flt.f80", "f80", { 0x3fff, 0x8000000000000000 }, "f80", { 0x4000, 0x8000000000000000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.feq.f80", "f80", { 0x7fff, 0xc000000000000000 }, "f80", { 0x7fff, 0xc000000000000000 }, "i32", { 0, 0 }, 0 },
	{ "fcmp.fne.f80", "f80", { 0x7fff, 0xc000000000000000 }, "f80", { 0x3fff, 0x8000000000000000 }, "i32", { 0, 1 }, 0 },
	{ "fcmp.feq.f80", "f80", { 0x0000, 0 }, "f80", { 0x8000, 0 }, "i32", { 0, 1 }, 0 }
};

/* Checks that two long doubles hold the same ten bytes (the rest of the sixteen is padding). */
static void
expect_long_double(
	const char *name,
	long double actual,
	long double expected)
{
	check_count++;
	if (memcmp(&actual, &expected, 10) != 0) {
		check_failures++;
		printf("FAIL %s: long double result differs\n", name);
	}
}

/* Checks run conversions: widths of integers, integers to and from floats, and between the float formats. */
static void
test_run_conversions(void)
{
	struct zc_buf module;
	struct unit unit;
	union host_function entry;
	int optimize;

	run_hand_cases("conversion hand cases", conversion_cases, sizeof(conversion_cases) / sizeof(conversion_cases[0]));
	run_fp_cases("float conversion hand cases", conversion_fp_cases, sizeof(conversion_fp_cases) / sizeof(conversion_fp_cases[0]));
	zc_buf_init(&module);
	generate_conversion_module(&module);
	zc_buf_putc(&module, '\0');
	compare_main("conversion families", (const char *)module.data, NULL);
	zc_buf_free(&module);

	/* Integer constants converted without a register of their own: the host's casts give the values. */
	zc_buf_init(&module);
	join_lines(&module, text_float_constants);
	zc_buf_putc(&module, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)module.data, optimize, 0) == 0) {
			entry.address = unit_symbol(&unit, "imm_a");
			CHECK(entry.double_of_void() == (double)(int64_t)0x123456789abcdef0);
			entry.address = unit_symbol(&unit, "imm_b");
			CHECK(entry.double_of_void() == -5.0);
			entry.address = unit_symbol(&unit, "imm_c");
			CHECK(entry.float_of_void() == (float)(uint64_t)0x8000000000000001);
			entry.address = unit_symbol(&unit, "imm_d");
			CHECK(entry.double_of_void() == 4294967280.0);
			entry.address = unit_symbol(&unit, "imm_e");
			CHECK(entry.double_of_void() == -4294967296.0);
			entry.address = unit_symbol(&unit, "imm_f");
			CHECK(entry.double_of_void() == 2147483647.0);
			entry.address = unit_symbol(&unit, "imm_g");
			CHECK(entry.double_of_void() == 2147483648.0);
		}

		unit_close(&unit);
	}

	zc_buf_free(&module);
}

/* The values the narrow-argument test passes: the edges of eight and sixteen bits and some with more bits above. */
static const int32_t narrow_values[] = {
	0, 1, 0x7f, 0x80, 0xff, 0x100, 0x1ff, 0x7fff, 0x8000, 0xffff, 0x12345678, (int32_t)0xfffffffe, (int32_t)0x80000001, (int32_t)0xabcdef80, (int32_t)0x1234f00f
};

/* Checks run narrow args returns: unsigned char and signed short through host functions and to the host, both ways. */
static void
test_run_narrow_args_returns(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	unsigned optimize;
	unsigned index;
	int32_t value;
	int result;
	void *address;

	zc_buf_init(&text);
	join_lines(&text, text_narrow);
	zc_buf_putc(&text, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, (int)optimize, 1) != 0) {
			unit_close(&unit);
			continue;
		}

		for (index = 0;
		     index < sizeof(narrow_values) / sizeof(narrow_values[0]);
		     index++) {
			value = narrow_values[index];

			/* Generated code passes a narrow value to a host function, which relies on its widening (zero for unsigned char, sign for short). */
			address = unit_symbol(&unit, "call_uc");
			entry.address = address;
			result = entry.int_of_int(value);
			CHECK_I64(result, value & 0xff);
			entry.address = unit_symbol(&unit, "call_ss");
			result = entry.int_of_int(value);
			CHECK_I64(result, (int)(short)value);

			/* Generated code receives a narrow result from a host function and widens it. */
			entry.address = unit_symbol(&unit, "call_uc_ret");
			result = entry.int_of_int(value);
			CHECK_I64(result, value & 0xff);
			entry.address = unit_symbol(&unit, "call_ss_ret");
			result = entry.int_of_int(value);
			CHECK_I64(result, (int)(short)value);

			/* Generated code returns a narrow value: the host sees the whole eax widened as the type says. */
			entry.address = unit_symbol(&unit, "gen_uc_ret");
			result = entry.int_of_int(value);
			CHECK_I64(result, value & 0xff);
			entry.address = unit_symbol(&unit, "gen_ss_ret");
			result = entry.int_of_int(value);
			CHECK_I64(result, (int)(short)value);

			/* Generated code takes a narrow argument from the host: with a clean register, and with junk above the narrow value. */
			entry.address = unit_symbol(&unit, "gen_uc_arg");
			result = entry.int_of_uchar((unsigned char)value);
			CHECK_I64(result, value & 0xff);
			result = entry.int_of_int(value);
			CHECK_I64(result, value & 0xff);
			entry.address = unit_symbol(&unit, "gen_ss_arg");
			result = entry.int_of_short((short)value);
			CHECK_I64(result, (int)(short)value);
			result = entry.int_of_int(value);
			CHECK_I64(result, (int)(short)value);
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run memory: loads and stores of every size, copies and fills of every length, data with pointers and a function pointer, all compared with the interpreter. */
static void
test_run_memory(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	int64_t *counter;
	unsigned char *buffer;
	int optimize;
	int result;

	zc_buf_init(&text);
	fixed_module(&text, text_memory);
	zc_buf_putc(&text, '\0');
	compare_main("memory", (const char *)text.data, NULL);

	/* The data the code changed is in the loaded image: the counter began at 42 and two calls added one each, the buffer is untouched. */
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			entry.address = unit_symbol(&unit, "main");
			captured_length = 0;
			captured[0] = '\0';
			if (entry.address != NULL) {
				result = entry.main_function();
				CHECK_I64(result, 0);
			}

			counter = unit_symbol(&unit, "counter");
			buffer = unit_symbol(&unit, "buf");
			if (counter != NULL)
				CHECK_I64(*counter, 44);

			if (buffer != NULL) {
				CHECK_U64(buffer[0], 1);
				CHECK_U64(buffer[15], 16);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run calls many args: arguments in registers and on the stack, mixed integer and float, and indirect calls, against the interpreter and against the host's convention. */
static void
test_run_calls_many_args(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	int optimize;
	int64_t result;

	zc_buf_init(&text);
	fixed_module(&text, text_calls);
	zc_buf_putc(&text, '\0');
	compare_main("calls", (const char *)text.data, "198\n13a\n2a\n7e\n1a6d\n");

	/* The host calls generated functions with the arguments in the host's own convention. */
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* Ten integers in registers and on the stack, weighted by position: 1 + 4 + 9 + ... + 100, less 11 * 11, plus 12 * 12. */
			entry.address = unit_symbol(&unit, "sum12");
			if (entry.address != NULL) {
				result = entry.many(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, -11, 12);
				CHECK_I64(result, 408);
				result = entry.many(0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0);
				CHECK_I64(result, 10);
				result = entry.many(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0);
				CHECK_I64(result, 11);
				result = entry.many(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1);
				CHECK_I64(result, -12);
			}

			/* Integers, floats and narrow values interleaved, with nine doubles (one past the eight registers) and eight integers (two past the six registers). */
			entry.address = unit_symbol(&unit, "mixed");
			if (entry.address != NULL) {
				result = entry.mixed(-1, 3.0, 3, 5.0f, (signed char)200, 4.0, 5.0, -300, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 15, 16, 17, 18);
				CHECK_I64(result, 314);
			}

			/* A recursive function: the 20th number of the sequence. */
			entry.address = unit_symbol(&unit, "fib");
			if (entry.address != NULL) {
				result = entry.int_of_int(20);
				CHECK_I64(result, 6765);
				result = entry.int_of_int(1);
				CHECK_I64(result, 1);
			}

			/* The functions behind the table of function pointers. */
			entry.address = unit_symbol(&unit, "double_it");
			if (entry.address != NULL)
				CHECK_I64(entry.i64_of_i64(21), 42);

			entry.address = unit_symbol(&unit, "triple_it");
			if (entry.address != NULL)
				CHECK_I64(entry.i64_of_i64(-5), -15);
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run struct by value: structures of every class as arguments, against the interpreter and against the host's convention. */
static void
test_run_struct_by_value(void)
{
	static const struct host_pair pair = { 11, -22 };
	static const struct host_mixed mixed = { 33, 42.0 };
	static const struct host_floats floats = { 5.0f, 6.0f };
	static const struct host_doubles doubles = { 8.0, 12.0 };
	static const struct host_big big = { 1, 2, 3 };
	static const struct host_int_float int_float = { -44, 5.0f };
	static const struct host_ints ints = { 66, -77 };
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	int optimize;
	int64_t result;

	zc_buf_init(&text);
	fixed_module(&text, text_struct);
	zc_buf_putc(&text, '\0');
	compare_main("structures", (const char *)text.data, NULL);
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* Seven structures in registers and memory: 11 - 44 + 99 + 168 + 55 + 24 + 42 - 352 + 45 - 550. */
			entry.address = unit_symbol(&unit, "take");
			if (entry.address != NULL) {
				result = entry.take(pair, mixed, floats, doubles, big, int_float, -55);
				CHECK_I64(result, -502);
			}

			/* A structure that does not fit in the registers left goes wholly to the stack, and a later integer still takes a register. */
			entry.address = unit_symbol(&unit, "take_stack");
			if (entry.address != NULL) {
				result = entry.take_stack(1, 2, 3, 4, 5, pair, 99, ints);
				CHECK_I64(result, -69430885);
			}

			/* A packed structure goes to the stack: the fields are not aligned. */
			entry.address = unit_symbol(&unit, "take_packed");
			if (entry.address != NULL) {
				struct host_packed packed;

				packed.a = -3;
				packed.b = 100000;
				packed.c = -200;
				result = entry.take_packed(packed, -9);

				/* -3 + 200000 - 600 - 36. */
				CHECK_I64(result, 199361);
			}

			/* Structures of 3, 5, 6 and 12 bytes: the pieces of a register that do not fill it. */
			entry.address = unit_symbol(&unit, "take_odd");
			if (entry.address != NULL) {
				struct host_c3 c3;
				struct host_c5 c5;
				struct host_c6 c6;
				struct host_c12 c12;

				memset(&c3, 0, sizeof(c3));
				memset(&c5, 0, sizeof(c5));
				memset(&c6, 0, sizeof(c6));
				memset(&c12, 0, sizeof(c12));
				c3.b[0] = 2;
				c3.b[1] = 3;
				c3.b[2] = 4;
				c5.b[0] = 5;
				c5.b[4] = 6;
				c6.s[0] = -7;
				c6.s[1] = 8;
				c6.s[2] = -9;
				c12.b[0] = 10;
				c12.b[7] = 11;
				c12.b[8] = 12;
				c12.b[11] = 13;
				result = entry.take_odd(c3, c5, c6, c12);

				/* 2 + 9 + 20, then 35 + 66, then -91 + 136 - 171, then 230 + 319 + 372 + 481. */
				CHECK_I64(result, 1408);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run struct return: structures returned in registers and in memory, both ways. */
static void
test_run_struct_return(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	struct host_pair pair;
	struct host_mixed mixed;
	struct host_floats floats;
	struct host_doubles doubles;
	struct host_big big;
	struct host_int_float int_float;
	struct host_c3 c3;
	struct host_c5 c5;
	struct host_c6 c6;
	struct host_c12 c12;
	struct host_packed packed;
	struct host_pair host_pair_value;
	struct host_mixed host_mixed_value;
	struct host_floats host_floats_value;
	struct host_doubles host_doubles_value;
	struct host_big host_big_value;
	struct host_int_float host_int_float_value;
	int optimize;
	int64_t result;
	int64_t expected;

	/* The host's own results for the values the generated code makes. */
	host_pair_value = host_make_pair(40);
	host_mixed_value = host_make_mixed(7);
	host_floats_value = host_make_floats(5);
	host_doubles_value = host_make_doubles(9);
	host_big_value = host_make_big(13);
	host_int_float_value = host_make_int_float(-6);

	zc_buf_init(&text);
	fixed_module(&text, text_struct);
	zc_buf_putc(&text, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* The host reads what the generated code returns in rax and rdx, xmm0, xmm0 and xmm1, and through the hidden pointer. */
			entry.address = unit_symbol(&unit, "ret_ii");
			if (entry.address != NULL) {
				pair = entry.ret_pair(40);
				CHECK_I64(pair.a, host_pair_value.a);
				CHECK_I64(pair.b, host_pair_value.b);
			}

			entry.address = unit_symbol(&unit, "ret_id");
			if (entry.address != NULL) {
				mixed = entry.ret_mixed(7);
				CHECK_I64(mixed.i, host_mixed_value.i);
				CHECK(mixed.d == host_mixed_value.d);
			}

			entry.address = unit_symbol(&unit, "ret_ff");
			if (entry.address != NULL) {
				floats = entry.ret_floats(5);
				CHECK(floats.x == host_floats_value.x);
				CHECK(floats.y == host_floats_value.y);
			}

			entry.address = unit_symbol(&unit, "ret_dd");
			if (entry.address != NULL) {
				doubles = entry.ret_doubles(9);
				CHECK(doubles.x == host_doubles_value.x);
				CHECK(doubles.y == host_doubles_value.y);
			}

			entry.address = unit_symbol(&unit, "ret_big");
			if (entry.address != NULL) {
				big = entry.ret_big(13);
				CHECK_I64(big.a, host_big_value.a);
				CHECK_I64(big.b, host_big_value.b);
				CHECK_I64(big.c, host_big_value.c);
			}

			entry.address = unit_symbol(&unit, "ret_packed");
			if (entry.address != NULL) {
				packed = entry.ret_packed(7);
				CHECK_I64(packed.a, 7);
				CHECK_I64(packed.b, 70);
				CHECK_I64(packed.c, 700);
			}

			entry.address = unit_symbol(&unit, "ret_c3");
			if (entry.address != NULL) {
				c3 = entry.ret_c3(100);
				CHECK_I64(c3.b[0], 100);
				CHECK_I64(c3.b[1], 101);
				CHECK_I64(c3.b[2], 102);
			}

			entry.address = unit_symbol(&unit, "ret_c5");
			if (entry.address != NULL) {
				c5 = entry.ret_c5(20);
				CHECK_I64(c5.b[0], 20);
				CHECK_I64(c5.b[4], 24);
			}

			entry.address = unit_symbol(&unit, "ret_c6");
			if (entry.address != NULL) {
				c6 = entry.ret_c6(1000);
				CHECK_I64(c6.s[0], 1000);
				CHECK_I64(c6.s[1], 3000);
				CHECK_I64(c6.s[2], 5000);
			}

			entry.address = unit_symbol(&unit, "ret_c12");
			if (entry.address != NULL) {
				c12 = entry.ret_c12(50);
				CHECK_I64(c12.b[0], 50);
				CHECK_I64(c12.b[7], 57);
				CHECK_I64(c12.b[8], 58);
				CHECK_I64(c12.b[11], 61);
			}

			entry.address = unit_symbol(&unit, "ret_if");
			if (entry.address != NULL) {
				int_float = entry.ret_int_float(-6);
				CHECK_I64(int_float.i, host_int_float_value.i);
				CHECK(int_float.f == host_int_float_value.f);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);

	/* Generated code calls host functions that take and return structures. */
	zc_buf_init(&text);
	join_lines(&text, text_struct_host);
	zc_buf_putc(&text, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			entry.address = unit_symbol(&unit, "call_take");
			if (entry.address != NULL) {
				static const int64_t bases[3] = { 3, -4, 100 };
				unsigned index;

				for (index = 0;
				     index < 3;
				     index++) {
					struct host_pair a;
					struct host_mixed b;
					struct host_floats c;
					struct host_doubles d;
					struct host_big e;
					struct host_int_float f;
					struct host_ints g;
					int64_t base;

					base = bases[index];
					a.a = base;
					a.b = base * 2;
					b.i = base * 3;
					b.d = (double)(base * 5);
					c.x = (float)base;
					c.y = (float)(base + 1);
					d.x = (double)base;
					d.y = (double)(base * 2);
					e.a = base;
					e.b = base + 1;
					e.c = base + 2;
					f.i = (int32_t)base;
					f.f = (float)base;
					g.a = (int32_t)base;
					g.b = (int32_t)(base + 7);
					expected = host_take_structs(a, b, c, d, e, f, g, base * 11);
					result = entry.i64_of_i64(base);
					CHECK_I64(result, expected);
				}
			}

			entry.address = unit_symbol(&unit, "call_odd");
			if (entry.address != NULL) {
				static const int64_t starts[3] = { 1, -3, 200 };
				unsigned index;
				unsigned byte;

				for (index = 0;
				     index < 3;
				     index++) {
					int64_t base;

					base = starts[index];
					for (byte = 0;
					     byte < 3;
					     byte++)
						c3.b[byte] = (signed char)(base + (int64_t)byte);

					for (byte = 0;
					     byte < 5;
					     byte++)
						c5.b[byte] = (signed char)(base + 3 + (int64_t)byte);

					c6.s[0] = (short)base;
					c6.s[1] = (short)(base * 3);
					c6.s[2] = (short)(base * 5);
					for (byte = 0;
					     byte < 12;
					     byte++)
						c12.b[byte] = (signed char)(base + 3 * (int64_t)byte);

					expected = host_take_odd(c3, c5, c6, c12);
					result = entry.i64_of_i64(base);
					CHECK_I64(result, expected);
				}
			}

			entry.address = unit_symbol(&unit, "call_packed");
			if (entry.address != NULL) {
				static const int64_t numbers[3] = { 4, -6, 77 };
				unsigned index;

				for (index = 0;
				     index < 3;
				     index++) {
					packed.a = (signed char)numbers[index];
					packed.b = (int32_t)(numbers[index] * 7);
					packed.c = (short)(numbers[index] * 9);
					expected = host_take_packed(packed, 5);
					packed = host_make_packed(numbers[index]);
					expected = packed.a + 3 * (int64_t)packed.b + 5 * (int64_t)packed.c + 1000 * expected;
					result = entry.i64_of_i64(numbers[index]);
					CHECK_I64(result, expected);
				}
			}

			entry.address = unit_symbol(&unit, "call_make_odd");
			if (entry.address != NULL) {
				static const int64_t values[3] = { 9, -4, 120 };
				unsigned index;

				for (index = 0;
				     index < 3;
				     index++) {
					c3 = host_make_c3(values[index]);
					c5 = host_make_c5(values[index]);
					c6 = host_make_c6(values[index]);
					c12 = host_make_c12(values[index]);
					expected = (int64_t)(unsigned char)c3.b[0] + 3 * (int64_t)(unsigned char)c3.b[2] + 5 * (int64_t)(unsigned char)c5.b[0] + 7 * (int64_t)(unsigned char)c5.b[4] + 11 * (int64_t)c6.s[0] + 13 * (int64_t)c6.s[2] + 17 * (int64_t)(unsigned char)c12.b[0] + 19 * (int64_t)(unsigned char)c12.b[7] + 23 * (int64_t)(unsigned char)c12.b[11];
					result = entry.i64_of_i64(values[index]);
					CHECK_I64(result, expected);
				}
			}

			entry.address = unit_symbol(&unit, "call_make");
			if (entry.address != NULL) {
				static const int64_t values[3] = { 6, -9, 1000 };
				unsigned index;

				for (index = 0;
				     index < 3;
				     index++) {
					int64_t value;

					value = values[index];
					pair = host_make_pair(value);
					mixed = host_make_mixed(value);
					big = host_make_big(value);
					floats = host_make_floats(value);
					doubles = host_make_doubles(value);
					int_float = host_make_int_float(value);
					expected = (pair.a * 3 + pair.b) * 1 + (mixed.i * 3 + (int64_t)mixed.d) * 7 + (big.a + big.b + big.c) * 13 + ((int64_t)floats.x * 3 + (int64_t)floats.y) * 17 + ((int64_t)doubles.x * 3 + (int64_t)doubles.y) * 19 + ((int64_t)int_float.i * 3 + (int64_t)int_float.f) * 23;
					result = entry.i64_of_i64(value);
					CHECK_I64(result, expected);
				}
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run struct large: an aggregate copied by memcpy in the entry leaves the arguments in registers intact. */
static void
test_run_struct_large(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	struct host_large large;
	struct host_large returned;
	int optimize;
	int64_t result;

	zc_buf_init(&text);
	fixed_module(&text, text_struct_large);
	zc_buf_putc(&text, '\0');
	compare_main("large structures", (const char *)text.data, NULL);
	memset(&large, 0, sizeof(large));
	large.a[0] = 7;
	large.a[19] = -3;
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* 7 - 3 + 50 + 200 - 4000: the integers in rdi and rsi and the double in xmm0 survive the copy. */
			entry.address = unit_symbol(&unit, "take_large");
			if (entry.address != NULL) {
				result = entry.take_large(large, 5, 2.0, -4);
				CHECK_I64(result, -3746);
			}

			/* The integer in rsi survives the copy, and the result goes to the buffer the caller named. */
			entry.address = unit_symbol(&unit, "ret_large");
			if (entry.address != NULL) {
				returned = entry.ret_large(large, 9);
				CHECK_I64(returned.a[0], 7);
				CHECK_I64(returned.a[1], 9);
				CHECK_I64(returned.a[19], -3);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run varargs callee: functions with a variable argument list, called with few and many arguments, mixed with doubles, against the interpreter and the host's convention. */
static void
test_run_varargs_callee(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	int optimize;
	int64_t result;

	zc_buf_init(&text);
	fixed_module(&text, text_varargs);
	zc_buf_putc(&text, '\0');
	compare_main("variable arguments", (const char *)text.data, "3c\n37\n57\nee\n120\n");
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			entry.address = unit_symbol(&unit, "va_sum");
			if (entry.address != NULL) {
				/* None, one, five (all in registers) and fourteen (eight on the stack) arguments. */
				result = entry.variadic(0);
				CHECK_I64(result, 0);
				result = entry.variadic(1, (int64_t)-9);
				CHECK_I64(result, -9);
				result = entry.variadic(5, (int64_t)1, (int64_t)2, (int64_t)3, (int64_t)4, (int64_t)5);
				CHECK_I64(result, 15);
				result = entry.variadic(14, (int64_t)1, (int64_t)2, (int64_t)3, (int64_t)4, (int64_t)5, (int64_t)6, (int64_t)7, (int64_t)8, (int64_t)9, (int64_t)10, (int64_t)11, (int64_t)12, (int64_t)13, (int64_t)14);
				CHECK_I64(result, 105);
			}

			entry.address = unit_symbol(&unit, "va_mix");
			if (entry.address != NULL) {
				/* Three of each (3 * 9 + 5 * 12), then ten of each, which passes the eight vector registers. */
				result = entry.variadic(6, (int64_t)1, 2.5, (int64_t)3, 4.5, (int64_t)5, 6.5);
				CHECK_I64(result, 87);
				result = entry.variadic(20, (int64_t)1, 1.5, (int64_t)2, 2.5, (int64_t)3, 3.5, (int64_t)4, 4.5, (int64_t)5, 5.5, (int64_t)6, 6.5, (int64_t)7, 7.5, (int64_t)8, 8.5, (int64_t)9, 9.5, (int64_t)10, 10.5);
				CHECK_I64(result, 440);
			}

			entry.address = unit_symbol(&unit, "va_copy");
			if (entry.address != NULL) {
				result = entry.variadic(8, (int64_t)1, (int64_t)2, (int64_t)3, (int64_t)4, (int64_t)5, (int64_t)6, (int64_t)7, (int64_t)8);
				CHECK_I64(result, 288);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Appends an IR object that holds a string and its terminating zero. */
static void
append_string_object(
	struct zc_buf *module,
	const char *name,
	const char *string)
{
	size_t length;
	size_t index;

	length = strlen(string) + 1;
	zc_buf_printf(module, "object $%s size %lu align 1 local readonly string {\n  bytes", name, (unsigned long)length);
	for (index = 0;
	     index < length;
	     index++)
		zc_buf_printf(module, " %02x", (unsigned)(unsigned char)string[index]);

	zc_buf_puts(module, "\n}\n");
}

/* Checks run call snprintf: generated code calls the host's snprintf, which reads the vector register count from %al and takes doubles in registers and on the stack. */
static void
test_run_call_snprintf(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	char buffer[160];
	int optimize;
	int result;

	zc_buf_init(&text);
	append_string_object(&text, "fmt1", "%d:%s:%ld|%5.2f|%c");
	append_string_object(&text, "str1", "str");
	append_string_object(&text, "fmt2", "%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f");
	join_lines(&text, text_snprintf);
	zc_buf_putc(&text, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* Integers, a string, a long, a double and a character: the vector count is one. */
			entry.address = unit_symbol(&unit, "one");
			memset(buffer, 'Z', sizeof(buffer));
			result = entry.int_of_ptr(buffer);
			CHECK_I64(result, 28);
			CHECK_STR(buffer, "-42:str:123456789012| 3.14|x");

			/* The result is the length that would have been written; the buffer is cut and ended. */
			entry.address = unit_symbol(&unit, "small");
			memset(buffer, 'Z', sizeof(buffer));
			result = entry.int_of_ptr(buffer);
			CHECK_I64(result, 28);
			CHECK_STR(buffer, "-42:str");
			CHECK_U64((unsigned char)buffer[8], 'Z');

			/* Nine doubles: eight in registers (the count is eight) and one on the stack. */
			entry.address = unit_symbol(&unit, "nine");
			memset(buffer, 'Z', sizeof(buffer));
			result = entry.int_of_ptr(buffer);
			CHECK_I64(result, 35);
			CHECK_STR(buffer, "1.0 2.0 3.0 4.0 5.0 6.0 7.0 8.0 9.0");
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/*
 * Assembles a text and tries to load it with the host imports: the load must
 * fail with a message that has the given words, and leave no image behind.
 */
static void
expect_load_failure(
	const char *text,
	const char *words)
{
	struct zc_obj obj;
	struct zc_diag diag;
	struct x64run_image image;
	char message[256];
	int status;

	fill_imports();
	zc_diag_init(&diag, "test_x64_run", stderr);
	zc_obj_init(&obj, &zc_target_x86_64);
	status = as_assemble("load.s", text, strlen(text), &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	message[0] = '\0';
	status = x64run_load(&obj, imports, import_count, &image, message, sizeof(message));
	CHECK_I64(status, -1);
	if (strstr(message, words) == NULL) {
		check_failures++;
		printf("FAIL load failure message \"%s\" lacks \"%s\"\n", message, words);
	}

	CHECK(image.base == NULL);
	CHECK(image.section_address == NULL);
	zc_obj_free(&obj);
}

/* Checks that a loaded image keeps no address for a section that holds no program: a note, though it is allocated. */
static void
expect_note_not_loaded(void)
{
	static const char *const text = ".section .note.test,\"a\",@note\n.long 1\n.text\nf:\n\tret\n";
	struct zc_obj obj;
	struct zc_diag diag;
	struct x64run_image image;
	char message[256];
	uint32_t note;
	uint32_t code;
	int status;

	zc_diag_init(&diag, "test_x64_run", stderr);
	zc_obj_init(&obj, &zc_target_x86_64);
	status = as_assemble("note.s", text, strlen(text), &zc_target_x86_64, &obj, &diag);
	CHECK_I64(status, 0);
	status = x64run_load(&obj, imports, import_count, &image, message, sizeof(message));
	CHECK_I64(status, 0);
	if (status == 0) {
		note = zc_obj_find_section(&obj, ".note.test");
		code = zc_obj_find_section(&obj, ".text");
		CHECK(note != ZC_OBJ_NONE && code != ZC_OBJ_NONE);
		if (note != ZC_OBJ_NONE && code != ZC_OBJ_NONE) {
			CHECK_U64(image.section_address[note], 0);
			CHECK(image.section_address[code] != 0);
		}

		x64run_unload(&image);
	}

	zc_obj_free(&obj);
}

/* Checks run import far: calls through the stubs to host functions anywhere in the address space, a data address through the table of addresses, and an absolute address in data. */
static void
test_run_import_far(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	const struct zc_obj_section *section;
	size_t section_number;
	int optimize;
	int64_t result;
	int64_t expected;

	fill_imports();
	expect_note_not_loaded();

	/* Loads that must fail: an import nobody provides, an absolute 32-bit reference to a host function, a type the loader does not apply, an address of the image that does not fit in 32 bits. */
	expect_load_failure(".text\nf:\n\tcall nosuch@PLT\n\tret\n", "undefined symbol nosuch");
	expect_load_failure(".text\nf:\n\tmovq $host_add3, %rax\n\tret\n", "absolute 32-bit reference to the import host_add3");
	expect_load_failure(".text\nf:\n\tmovl $host_add3, %eax\n\tret\n", "unsupported relocation against host_add3");
	expect_load_failure(".data\nd:\n\t.quad 0\n.text\nf:\n\tmovq $d, %rax\n\tret\n", "does not fit in 32 bits");

	zc_buf_init(&text);
	join_lines(&text, text_far);
	zc_buf_putc(&text, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			entry.address = unit_symbol(&unit, "far");
			host_counter_variable = 5;
			if (entry.address != NULL) {
				result = entry.i64_of_i64(7);

				/* host_add3(7, 2, 3) = 723 and (4, 5, 6) = 456; both sums of ten: 1 + 4 + 9 + ... = 385 and 10 + 18 + ... = 220; the counter was 5. */
				expected = 723 + 456 * 1000 + 385 * 1000000 + (int64_t)220 * 1000000000 + (int64_t)5 * 1000000000000;
				CHECK_I64(result, expected);
				CHECK_I64(host_counter_variable, 105);
			}

			/* Only the sections that occupy memory at run time are loaded, each at its own place; a symbol that is not defined has no address. */
			for (section_number = 1;
			     section_number < unit.obj.sections.count;
			     section_number++) {
				section = zc_obj_section_at(&unit.obj, (uint32_t)section_number);
				if ((section->flags & ZC_SHF_ALLOC) != 0)
					CHECK(unit.image.section_address[section_number] != 0);
				else
					CHECK_U64(unit.image.section_address[section_number], 0);
			}

			CHECK(x64run_symbol(&unit.image, &unit.obj, "nosuch") == NULL);
			CHECK(x64run_symbol(&unit.image, &unit.obj, "host_add3") == NULL);
			CHECK(x64run_symbol(&unit.image, &unit.obj, "far") != NULL);

			/* Everything the image holds, stubs and slots included, is within 2 GiB, so that its own displacements fit. */
			CHECK(unit.image.size < ((size_t)1 << 31));
			CHECK(unit.image.got_count >= 3);
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run switch: dense tables, sparse chains, negative, narrow and wide cases, the default, and no case at all. */
static void
test_run_switch(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	int optimize;
	int value;
	int expected;
	int result;

	zc_buf_init(&text);
	fixed_module(&text, text_switch);
	zc_buf_putc(&text, '\0');
	compare_main("switch", (const char *)text.data, NULL);
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* The dense table: even numbers up to six give 1, odd ones up to five give 2, everything else 3. */
			entry.address = unit_symbol(&unit, "sw_table");
			if (entry.address != NULL) {
				for (value = -5; value < 12; value++) {
					expected = 3;
					if (value >= 0 && value <= 6)
						expected = (value % 2 == 0) ? 1 : 2;

					result = entry.int_of_int(value);
					CHECK_I64(result, expected);
				}

				/* The largest and smallest 32-bit values are not cases. */
				CHECK_I64(entry.int_of_int(0x7fffffff), 3);
				CHECK_I64(entry.int_of_int((int)0x80000000), 3);
			}

			/* A table across zero: -4 to -1 and 0 to 2. */
			entry.address = unit_symbol(&unit, "sw_neg");
			if (entry.address != NULL) {
				CHECK_I64(entry.int_of_int(-4), 10);
				CHECK_I64(entry.int_of_int(-3), 20);
				CHECK_I64(entry.int_of_int(-2), 10);
				CHECK_I64(entry.int_of_int(-1), 20);
				CHECK_I64(entry.int_of_int(0), 10);
				CHECK_I64(entry.int_of_int(1), 20);
				CHECK_I64(entry.int_of_int(2), 10);
				CHECK_I64(entry.int_of_int(3), 30);
				CHECK_I64(entry.int_of_int(-5), 30);
			}

			entry.address = unit_symbol(&unit, "sw_one");
			if (entry.address != NULL) {
				CHECK_I64(entry.int_of_int(42), 1);
				CHECK_I64(entry.int_of_int(41), 2);
				CHECK_I64(entry.int_of_int(43), 2);
				CHECK_I64(entry.int_of_int(0), 2);
			}

			entry.address = unit_symbol(&unit, "sw_empty");
			if (entry.address != NULL) {
				CHECK_I64(entry.int_of_int(0), 5);
				CHECK_I64(entry.int_of_int(-1), 5);
			}

			/* Eight-bit cases: the host passes a whole int with junk above the byte; only the low byte counts. */
			entry.address = unit_symbol(&unit, "sw_narrow");
			if (entry.address != NULL) {
				for (value = 0; value < 256; value++) {
					expected = 9;
					if (value == 0 || value == 2 || value == 4 || value == 0xfe)
						expected = 7;
					else if (value == 1 || value == 3 || value == 5 || value == 0xff)
						expected = 8;

					result = entry.int_of_int(value | 0x1200);
					CHECK_I64(result, expected);
				}
			}

			/* Sixty-four-bit cases that a 32-bit comparison would confuse with others. */
			entry.address = unit_symbol(&unit, "sw_chain");
			if (entry.address != NULL) {
				CHECK_I64(entry.int_of_i64(1), 11);
				CHECK_I64(entry.int_of_i64(1000), 22);
				CHECK_I64(entry.int_of_i64((int64_t)1 << 32), 22);
				CHECK_I64(entry.int_of_i64(-1), 11);
				CHECK_I64(entry.int_of_i64(0), 33);
				CHECK_I64(entry.int_of_i64(((int64_t)1 << 32) + 1), 33);
				CHECK_I64(entry.int_of_i64((int64_t)0xffffffff), 33);
			}

			entry.address = unit_symbol(&unit, "sw_wide");
			if (entry.address != NULL) {
				CHECK_I64(entry.int_of_i64(INT64_MAX - 1), 41);
				CHECK_I64(entry.int_of_i64(INT64_MAX), 42);
				CHECK_I64(entry.int_of_i64(INT64_MIN), 41);
				CHECK_I64(entry.int_of_i64(INT64_MIN + 1), 42);
				CHECK_I64(entry.int_of_i64(5), 43);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Works out what the function that reuses its result registers returns, with the host's own arithmetic. */
static double
sse_reuse_reference(
	double c,
	int count,
	float f)
{
	double x;
	float y;
	int index;

	x = 2.0;
	y = 3.0f;
	for (index = 0;
	     index < count;
	     index++) {
		x = c - x;
		x = c / x;
		y = f - y;
		y = f + y;
		y = y * f;
	}

	return x + (double)y;
}

/* Checks run float sse: arithmetic and comparisons on every pair of edge values, calls with floats in registers and on the stack, and structures of floats. */
static void
test_run_float_sse(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	struct host_floats floats;
	struct host_doubles doubles;
	int optimize;
	int index;
	double expected;
	double result;

	run_fp_cases("sse hand cases", sse_cases, sizeof(sse_cases) / sizeof(sse_cases[0]));
	for (index = 0; index < 2; index++) {
		zc_buf_init(&text);
		generate_float_module(&text, &fp_types[index]);
		zc_buf_putc(&text, '\0');
		compare_main(index == 0 ? "double operations" : "float operations", (const char *)text.data, NULL);
		zc_buf_free(&text);
	}

	/* The calling convention for floats: with the interpreter, and with the host's functions. */
	zc_buf_init(&text);
	join_lines(&text, text_prelude);
	join_lines(&text, text_float_show);
	join_lines(&text, text_sse);
	zc_buf_putc(&text, '\0');
	compare_main("float calls", (const char *)text.data, "40c8b24000000000\nc00c000000000000\n40400000\nfa1\n4014000000000000\n3ffaaaaaaaaaaaab\nc03151f51b3bea36\n");
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* Ten doubles (two on the stack), a float and an int, by the formula the function states: (((((((2 * 1 + 3) * 4 + 5) * 6 + 7) * 8 + 9) * 10) + 1.5) - 7). */
			entry.address = unit_symbol(&unit, "sse_many");
			if (entry.address != NULL) {
				result = entry.sse_many(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 1.5f, -7);
				CHECK(result == 12644.5);
			}

			entry.address = unit_symbol(&unit, "sse_struct");
			if (entry.address != NULL) {
				floats.x = 2.0f;
				floats.y = 3.0f;
				doubles.x = 10.0;
				doubles.y = 100.0;
				result = entry.sse_struct(floats, doubles, 0.5f, 4.0);

				/* 2 * 10 + 3 * 100 + 0.5 - 4. */
				expected = 316.5;
				CHECK(result == expected);
			}

			entry.address = unit_symbol(&unit, "sse_unary");
			if (entry.address != NULL) {
				result = entry.sse_unary(1.5f, 2.0);
				CHECK(result == -3.5);
			}

			entry.address = unit_symbol(&unit, "sse_float_ret");
			if (entry.address != NULL)
				CHECK(entry.float_ret(3.0) == 3.0f);

			/* A result register that is also the second operand, in a loop. */
			entry.address = unit_symbol(&unit, "sse_reuse");
			if (entry.address != NULL) {
				for (index = 0; index < 10; index++) {
					result = entry.sse_reuse(5.0, index, 1.5f);
					expected = sse_reuse_reference(5.0, index, 1.5f);
					CHECK(result == expected);
				}
			}

			entry.address = unit_symbol(&unit, "sse_to_int");
			if (entry.address != NULL)
				CHECK_I64(entry.sse_to_int(-4.75, 1.5f), -4 * 1000 + 1);
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* The long double values the host runs the extended-precision functions on. */
static volatile long double ld_inputs[6];

/* Checks run long double: extended-precision arithmetic, comparison and conversion, against the interpreter and against the host's own long double arithmetic. */
static void
test_run_long_double(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	long double a;
	long double b;
	long double c;
	unsigned first;
	unsigned second;
	int optimize;

	run_fp_cases("x87 hand cases", x87_cases, sizeof(x87_cases) / sizeof(x87_cases[0]));
	zc_buf_init(&text);
	generate_float_module(&text, &fp_types[2]);
	zc_buf_putc(&text, '\0');
	compare_main("long double operations", (const char *)text.data, NULL);
	zc_buf_free(&text);

	/* The host's values: made at run time, so that the host compiler does not fold the expected results. */
	ld_inputs[0] = 1.0L;
	ld_inputs[1] = -2.5L;
	ld_inputs[2] = 3.0L;
	ld_inputs[3] = 0.1L;
	ld_inputs[4] = 1.0e300L;
	ld_inputs[5] = -0.0L;

	zc_buf_init(&text);
	join_lines(&text, text_x87);
	zc_buf_putc(&text, '\0');
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) != 0) {
			unit_close(&unit);
			continue;
		}

		for (first = 0; first < 6; first++) {
			for (second = 0; second < 6; second++) {
				a = ld_inputs[first];
				b = ld_inputs[second];

				/* Long doubles are passed in memory and returned in st(0). */
				entry.address = unit_symbol(&unit, "ld_add");
				expect_long_double("ld_add", entry.ld_binary(a, b), a + b);
				entry.address = unit_symbol(&unit, "ld_sub");
				expect_long_double("ld_sub", entry.ld_binary(a, b), a - b);
				entry.address = unit_symbol(&unit, "ld_mul");
				expect_long_double("ld_mul", entry.ld_binary(a, b), a * b);
				if (b != 0.0L) {
					entry.address = unit_symbol(&unit, "ld_div");
					expect_long_double("ld_div", entry.ld_binary(a, b), a / b);
				}

				entry.address = unit_symbol(&unit, "ld_lt");
				CHECK_I64(entry.ld_compare(a, b), a < b);
				entry.address = unit_symbol(&unit, "ld_eq");
				CHECK_I64(entry.ld_compare(a, b), a == b);
			}

			a = ld_inputs[first];
			entry.address = unit_symbol(&unit, "ld_neg");
			expect_long_double("ld_neg", entry.ld_unary(a), -a);
		}

		/* A chain of calls between generated functions: -((a + b) * c / a). */
		a = ld_inputs[2];
		b = ld_inputs[3];
		c = ld_inputs[1];
		entry.address = unit_symbol(&unit, "ld_chain");
		expect_long_double("ld_chain", entry.ld_chain(a, b, c), -((a + b) * c / a));

		/* Conversions with integers and doubles. */
		entry.address = unit_symbol(&unit, "ld_from_i64");
		expect_long_double("ld_from_i64", entry.ld_of_i64(-(int64_t)123456789012345), (long double)-(int64_t)123456789012345);
		expect_long_double("ld_from_i64 min", entry.ld_of_i64(INT64_MIN), (long double)INT64_MIN);
		entry.address = unit_symbol(&unit, "ld_to_i64");
		CHECK_I64(entry.i64_of_ld(-2.75L), -2);
		CHECK_I64(entry.i64_of_ld(9007199254740993.0L), (int64_t)9007199254740993);
		entry.address = unit_symbol(&unit, "ld_from_double");
		expect_long_double("ld_from_double", entry.ld_of_double(0.1), (long double)0.1);
		entry.address = unit_symbol(&unit, "ld_to_double");
		CHECK(entry.double_of_ld(0.1L) == (double)0.1L);
		CHECK(entry.double_of_ld(1.0e300L * 1.0e10L) == (double)(1.0e300L * 1.0e10L));
		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Checks run alloca: stack blocks of a run-time size, aligned, in loops, and the stack back in place after the function returns. */
static void
test_run_alloca(void)
{
	struct zc_buf text;
	struct unit unit;
	union host_function entry;
	int optimize;
	int64_t result;
	int index;

	zc_buf_init(&text);
	fixed_module(&text, text_alloca);
	zc_buf_putc(&text, '\0');

	/* By hand: alloca_fn(40, 0x1ff) is 255 + 77 + 40 + 5, the pointers being aligned; alloca_fn(1, 3) reads the same byte twice (77); the loop sums 0 .. 99. */
	compare_main("alloca", (const char *)text.data, "179\na0\n1356\n1150\n3\n");
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize, 0) == 0) {
			/* Many calls: each frees its blocks on return, so a leaked stack would run out. */
			entry.address = unit_symbol(&unit, "alloca_loop");
			if (entry.address != NULL) {
				for (index = 0; index < 200; index++) {
					result = entry.int_of_int(100);
					CHECK_I64(result, 4950);
				}

				/* A large count: sixty-four bytes each, a megabyte in all, still within the thread's stack. */
				result = entry.int_of_int(16000);
				CHECK_I64(result, (int64_t)16000 * 15999 / 2);
			}

			entry.address = unit_symbol(&unit, "alloca_fn");
			if (entry.address != NULL) {
				result = entry.i64_of_i64_i32(40, 0x1ff);
				CHECK_I64(result, 377);
				result = entry.i64_of_i64_i32(100000, 7);
				CHECK_I64(result, 7 + 77 + 100000 + 5);
			}
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The generated code runs only on an x86_64 host; a skipped run is not a pass. */
	if (host_is_x86_64) {
		/* Runs the tests in the order they are written. */
		test_run_integer_ops();
		test_run_division_signs();
		test_run_shifts();
		test_run_compares();
		test_run_conversions();
		test_run_narrow_args_returns();
		test_run_memory();
		test_run_calls_many_args();
		test_run_struct_by_value();
		test_run_struct_return();
		test_run_struct_large();
		test_run_varargs_callee();
		test_run_call_snprintf();
		test_run_import_far();
		test_run_switch();
		test_run_float_sse();
		test_run_long_double();
		test_run_alloca();

		/* Prints the summary line the test runner reads. */
		status = check_report("test_x64_run");
	} else {
		printf("test_x64_run: SKIP not an x86_64 host\n");
		status = 1;
	}

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
