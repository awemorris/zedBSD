/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * IR through code generation and the assembler.
 *
 * Each module below is IR text.  It is parsed, verified, compiled to
 * assembly text and assembled for x86_64 (at both allocation levels), and
 * the object is checked against what the IR says and against the machine's
 * rules, not against the tools' own output: every function and object is a
 * symbol of the right kind and place, the text decodes with the independent
 * decoder into whole instructions that start with the frame prologue and
 * end with a return, every PC-relative relocation counts from the end of
 * its instruction, and the data pointers are relocations of the right
 * symbol.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "x86_64/x64.h"
#include "tests/x64dec.h"

/* The IR text of one module, a line per string. */
static const char *const module_integer[] = {
	"func $int_ops global (i32 v1, i32 v2, i64 v3, i64 v4, i16 v5, i8 v6) -> i64 {",
	"b0:",
	"  v7 = add.i32 v1, v2",
	"  v8 = sub.i32 v7, 5",
	"  v9 = mul.i32 v8, v2",
	"  v10 = mul.i32 v9, 12",
	"  v11 = and.i32 v10, v1",
	"  v12 = or.i32 v11, 0x100",
	"  v13 = xor.i32 v12, v2",
	"  v14 = neg.i32 v13",
	"  v15 = not.i32 v14",
	"  v16 = shl.i32 v15, v2",
	"  v17 = lshr.i32 v16, 3",
	"  v18 = ashr.i32 v17, v2",
	"  v19 = add.i64 v3, v4",
	"  v20 = sub.i64 v19, 0x123456789abc",
	"  v21 = mul.i64 v20, v4",
	"  v22 = and.i64 v21, 0xff",
	"  v23 = or.i64 v22, v3",
	"  v24 = xor.i64 v23, -1",
	"  v25 = shl.i64 v24, 7",
	"  v26 = lshr.i64 v25, v4",
	"  v27 = ashr.i64 v26, 1",
	"  v28 = sext.i64.i32 v18",
	"  v29 = zext.i64.i32 v18",
	"  v30 = add.i64 v28, v29",
	"  v31 = add.i64 v30, v27",
	"  v32 = sext.i32.i16 v5",
	"  v33 = zext.i32.i8 v6",
	"  v34 = sext.i64.i32 v32",
	"  v35 = zext.i64.i32 v33",
	"  v36 = add.i64 v34, v35",
	"  v37 = add.i64 v31, v36",
	"  v38 = trunc.i16.i64 v37",
	"  v39 = trunc.i8.i32 v18",
	"  v40 = zext.i64.i16 v38",
	"  v41 = zext.i64.i8 v39",
	"  v42 = add.i64 v40, v41",
	"  v43 = add.i64 v37, v42",
	"  v44 = const.i64 0x123456789abcdef0",
	"  v45 = const.i64 0",
	"  v46 = const.i32 0",
	"  v47 = zext.i64.i32 v46",
	"  v48 = add.i64 v44, v45",
	"  v49 = add.i64 v48, v47",
	"  v50 = add.i64 v43, v49",
	"  v51 = mul.i64 v50, 100000",
	"  v52 = mul.i32 v1, v2",
	"  v53 = mul.i16 v5, 3",
	"  v54 = mul.i8 v6, v6",
	"  v55 = zext.i64.i32 v52",
	"  v56 = zext.i64.i16 v53",
	"  v57 = zext.i64.i8 v54",
	"  v58 = add.i64 v51, v55",
	"  v59 = add.i64 v58, v56",
	"  v60 = add.i64 v59, v57",
	"  ret v60",
	"}",
	"func $div_ops global (i32 v1, i32 v2, i64 v3, i64 v4, i8 v5, i8 v6, i16 v7, i16 v8) -> i64 {",
	"b0:",
	"  v9 = sdiv.i32 v1, v2",
	"  v10 = srem.i32 v1, v2",
	"  v11 = udiv.i32 v1, v2",
	"  v12 = urem.i32 v1, v2",
	"  v13 = sdiv.i64 v3, v4",
	"  v14 = srem.i64 v3, v4",
	"  v15 = udiv.i64 v3, v4",
	"  v16 = urem.i64 v3, v4",
	"  v17 = sdiv.i8 v5, v6",
	"  v18 = udiv.i8 v5, v6",
	"  v19 = srem.i16 v7, v8",
	"  v20 = urem.i16 v7, v8",
	"  v21 = sdiv.i32 v1, 7",
	"  v22 = udiv.i64 v3, 10",
	"  v23 = zext.i64.i32 v9",
	"  v24 = zext.i64.i32 v10",
	"  v25 = zext.i64.i32 v11",
	"  v26 = zext.i64.i32 v12",
	"  v27 = zext.i64.i8 v17",
	"  v28 = zext.i64.i8 v18",
	"  v29 = zext.i64.i16 v19",
	"  v30 = zext.i64.i16 v20",
	"  v31 = zext.i64.i32 v21",
	"  v32 = add.i64 v23, v24",
	"  v33 = add.i64 v32, v25",
	"  v34 = add.i64 v33, v26",
	"  v35 = add.i64 v34, v13",
	"  v36 = add.i64 v35, v14",
	"  v37 = add.i64 v36, v15",
	"  v38 = add.i64 v37, v16",
	"  v39 = add.i64 v38, v27",
	"  v40 = add.i64 v39, v28",
	"  v41 = add.i64 v40, v29",
	"  v42 = add.i64 v41, v30",
	"  v43 = add.i64 v42, v31",
	"  v44 = add.i64 v43, v22",
	"  ret v44",
	"}",
	"func $cmp_ops global (i32 v1, i32 v2, i64 v3, i64 v4, i8 v5, i16 v6) -> i32 {",
	"b0:",
	"  v7 = icmp.eq.i32 v1, v2",
	"  v8 = icmp.ne.i32 v1, v2",
	"  v9 = icmp.slt.i32 v1, v2",
	"  v10 = icmp.sle.i32 v1, v2",
	"  v11 = icmp.sgt.i32 v1, v2",
	"  v12 = icmp.sge.i32 v1, v2",
	"  v13 = icmp.ult.i32 v1, v2",
	"  v14 = icmp.ule.i32 v1, v2",
	"  v15 = icmp.ugt.i32 v1, v2",
	"  v16 = icmp.uge.i32 v1, v2",
	"  v17 = icmp.slt.i64 v3, v4",
	"  v18 = icmp.ult.i64 v3, 0x123456789",
	"  v19 = icmp.eq.i8 v5, 3",
	"  v20 = icmp.sgt.i16 v6, -2",
	"  v21 = icmp.eq.i32 v1, 0",
	"  v22 = icmp.ne.i64 v3, 0",
	"  v23 = icmp.slt.i32 5, v1",
	"  v24 = add.i32 v7, v8",
	"  v25 = add.i32 v24, v9",
	"  v26 = add.i32 v25, v10",
	"  v27 = add.i32 v26, v11",
	"  v28 = add.i32 v27, v12",
	"  v29 = add.i32 v28, v13",
	"  v30 = add.i32 v29, v14",
	"  v31 = add.i32 v30, v15",
	"  v32 = add.i32 v31, v16",
	"  v33 = add.i32 v32, v17",
	"  v34 = add.i32 v33, v18",
	"  v35 = add.i32 v34, v19",
	"  v36 = add.i32 v35, v20",
	"  v37 = add.i32 v36, v21",
	"  v38 = add.i32 v37, v22",
	"  v39 = add.i32 v38, v23",
	"  v40 = icmp.sge.i64 v3, v4",
	"  cbr v40, b1, b2",
	"b1:",
	"  v41 = add.i32 v39, 100",
	"  cbr v1, b3, b2",
	"b2:",
	"  v42 = icmp.ugt.i16 v6, 5",
	"  cbr v42, b3, b4",
	"b3:",
	"  ret v39",
	"b4:",
	"  ret 0",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const module_memory[] = {
	"agg A0 size 16 align 8 leaves 0:i64 8:f64",
	"agg A1 size 24 align 8",
	"agg A2 size 8 align 4 leaves 0:i32 4:i32",
	"agg A3 size 8 align 4 leaves 0:f32 4:f32",
	"agg A4 size 16 align 8 leaves 0:i64 8:i64",
	"object $buf size 16 align 8 local {",
	"  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10",
	"}",
	"object $counter size 8 align 8 global {",
	"  bytes 2a 00 00 00 00 00 00 00",
	"}",
	"object $zeros size 64 align 16 global zero",
	"object $table size 24 align 8 global {",
	"  ptr $buf+4",
	"  ptr $ext_data+0",
	"  ptr $callee+0",
	"}",
	"object $msg size 4 align 1 local readonly string {",
	"  bytes 61 62 63 00",
	"}",
	"declare object $ext_data",
	"declare func $ext_func",
	"declare func $printf",
	"declare func $memcpy",
	"declare func $snprintf",
	"func $callee global (i32 v1, i64 v2) -> i64 {",
	"b0:",
	"  v3 = sext.i64.i32 v1",
	"  v4 = add.i64 v3, v2",
	"  ret v4",
	"}",
	"func $mem_ops global (i64 v1, i32 v2) -> i64 {",
	"  slot s0 size 64 align 16 taken",
	"  slot s1 size 4 align 4 local",
	"b0:",
	"  v3 = slotaddr s0",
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
	"  v32 = globaladdr $ext_data+16",
	"  v33 = load.i64 [v32+0] align 8",
	"  v34 = add.i64 v31, v33",
	"  v35 = globaladdr $table",
	"  v36 = load.i64 [v35+0] align 8",
	"  v37 = load.i8 [v36+0] align 1",
	"  v38 = zext.i64.i8 v37",
	"  v39 = add.i64 v34, v38",
	"  v40 = copy.i64 $buf+8",
	"  v41 = copy.i64 v40",
	"  v42 = add.i64 v39, v41",
	"  ret v42",
	"}",
	"func $copies global (i64 v1, i64 v2) -> i64 {",
	"  slot s0 size 1024 align 16 taken",
	"  slot s1 size 64 align 8 taken",
	"b0:",
	"  v3 = slotaddr s0",
	"  v4 = slotaddr s1",
	"  memset [v3], 0 size 1024 align 16",
	"  memset [v4], 255 size 64 align 8",
	"  memset [v3], 7 size 5 align 1",
	"  memcpy [v3], [v4] size 8 align 8",
	"  memcpy [v3], [v4] size 16 align 8",
	"  memcpy [v3], [v4] size 31 align 1",
	"  memcpy [v3], [v1] size 64 align 8",
	"  memcpy [v1], [v3] size 100 align 1",
	"  memcpy [v1], [v2] size 1000 align 8",
	"  memset [v1], 3 size 200 align 8",
	"  v5 = load.i64 [v3+8] align 8",
	"  ret v5",
	"}",
	"func $calls global (i32 v1, i64 v2, i64 v3) -> i64 {",
	"b0:",
	"  v4 = call.i64 $callee(i32 v1, i64 v2)",
	"  v5 = globaladdr $callee",
	"  v6 = call.i64 v5(i32 3, i64 v4)",
	"  v7 = call.i64 v3(i32 v1, i64 v6)",
	"  v8 = globaladdr $msg",
	"  v9 = call.i32 $printf(i64 v8, i32 v1, i64 v2) fixed 1 variadic",
	"  v10 = call.i32 $ext_func(i64 v8) unprototyped",
	"  v11 = sext.i64.i32 v9",
	"  v12 = add.i64 v7, v11",
	"  v13 = call.i64 $many(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7, i64 v12, i32 9, i32 10)",
	"  call.void $nothing()",
	"  ret v13",
	"}",
	"func $many global (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8, i32 v9, i32 v10) -> i64 {",
	"b0:",
	"  v11 = add.i64 v1, v2",
	"  v12 = add.i64 v11, v3",
	"  v13 = add.i64 v12, v4",
	"  v14 = add.i64 v13, v5",
	"  v15 = add.i64 v14, v6",
	"  v16 = add.i64 v15, v7",
	"  v17 = add.i64 v16, v8",
	"  v18 = sext.i64.i32 v9",
	"  v19 = sext.i64.i32 v10",
	"  v20 = add.i64 v17, v18",
	"  v21 = add.i64 v20, v19",
	"  ret v21",
	"}",
	"func $nothing global () -> void {",
	"b0:",
	"  ret",
	"}",
	"func $narrow global (i8 v1, i16 v2) -> i16 {",
	"b0:",
	"  v3 = zext.i32.i8 v1",
	"  v4 = sext.i32.i16 v2",
	"  v5 = add.i32 v3, v4",
	"  v6 = trunc.i16.i32 v5",
	"  ret v6",
	"}",
	"func $narrow_caller global (i32 v1) -> i32 {",
	"b0:",
	"  v2 = trunc.i8.i32 v1",
	"  v3 = trunc.i16.i32 v1",
	"  v4 = call.i16 $narrow(i8 v2, i16 v3)",
	"  v5 = sext.i32.i16 v4",
	"  ret v5",
	"}",
	"func $struct_args global (blk A0 s0, blk A1 s1, blk A2 s2, blk A3 s3, i32 v1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 24 align 8 taken",
	"  slot s2 size 8 align 4 taken",
	"  slot s3 size 8 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = load.i64 [v2+0] align 8",
	"  v4 = slotaddr s1",
	"  v5 = load.i64 [v4+16] align 8",
	"  v6 = slotaddr s2",
	"  v7 = load.i32 [v6+4] align 4",
	"  v8 = sext.i64.i32 v7",
	"  v9 = add.i64 v3, v5",
	"  v10 = add.i64 v9, v8",
	"  v11 = sext.i64.i32 v1",
	"  v12 = add.i64 v10, v11",
	"  ret v12",
	"}",
	"func $struct_ret global (i64 v1) -> blk A4 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], v1 align 8",
	"  store.i64 [v2+8], 5 align 8",
	"  ret v2",
	"}",
	"func $struct_ret_big global (i64 v1) -> blk A1 {",
	"  slot s0 size 24 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], v1 align 8",
	"  store.i64 [v2+8], 5 align 8",
	"  store.i64 [v2+16], 6 align 8",
	"  ret v2",
	"}",
	"func $struct_caller global (i64 v1) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"  slot s1 size 24 align 8 taken",
	"  slot s2 size 8 align 4 taken",
	"  slot s3 size 8 align 4 taken",
	"  slot s4 size 16 align 8 taken",
	"  slot s5 size 24 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = slotaddr s2",
	"  v5 = slotaddr s3",
	"  v6 = slotaddr s4",
	"  v7 = slotaddr s5",
	"  call.blk $struct_ret(i64 v1) ret A4 [v6]",
	"  call.blk $struct_ret_big(i64 v1) ret A1 [v7]",
	"  v8 = call.i64 $struct_args(blk A0 v2, blk A1 v3, blk A2 v4, blk A3 v5, i32 1)",
	"  v9 = load.i64 [v6+8] align 8",
	"  v10 = load.i64 [v7+16] align 8",
	"  v11 = add.i64 v8, v9",
	"  v12 = add.i64 v11, v10",
	"  ret v12",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const module_sse[] = {
	"object $dconst size 8 align 8 local readonly {",
	"  bytes 00 00 00 00 00 00 f0 3f",
	"}",
	"func $sse_ops global (f64 v1, f64 v2, f32 v3, f32 v4, i32 v5, i64 v6) -> f64 {",
	"b0:",
	"  v7 = fadd.f64 v1, v2",
	"  v8 = fsub.f64 v7, v1",
	"  v9 = fmul.f64 v8, v2",
	"  v10 = fdiv.f64 v9, v2",
	"  v11 = fneg.f64 v10",
	"  v12 = fadd.f32 v3, v4",
	"  v13 = fsub.f32 v12, v3",
	"  v14 = fmul.f32 v13, v4",
	"  v15 = fdiv.f32 v14, v4",
	"  v16 = fneg.f32 v15",
	"  v17 = fpext.f64.f32 v16",
	"  v18 = fptrunc.f32.f64 v11",
	"  v19 = fpext.f64.f32 v18",
	"  v20 = fadd.f64 v17, v19",
	"  v21 = sitofp.f64.i32 v5",
	"  v22 = sitofp.f64.i64 v6",
	"  v23 = uitofp.f64.i32 v5",
	"  v24 = uitofp.f64.i64 v6",
	"  v25 = sitofp.f32.i32 v5",
	"  v26 = sitofp.f32.i64 v6",
	"  v27 = uitofp.f32.i64 v6",
	"  v28 = fpext.f64.f32 v25",
	"  v29 = fpext.f64.f32 v26",
	"  v30 = fpext.f64.f32 v27",
	"  v31 = fadd.f64 v21, v22",
	"  v32 = fadd.f64 v31, v23",
	"  v33 = fadd.f64 v32, v24",
	"  v34 = fadd.f64 v33, v28",
	"  v35 = fadd.f64 v34, v29",
	"  v36 = fadd.f64 v35, v30",
	"  v37 = fadd.f64 v36, v20",
	"  v38 = fptosi.i32.f64 v37",
	"  v39 = fptosi.i64.f64 v37",
	"  v40 = fptoui.i32.f64 v37",
	"  v41 = fptoui.i64.f64 v37",
	"  v42 = fptosi.i32.f32 v13",
	"  v43 = fptosi.i64.f32 v13",
	"  v44 = fptoui.i64.f32 v13",
	"  v45 = sext.i64.i32 v38",
	"  v46 = add.i64 v45, v39",
	"  v47 = zext.i64.i32 v40",
	"  v48 = add.i64 v46, v47",
	"  v49 = add.i64 v48, v41",
	"  v50 = sext.i64.i32 v42",
	"  v51 = add.i64 v49, v50",
	"  v52 = add.i64 v51, v43",
	"  v53 = add.i64 v52, v44",
	"  v54 = sitofp.f64.i64 v53",
	"  v55 = fadd.f64 v54, v37",
	"  v56 = const.f64 0x3ff0000000000000",
	"  v57 = const.f32 0x40490fdb",
	"  v58 = fpext.f64.f32 v57",
	"  v59 = fadd.f64 v55, v56",
	"  v60 = fadd.f64 v59, v58",
	"  v61 = const.f64 0x0000000000000000",
	"  v62 = fadd.f64 v60, v61",
	"  v63 = load.f64 [$dconst+0] align 8",
	"  v64 = fadd.f64 v62, v63",
	"  ret v64",
	"}",
	"func $sse_cmp global (f64 v1, f64 v2, f32 v3, f32 v4) -> i32 {",
	"b0:",
	"  v5 = fcmp.feq.f64 v1, v2",
	"  v6 = fcmp.fne.f64 v1, v2",
	"  v7 = fcmp.flt.f64 v1, v2",
	"  v8 = fcmp.fle.f64 v1, v2",
	"  v9 = fcmp.fgt.f64 v1, v2",
	"  v10 = fcmp.fge.f64 v1, v2",
	"  v11 = fcmp.feq.f32 v3, v4",
	"  v12 = fcmp.fne.f32 v3, v4",
	"  v13 = fcmp.flt.f32 v3, v4",
	"  v14 = fcmp.fle.f32 v3, v4",
	"  v15 = fcmp.fgt.f32 v3, v4",
	"  v16 = fcmp.fge.f32 v3, v4",
	"  v17 = add.i32 v5, v6",
	"  v18 = add.i32 v17, v7",
	"  v19 = add.i32 v18, v8",
	"  v20 = add.i32 v19, v9",
	"  v21 = add.i32 v20, v10",
	"  v22 = add.i32 v21, v11",
	"  v23 = add.i32 v22, v12",
	"  v24 = add.i32 v23, v13",
	"  v25 = add.i32 v24, v14",
	"  v26 = add.i32 v25, v15",
	"  v27 = add.i32 v26, v16",
	"  v28 = fcmp.flt.f64 v1, v2",
	"  cbr v28, b1, b2",
	"b1:",
	"  v29 = fcmp.fne.f32 v3, v4",
	"  cbr v29, b3, b2",
	"b2:",
	"  ret v27",
	"b3:",
	"  v30 = add.i32 v27, 1000",
	"  ret v30",
	"}",
	"func $sse_many global (f64 v1, f64 v2, f64 v3, f64 v4, f64 v5, f64 v6, f64 v7, f64 v8, f64 v9, f64 v10, f32 v11, i32 v12) -> f64 {",
	"b0:",
	"  v13 = fadd.f64 v1, v2",
	"  v14 = fadd.f64 v13, v3",
	"  v15 = fadd.f64 v14, v4",
	"  v16 = fadd.f64 v15, v5",
	"  v17 = fadd.f64 v16, v6",
	"  v18 = fadd.f64 v17, v7",
	"  v19 = fadd.f64 v18, v8",
	"  v20 = fadd.f64 v19, v9",
	"  v21 = fadd.f64 v20, v10",
	"  v22 = fpext.f64.f32 v11",
	"  v23 = fadd.f64 v21, v22",
	"  v24 = sitofp.f64.i32 v12",
	"  v25 = fadd.f64 v23, v24",
	"  ret v25",
	"}",
	"func $sse_call global (f64 v1) -> f64 {",
	"b0:",
	"  v2 = const.f64 0x4000000000000000",
	"  v3 = const.f32 0x40400000",
	"  v4 = call.f64 $sse_many(f64 v1, f64 v2, f64 v1, f64 v2, f64 v1, f64 v2, f64 v1, f64 v2, f64 v1, f64 v2, f32 v3, i32 7)",
	"  v5 = call.i32 $printf(i64 $dconst, f64 v4, i32 3) fixed 1 variadic",
	"  v6 = call.f64 $sse_call2(f32 v3, f64 v4)",
	"  ret v6",
	"}",
	"declare func $printf",
	"func $sse_call2 global (f32 v1, f64 v2) -> f64 {",
	"b0:",
	"  v3 = fpext.f64.f32 v1",
	"  v4 = fadd.f64 v3, v2",
	"  ret v4",
	"}",
	"agg A0 size 8 align 4 leaves 0:f32 4:f32",
	"agg A1 size 16 align 8 leaves 0:f64 8:f64",
	"func $sse_struct global (blk A0 s0, blk A1 s1) -> f64 {",
	"  slot s0 size 8 align 4 taken",
	"  slot s1 size 16 align 8 taken",
	"b0:",
	"  v1 = slotaddr s0",
	"  v2 = load.f32 [v1+4] align 4",
	"  v3 = fpext.f64.f32 v2",
	"  v4 = slotaddr s1",
	"  v5 = load.f64 [v4+8] align 8",
	"  v6 = fadd.f64 v3, v5",
	"  ret v6",
	"}",
	"func $sse_struct_ret global (f64 v1) -> blk A1 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.f64 [v2+0], v1 align 8",
	"  store.f64 [v2+8], v1 align 8",
	"  ret v2",
	"}",
	"func $sse_bits global (f64 v1, f32 v2) -> i64 {",
	"  slot s0 size 16 align 8 taken",
	"b0:",
	"  v3 = slotaddr s0",
	"  store.f64 [v3+0], v1 align 8",
	"  store.f32 [v3+8], v2 align 4",
	"  v4 = load.i64 [v3+0] align 8",
	"  v5 = load.i32 [v3+8] align 4",
	"  v6 = zext.i64.i32 v5",
	"  v7 = xor.i64 v4, v6",
	"  ret v7",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const module_x87[] = {
	"object $ld size 16 align 16 global {",
	"  bytes 00 00 00 00 00 00 00 80 ff 3f 00 00 00 00 00 00",
	"}",
	"func $x87_ops global (f80 v1, f80 v2, f64 v3, i32 v4, i64 v5) -> f80 {",
	"b0:",
	"  v6 = fadd.f80 v1, v2",
	"  v7 = fsub.f80 v6, v1",
	"  v8 = fmul.f80 v7, v2",
	"  v9 = fdiv.f80 v8, v2",
	"  v10 = fneg.f80 v9",
	"  v11 = fpext.f80.f64 v3",
	"  v12 = fadd.f80 v10, v11",
	"  v13 = sitofp.f80.i32 v4",
	"  v14 = sitofp.f80.i64 v5",
	"  v15 = uitofp.f80.i64 v5",
	"  v16 = uitofp.f80.i32 v4",
	"  v17 = fadd.f80 v12, v13",
	"  v18 = fadd.f80 v17, v14",
	"  v19 = fadd.f80 v18, v15",
	"  v20 = fadd.f80 v19, v16",
	"  v21 = fptosi.i32.f80 v20",
	"  v22 = fptosi.i64.f80 v20",
	"  v23 = fptoui.i64.f80 v20",
	"  v24 = fptoui.i32.f80 v20",
	"  v25 = fptrunc.f64.f80 v20",
	"  v26 = fptrunc.f32.f80 v20",
	"  v27 = fpext.f64.f32 v26",
	"  v28 = fadd.f64 v25, v27",
	"  v29 = fpext.f80.f64 v28",
	"  v30 = sext.i64.i32 v21",
	"  v31 = zext.i64.i32 v24",
	"  v32 = add.i64 v30, v22",
	"  v33 = add.i64 v32, v23",
	"  v34 = add.i64 v33, v31",
	"  v35 = sitofp.f80.i64 v34",
	"  v36 = fadd.f80 v29, v35",
	"  v37 = const.f80 0x3fff:0x8000000000000000",
	"  v38 = fadd.f80 v36, v37",
	"  v39 = load.f80 [$ld+0] align 16",
	"  v40 = fadd.f80 v38, v39",
	"  store.f80 [$ld+0], v40 align 16",
	"  ret v40",
	"}",
	"func $x87_cmp global (f80 v1, f80 v2) -> i32 {",
	"b0:",
	"  v3 = fcmp.feq.f80 v1, v2",
	"  v4 = fcmp.fne.f80 v1, v2",
	"  v5 = fcmp.flt.f80 v1, v2",
	"  v6 = fcmp.fle.f80 v1, v2",
	"  v7 = fcmp.fgt.f80 v1, v2",
	"  v8 = fcmp.fge.f80 v1, v2",
	"  v9 = add.i32 v3, v4",
	"  v10 = add.i32 v9, v5",
	"  v11 = add.i32 v10, v6",
	"  v12 = add.i32 v11, v7",
	"  v13 = add.i32 v12, v8",
	"  v14 = fcmp.flt.f80 v1, v2",
	"  cbr v14, b1, b2",
	"b1:",
	"  ret v13",
	"b2:",
	"  v15 = add.i32 v13, 100",
	"  ret v15",
	"}",
	"func $x87_call global (f80 v1) -> f80 {",
	"b0:",
	"  v3 = const.f64 0x3ff0000000000000",
	"  v2 = call.f80 $x87_ops(f80 v1, f80 v1, f64 v3, i32 3, i64 4)",
	"  ret v2",
	"}",
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const module_switch[] = {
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
	NULL
};

/* The IR text of one module, a line per string. */
static const char *const module_misc[] = {
	"agg A0 size 16 align 8 leaves 0:i64 8:i64",
	"declare func $use",
	"func $alloca_fn global (i64 v1, i32 v2) -> i64 {",
	"b0:",
	"  v3 = alloca v1 align 16",
	"  v4 = alloca 24 align 8",
	"  v5 = alloca 100 align 16",
	"  store.i64 [v3+0], 77 align 8",
	"  store.i64 [v4+8], v1 align 8",
	"  store.i8 [v5+99], 5 align 1",
	"  v6 = load.i64 [v3+0] align 8",
	"  v7 = load.i64 [v4+8] align 8",
	"  v8 = load.i8 [v5+99] align 1",
	"  v9 = zext.i64.i8 v8",
	"  v10 = add.i64 v6, v7",
	"  v11 = add.i64 v10, v9",
	"  v12 = and.i64 v3, 15",
	"  v13 = and.i64 v5, 15",
	"  v14 = add.i64 v11, v12",
	"  v15 = add.i64 v14, v13",
	"  v16 = call.i64 $use(i64 v3, i64 v4)",
	"  v17 = add.i64 v15, v16",
	"  ret v17",
	"}",
	"func $use global (i64 v1, i64 v2) -> i64 {",
	"b0:",
	"  v3 = sub.i64 v2, v1",
	"  ret v3",
	"}",
	"func $va_sum global (i32 v1, ...) -> i64 {",
	"  slot s0 size 24 align 8 taken \"ap\"",
	"  slot s1 size 24 align 8 taken \"ap2\"",
	"  slot s2 size 16 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = slotaddr s1",
	"  v4 = slotaddr s2",
	"  vastart [v2]",
	"  v5 = vaarg.i32 [v2]",
	"  v6 = vaarg.i64 [v2]",
	"  v7 = vaarg.f64 [v2]",
	"  vaarg.blk A0 [v2], [v4]",
	"  vacopy [v3], [v2]",
	"  v8 = vaarg.i64 [v3]",
	"  vaend [v3]",
	"  vaend [v2]",
	"  v9 = sext.i64.i32 v5",
	"  v10 = add.i64 v9, v6",
	"  v11 = fptosi.i64.f64 v7",
	"  v12 = add.i64 v10, v11",
	"  v13 = load.i64 [v4+8] align 8",
	"  v14 = add.i64 v12, v13",
	"  v15 = add.i64 v14, v8",
	"  ret v15",
	"}",
	"func $va_call global (i32 v1) -> i64 {",
	"b0:",
	"  v3 = const.f64 0x4008000000000000",
	"  v2 = call.i64 $va_sum(i32 v1, i32 1, i64 2, f64 v3, i64 4) fixed 1 variadic",
	"  ret v2",
	"}",
	NULL
};

/*
 * One IR module taken through the whole pipeline: its parsed form, the
 * assembly text and the object.
 */
struct pipeline {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf text;
	struct zc_obj obj;
	int has_module;
	int has_object;
};

/*
 * A module of the corpus: its name, its text and whether its code holds jump
 * tables (data inside the text, which the decoder cannot read as code).
 */
struct corpus_entry {
	const char *name;
	const char *const *lines;
	int has_jump_table;
};

/*
 * The modules of the corpus.  Together they use every IR operation of the C
 * language of the first standard that the code generator lowers.
 */
static const struct corpus_entry corpus[] = {
	{ "integer", module_integer, 0 },
	{ "memory", module_memory, 0 },
	{ "sse", module_sse, 0 },
	{ "x87", module_x87, 0 },
	{ "switch", module_switch, 1 },
	{ "misc", module_misc, 0 }
};

/*
 * What the decoder found at each byte of the text: the length of the
 * instruction that starts there (0 when none does) and what kind it is.
 */
#define KIND_DIRECT_BRANCH	1U	/* a call or jump with a 32-bit displacement */
#define KIND_RIP_RELATIVE	2U	/* an operand relative to the instruction pointer */
#define KIND_RET		4U

/* The prologue every function starts with: push %rbp; mov %rsp, %rbp. */
static const unsigned char prologue[] = { 0x55, 0x48, 0x89, 0xE5 };

/* The names of the MIR opcodes, indexed by the opcode, for the messages. */
static const char *const opcode_names[X64_OP_LIMIT] = {
	"?",
	"MOV", "MOVABS", "MOVSX", "MOVZX", "ZEXT32", "ZERO", "LEA",
	"ADD", "SUB", "AND", "OR", "XOR", "CMP", "TEST",
	"IMUL2", "IMUL3", "NEG", "NOT", "SHL", "SHR", "SAR",
	"CQTO", "CLTD", "IDIV", "DIV", "SETCC",
	"JCC", "JMP", "JMP_TABLE", "JT_TARGET", "CALL", "RET",
	"PUSH", "POP", "ALLOCA_ADDR",
	"MOVSS", "MOVSD", "MOVAPS", "MOVQ_TO_GPR", "MOVQ_TO_XMM",
	"ADDSS", "ADDSD", "SUBSS", "SUBSD", "MULSS", "MULSD", "DIVSS", "DIVSD",
	"UCOMISS", "UCOMISD", "XMM_ZERO",
	"CVTSI2SS", "CVTSI2SD", "CVTTSS2SI", "CVTTSD2SI", "CVTSS2SD", "CVTSD2SS",
	"FLD", "FSTP", "FILD", "FISTP", "FARITH", "FCHS", "FUCOMIP", "FPOP",
	"FNSTCW", "FLDCW",
	"XCHG", "LOCK_XADD", "LOCK_CMPXCHG", "LOCK_ADD", "LOCK_AND", "LOCK_OR", "LOCK_XOR",
	"MFENCE", "TLS_GD", "FS_BASE", "ASM", "UD2", "MUL1", "IMUL1", "ROL"
};

/*
 * The forms the selection of the first standard's code never makes: the
 * atomic operations and the thread-local access of the later standards, which
 * the selection leaves to a lowering that is not written yet.
 */
static const unsigned excluded_forms[] = {
	X64_XCHG, X64_LOCK_XADD, X64_LOCK_CMPXCHG, X64_LOCK_ADD, X64_LOCK_AND, X64_LOCK_OR, X64_LOCK_XOR,
	X64_MFENCE, X64_FS_BASE, X64_TLS_GD, X64_ASM, X64_UD2, X64_MUL1, X64_IMUL1, X64_ROL
};

/*
 * Which opcodes the machine code showed, once after the selection and once
 * after the frame was laid out.  They live for the run of one test.
 */
static unsigned char seen_after_lowering[X64_OP_LIMIT];
static unsigned char seen_after_frame[X64_OP_LIMIT];

/* Joins the lines of a module into one text. */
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

/* Parses, compiles and assembles a module; each step is checked. */
static void
pipeline_open(
	struct pipeline *pipeline,
	const char *const *lines,
	int optimize)
{
	struct zc_buf source;
	int status;

	/* Starts with nothing built, and diagnostics that go to the error output. */
	memset(pipeline, 0, sizeof(*pipeline));
	zc_diag_init(&pipeline->diag, "test_as_pipeline", stderr);
	zc_buf_init(&pipeline->text);
	zc_obj_init(&pipeline->obj, &zc_target_x86_64);
	ir_module_init(&pipeline->module, &zc_target_x86_64, &pipeline->diag);
	pipeline->has_module = 1;

	/* Reads the IR text. */
	zc_buf_init(&source);
	join_lines(&source, lines);
	status = ir_parse((const char *)source.data, source.length, "module.ir", &pipeline->module);
	zc_buf_free(&source);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The module must satisfy the rules of the IR. */
	status = ir_verify(&pipeline->module, &pipeline->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* Compiles it to assembly text. */
	status = cg_compile(&pipeline->module, optimize, &pipeline->text, &pipeline->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* Assembles the text; neither the status nor the diagnostics may show an error. */
	status = as_assemble("module.s", (const char *)pipeline->text.data, pipeline->text.length, &zc_target_x86_64, &pipeline->obj, &pipeline->diag);
	CHECK_I64(status, 0);
	CHECK_U64(pipeline->diag.error_count, 0);
	if (status == 0)
		pipeline->has_object = 1;
}

/* Frees what a pipeline holds. */
static void
pipeline_close(
	struct pipeline *pipeline)
{
	zc_obj_free(&pipeline->obj);
	zc_buf_free(&pipeline->text);
	if (pipeline->has_module)
		ir_module_free(&pipeline->module);
}

/*
 * Decodes the whole text section into instructions: fills the length and
 * kind of each instruction start and checks that the instructions fill the
 * section exactly.  Returns 0, or -1 when something does not decode.
 */
static int
decode_text(
	const struct zc_obj_section *text,
	unsigned char *length_at,
	unsigned char *kind_at)
{
	struct x64dec_inst inst;
	size_t offset;
	unsigned operand;
	unsigned kind;
	int status;

	/* One instruction after the other until the section ends. */
	offset = 0;
	while (offset < text->data.length) {
		status = x64dec_decode(text->data.data + offset, text->data.length - offset, &inst);
		CHECK_I64(status, 0);
		if (status != 0 || inst.length == 0)
			return -1;

		length_at[offset] = (unsigned char)inst.length;

		/* A direct call or jump has a displacement the linker or the assembler fills. */
		kind = 0;
		if (inst.operand_count == 1 && inst.op[0].kind == X64_OPD_TARGET && !inst.op[0].indirect)
			kind |= KIND_DIRECT_BRANCH;

		/* A memory operand based on the instruction pointer is relative to the end of the instruction. */
		for (operand = 0;
		     operand < inst.operand_count;
		     operand++) {
			if (inst.op[operand].kind == X64_OPD_MEM && inst.op[operand].base == X64_RIP)
				kind |= KIND_RIP_RELATIVE;
		}

		if (strcmp(inst.mnemonic, "ret") == 0)
			kind |= KIND_RET;

		kind_at[offset] = (unsigned char)kind;
		offset += inst.length;
	}

	/* The instructions end exactly where the section ends. */
	CHECK_U64(offset, text->data.length);
	return 0;
}

/*
 * Checks the relocations of the text section against the instructions: a
 * PC-relative relocation sits inside one instruction and its addend is minus
 * the distance from the relocated field to the end of the instruction (the
 * instruction pointer is the end, apart from an offset into a data symbol), and
 * only a call or jump takes a procedure-linkage relocation.
 */
static void
check_text_relocations(
	const struct zc_obj_section *text,
	const unsigned char *length_at,
	const unsigned char *kind_at)
{
	const struct zc_obj_reloc *reloc;
	size_t index;
	size_t start;
	size_t end;
	size_t look;
	int found;
	static const unsigned char zero_field[4] = { 0, 0, 0, 0 };

	for (index = 0;
	     index < text->relocs.count;
	     index++) {
		reloc = zc_vec_at(&text->relocs, index);

		/* Only these types are made by position-independent code. */
		CHECK(reloc->type == ZC_R_X86_64_PC32 ||
		      reloc->type == ZC_R_X86_64_PLT32 ||
		      reloc->type == ZC_R_X86_64_GOTPCREL ||
		      reloc->type == ZC_R_X86_64_GOTPCRELX ||
		      reloc->type == ZC_R_X86_64_REX_GOTPCRELX);
		CHECK(reloc->offset + 4 <= text->data.length);
		if (reloc->offset + 4 > text->data.length)
			continue;

		/* The field is left zero for the linker. */
		CHECK_MEM(text->data.data + reloc->offset, zero_field, 4);

		/* Finds the instruction that holds the field: it starts at most 15 bytes before. */
		found = 0;
		start = 0;
		end = 0;
		for (look = 1;
		     look <= 15 && look <= reloc->offset;
		     look++) {
			if (length_at[reloc->offset - look] == 0)
				continue;

			start = reloc->offset - look;
			end = start + length_at[start];
			if (end >= reloc->offset + 4) {
				found = 1;
				break;
			}
		}

		CHECK(found);
		if (!found)
			continue;

		/* The addend is the offset into the symbol less the distance back from the end of the instruction to the field; a call and a slot of the table of addresses name the symbol itself, so for them the offset is 0. */
		if (reloc->type == ZC_R_X86_64_PC32) {
			CHECK(reloc->addend + (int64_t)(end - reloc->offset) >= -64);
			CHECK(reloc->addend + (int64_t)(end - reloc->offset) <= 64);
		} else {
			CHECK_I64(reloc->addend, -(int64_t)(end - reloc->offset));
		}

		/* A procedure-linkage relocation is a call or jump's displacement, which ends the instruction; the other types name a memory operand. */
		if (reloc->type == ZC_R_X86_64_PLT32) {
			CHECK((kind_at[start] & KIND_DIRECT_BRANCH) != 0);
			CHECK_U64(end, reloc->offset + 4);
		} else {
			CHECK((kind_at[start] & KIND_RIP_RELATIVE) != 0);
		}
	}
}

/*
 * Checks the symbols of the object against the symbols of the module: every
 * defined function and object is where and what the module says, every
 * referenced external name is undefined.
 */
static void
check_symbols(
	const struct pipeline *pipeline,
	uint32_t text_index,
	const unsigned char *length_at,
	int decoded)
{
	const struct ir_symbol *symbol;
	const struct zc_obj_symbol *entry;
	const struct zc_obj_section *section;
	const struct zc_obj_section *text;
	uint32_t symbol_number;
	uint32_t index;
	uint64_t last_end;
	unsigned expected_binding;

	text = zc_obj_section_at(&pipeline->obj, text_index);
	last_end = 0;
	for (symbol_number = 0;
	     symbol_number < ir_symbol_count(&pipeline->module);
	     symbol_number++) {
		symbol = ir_symbol_at(&pipeline->module, symbol_number);
		index = zc_obj_find_symbol(&pipeline->obj, symbol->name);

		/* A declaration may or may not be used; when it is in the object it is undefined. */
		if (!symbol->defined) {
			if (index == ZC_OBJ_NONE)
				continue;

			entry = zc_obj_symbol_at(&pipeline->obj, index);
			CHECK_U64(entry->section, ZC_OBJ_UNDEF);
			if (symbol->weak)
				CHECK_U64(entry->binding, ZC_STB_WEAK);
			else
				CHECK_U64(entry->binding, ZC_STB_GLOBAL);

			continue;
		}

		/* A discardable definition that nothing needed is not written. */
		if (index == ZC_OBJ_NONE) {
			CHECK(symbol->discardable);
			continue;
		}

		entry = zc_obj_symbol_at(&pipeline->obj, index);

		/* The binding follows the linkage and the weak mark. */
		expected_binding = ZC_STB_LOCAL;
		if (symbol->linkage == IR_LINK_EXTERNAL)
			expected_binding = ZC_STB_GLOBAL;

		if (symbol->weak)
			expected_binding = ZC_STB_WEAK;

		CHECK_U64(entry->binding, expected_binding);
		CHECK(entry->section != ZC_OBJ_UNDEF && entry->section < pipeline->obj.sections.count);
		if (entry->section == ZC_OBJ_UNDEF || entry->section >= pipeline->obj.sections.count)
			continue;

		if (symbol->kind == IR_SYM_FUNCTION) {
			/* A function is in the text, 16-byte aligned, in the order of the module, and its size covers its code. */
			CHECK_U64(entry->type, ZC_STT_FUNC);
			CHECK_U64(entry->section, text_index);
			CHECK_U64(entry->value % 16, 0);
			CHECK(entry->size > 0);
			CHECK(entry->value >= last_end);
			CHECK(entry->value + entry->size <= text->data.length);
			last_end = entry->value + entry->size;
			if (entry->value + entry->size > text->data.length || entry->size < sizeof(prologue) + 1)
				continue;

			/* The code starts with the frame prologue and ends with a return. */
			CHECK_MEM(text->data.data + entry->value, prologue, sizeof(prologue));
			if (decoded) {
				CHECK_U64(text->data.data[entry->value + entry->size - 1], 0xC3);
				CHECK(length_at[entry->value] != 0);
				CHECK(length_at[entry->value + entry->size - 1] != 0);
			}
		} else {
			/* An object is in a data section of the right kind, aligned, with the image of the module. */
			section = zc_obj_section_at(&pipeline->obj, entry->section);
			CHECK_U64(entry->type, ZC_STT_OBJECT);
			CHECK_U64(entry->size, symbol->size);
			CHECK(symbol->align > 0 && entry->value % symbol->align == 0);
			if (symbol->data->bytes.length == 0) {
				CHECK_U64(section->type, ZC_SHT_NOBITS);
			} else {
				CHECK_U64(section->type, ZC_SHT_PROGBITS);
				CHECK(entry->value + symbol->size <= section->data.length);
				if (entry->value + symbol->size <= section->data.length)
					CHECK_MEM(section->data.data + entry->value, symbol->data->bytes.data, symbol->size);
			}
		}
	}
}

/*
 * Checks the pointers in the data of the module: each is a 64-bit
 * relocation at its place, against the named symbol or against the section
 * of a local definition with the offset added.
 */
static void
check_data_relocations(
	const struct pipeline *pipeline)
{
	const struct ir_symbol *symbol;
	const struct ir_symbol *target;
	const struct ir_data_reloc *wanted;
	const struct zc_obj_symbol *entry;
	const struct zc_obj_symbol *target_entry;
	const struct zc_obj_symbol *named;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	uint32_t symbol_number;
	uint32_t index;
	uint32_t target_index;
	size_t number;
	size_t scan;
	int found;

	for (symbol_number = 0;
	     symbol_number < ir_symbol_count(&pipeline->module);
	     symbol_number++) {
		symbol = ir_symbol_at(&pipeline->module, symbol_number);
		if (!symbol->defined || symbol->kind != IR_SYM_OBJECT || symbol->data == NULL)
			continue;

		index = zc_obj_find_symbol(&pipeline->obj, symbol->name);
		if (index == ZC_OBJ_NONE)
			continue;

		entry = zc_obj_symbol_at(&pipeline->obj, index);
		section = zc_obj_section_at(&pipeline->obj, entry->section);
		for (number = 0;
		     number < symbol->data->relocs.count;
		     number++) {
			wanted = zc_vec_at(&symbol->data->relocs, number);
			target = ir_symbol_at(&pipeline->module, wanted->symbol);
			target_index = zc_obj_find_symbol(&pipeline->obj, target->name);
			CHECK(target_index != ZC_OBJ_NONE);
			if (target_index == ZC_OBJ_NONE)
				continue;

			target_entry = zc_obj_symbol_at(&pipeline->obj, target_index);

			/* Looks for the relocation at the pointer's place. */
			found = 0;
			for (scan = 0;
			     scan < section->relocs.count;
			     scan++) {
				reloc = zc_vec_at(&section->relocs, scan);
				if (reloc->offset != entry->value + wanted->offset)
					continue;

				found = 1;
				CHECK_U64(reloc->type, ZC_R_X86_64_64);
				named = zc_obj_symbol_at(&pipeline->obj, reloc->symbol);

				/* Either the symbol itself with the module's addend, or its section with the symbol's value added to the addend. */
				if (named->type == ZC_STT_SECTION) {
					CHECK_U64(named->section, target_entry->section);
					CHECK_I64(reloc->addend, wanted->addend + (int64_t)target_entry->value);
				} else {
					CHECK_STR(named->name, target->name);
					CHECK_I64(reloc->addend, wanted->addend);
				}
			}

			CHECK(found);
		}
	}
}

/* Checks one assembled module: the text, the symbols and the relocations. */
static void
check_object(
	const struct pipeline *pipeline,
	int has_jump_table)
{
	const struct zc_obj_section *text;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	unsigned char *length_at;
	unsigned char *kind_at;
	uint32_t text_index;
	uint32_t index;
	size_t number;
	int status;

	/* The code section exists, holds code, and is not empty. */
	text_index = zc_obj_find_section(&pipeline->obj, ".text");
	CHECK(text_index != ZC_OBJ_NONE);
	if (text_index == ZC_OBJ_NONE)
		return;

	text = zc_obj_section_at(&pipeline->obj, text_index);
	CHECK_U64(text->type, ZC_SHT_PROGBITS);
	CHECK_U64(text->flags & (ZC_SHF_ALLOC | ZC_SHF_EXECINSTR), ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	CHECK(text->data.length > 0);

	/* Decodes the code into whole instructions, unless data sits among them. */
	length_at = zc_xcalloc(text->data.length + 1, 1);
	kind_at = zc_xcalloc(text->data.length + 1, 1);
	status = -1;
	if (!has_jump_table) {
		status = decode_text(text, length_at, kind_at);
		if (status == 0)
			check_text_relocations(text, length_at, kind_at);
	}

	check_symbols(pipeline, text_index, length_at, status == 0);
	check_data_relocations(pipeline);

	/* Every relocation of another section is a 64-bit pointer. */
	for (index = 1;
	     index < pipeline->obj.sections.count;
	     index++) {
		if (index == text_index)
			continue;

		section = zc_obj_section_at(&pipeline->obj, index);
		for (number = 0;
		     number < section->relocs.count;
		     number++) {
			reloc = zc_vec_at(&section->relocs, number);
			CHECK_U64(reloc->type, ZC_R_X86_64_64);
		}
	}

	free(length_at);
	free(kind_at);
}

/* Checks ir modules: every module of the corpus goes through the pipeline without an error, at both levels, and the object is right. */
static void
test_pipeline_ir_modules(void)
{
	struct pipeline pipeline;
	unsigned entry;
	int optimize;

	for (entry = 0;
	     entry < sizeof(corpus) / sizeof(corpus[0]);
	     entry++) {
		for (optimize = 0;
		     optimize <= 1;
		     optimize++) {
			pipeline_open(&pipeline, corpus[entry].lines, optimize);
			if (pipeline.has_object)
				check_object(&pipeline, corpus[entry].has_jump_table);

			pipeline_close(&pipeline);
		}
	}
}

/* Records which opcodes a machine function holds into seen. */
static void
record_forms(
	const struct cg_func *func,
	unsigned char *seen)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	size_t block_number;
	size_t inst_number;

	for (block_number = 0;
	     block_number < func->blocks.count;
	     block_number++) {
		block = *(struct cg_block *const *)zc_vec_at(&func->blocks, block_number);
		for (inst_number = 0;
		     inst_number < block->insts.count;
		     inst_number++) {
			inst = zc_vec_at(&block->insts, inst_number);
			CHECK(inst->opcode > 0 && inst->opcode < X64_OP_LIMIT);
			if (inst->opcode > 0 && inst->opcode < X64_OP_LIMIT)
				seen[inst->opcode] = 1;
		}
	}
}

/* Takes every function of a module through selection, allocation and frame layout, recording the forms after the first and after the last. */
static void
collect_forms(
	const char *const *lines,
	int optimize)
{
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf source;
	struct zc_arena arena;
	struct cg_func machine;
	const struct ir_symbol *symbol;
	uint32_t symbol_number;
	int status;

	zc_diag_init(&diag, "test_as_pipeline", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	zc_buf_init(&source);
	join_lines(&source, lines);
	status = ir_parse((const char *)source.data, source.length, "module.ir", &module);
	zc_buf_free(&source);
	CHECK_I64(status, 0);
	if (status == 0) {
		for (symbol_number = 0;
		     symbol_number < ir_symbol_count(&module);
		     symbol_number++) {
			symbol = ir_symbol_at(&module, symbol_number);
			if (symbol->func == NULL)
				continue;

			zc_arena_init(&arena, 0);
			cg_func_init(&machine, &arena, symbol->name);
			status = x64_cg_target_ops.lower_function(&machine, &module, symbol->func, &diag);
			CHECK_I64(status, 0);
			if (status == 0) {
				record_forms(&machine, seen_after_lowering);
				cg_func_compute_cfg(&machine, &x64_cg_target_ops);
				status = cg_allocate(&machine, &x64_cg_target_ops, optimize, &diag);
				CHECK_I64(status, 0);
				if (status == 0) {
					x64_cg_target_ops.finish_frame(&machine);
					record_forms(&machine, seen_after_frame);
				}
			}

			cg_func_free(&machine);
			zc_arena_free(&arena);
		}
	}

	ir_module_free(&module);
}

/* Checks every mir form: each machine opcode the first standard's code can make shows up in the code of the corpus, in the stage where it belongs. */
static void
test_pipeline_every_mir_form(void)
{
	unsigned char excluded[X64_OP_LIMIT];
	unsigned entry;
	unsigned opcode;
	int optimize;

	memset(seen_after_lowering, 0, sizeof(seen_after_lowering));
	memset(seen_after_frame, 0, sizeof(seen_after_frame));
	memset(excluded, 0, sizeof(excluded));
	for (entry = 0;
	     entry < sizeof(excluded_forms) / sizeof(excluded_forms[0]);
	     entry++)
		excluded[excluded_forms[entry]] = 1;

	/* Takes every module through both allocation levels. */
	for (entry = 0;
	     entry < sizeof(corpus) / sizeof(corpus[0]);
	     entry++) {
		for (optimize = 0;
		     optimize <= 1;
		     optimize++)
			collect_forms(corpus[entry].lines, optimize);
	}

	for (opcode = 1;
	     opcode < X64_OP_LIMIT;
	     opcode++) {
		/* The excluded forms must not be made at all. */
		if (excluded[opcode]) {
			CHECK_U64(seen_after_lowering[opcode] | seen_after_frame[opcode], 0);
			continue;
		}

		/* Pushes and pops are written by the frame layout; the stack address of an alloca is turned into an address computation by it; every other form is in the code after selection, and stays. */
		if (opcode == X64_PUSH || opcode == X64_POP) {
			if (!seen_after_frame[opcode])
				printf("  no %s after the frame layout\n", opcode_names[opcode]);

			CHECK_U64(seen_after_lowering[opcode], 0);
			CHECK_U64(seen_after_frame[opcode], 1);
		} else if (opcode == X64_ALLOCA_ADDR) {
			if (!seen_after_lowering[opcode])
				printf("  no %s after the selection\n", opcode_names[opcode]);

			CHECK_U64(seen_after_lowering[opcode], 1);
			CHECK_U64(seen_after_frame[opcode], 0);
		} else {
			if (!seen_after_lowering[opcode] && !seen_after_frame[opcode])
				printf("  no %s in the code\n", opcode_names[opcode]);

			CHECK_U64(seen_after_lowering[opcode] | seen_after_frame[opcode], 1);
		}
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_pipeline_ir_modules();
	test_pipeline_every_mir_form();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_pipeline");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
