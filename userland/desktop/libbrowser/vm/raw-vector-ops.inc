/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vector operations of WebAssembly's code units, one line each:
 *
 *	VM_RAW_VECTOR(code, NAME, "text", immediate, "takes", "gives", words, "operands")
 *
 * code is the number that follows the 0xfd prefix in a module; NAME the
 * operation (VM_RAW_<NAME>); text the specification's name; immediate the
 * kind of the module's immediate (WASM_IMMEDIATE_<immediate> of
 * wasm/validate.h); takes and gives the types of the instruction's operands
 * and results, one letter each, V standing for v128; words and operands are
 * those of vm/raw-ops.inc, which includes this file and reads only NAME,
 * words and operands.
 *
 * A v128 is two number registers, the low half in the first.
 */

VM_RAW_VECTOR(0x00, V128_LOAD, "v128.load", MEMORY4, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x01, V128_LOAD8X8_S, "v128.load8x8_s", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x02, V128_LOAD8X8_U, "v128.load8x8_u", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x03, V128_LOAD16X4_S, "v128.load16x4_s", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x04, V128_LOAD16X4_U, "v128.load16x4_u", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x05, V128_LOAD32X2_S, "v128.load32x2_s", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x06, V128_LOAD32X2_U, "v128.load32x2_u", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x07, V128_LOAD8_SPLAT, "v128.load8_splat", MEMORY0, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x08, V128_LOAD16_SPLAT, "v128.load16_splat", MEMORY1, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x09, V128_LOAD32_SPLAT, "v128.load32_splat", MEMORY2, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x0a, V128_LOAD64_SPLAT, "v128.load64_splat", MEMORY3, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x0b, V128_STORE, "v128.store", MEMORY4, "iV", "", 3, "- ry I")
VM_RAW_VECTOR(0x0c, V128_CONST, "v128.const", V128, "", "V", 5, "x I I I I")
VM_RAW_VECTOR(0x0d, I8X16_SHUFFLE, "i8x16.shuffle", SHUFFLE, "VV", "V", 6, "x yy I I I I")
VM_RAW_VECTOR(0x0e, I8X16_SWIZZLE, "i8x16.swizzle", NONE, "VV", "V", 2, "x yy")
VM_RAW_VECTOR(0x0f, I8X16_SPLAT, "i8x16.splat", NONE, "i", "V", 2, "x r-")
VM_RAW_VECTOR(0x10, I16X8_SPLAT, "i16x8.splat", NONE, "i", "V", 2, "x r-")
VM_RAW_VECTOR(0x11, I32X4_SPLAT, "i32x4.splat", NONE, "i", "V", 2, "x r-")
VM_RAW_VECTOR(0x12, I64X2_SPLAT, "i64x2.splat", NONE, "I", "V", 2, "x r-")
VM_RAW_VECTOR(0x13, F32X4_SPLAT, "f32x4.splat", NONE, "f", "V", 2, "x r-")
VM_RAW_VECTOR(0x14, F64X2_SPLAT, "f64x2.splat", NONE, "F", "V", 2, "x r-")
VM_RAW_VECTOR(0x15, I8X16_EXTRACT_LANE_S, "i8x16.extract_lane_s", LANE16, "V", "i", 3, "d y- I")
VM_RAW_VECTOR(0x16, I8X16_EXTRACT_LANE_U, "i8x16.extract_lane_u", LANE16, "V", "i", 3, "d y- I")
VM_RAW_VECTOR(0x17, I8X16_REPLACE_LANE, "i8x16.replace_lane", LANE16, "Vi", "V", 3, "x yr I")
VM_RAW_VECTOR(0x18, I16X8_EXTRACT_LANE_S, "i16x8.extract_lane_s", LANE8, "V", "i", 3, "d y- I")
VM_RAW_VECTOR(0x19, I16X8_EXTRACT_LANE_U, "i16x8.extract_lane_u", LANE8, "V", "i", 3, "d y- I")
VM_RAW_VECTOR(0x1a, I16X8_REPLACE_LANE, "i16x8.replace_lane", LANE8, "Vi", "V", 3, "x yr I")
VM_RAW_VECTOR(0x1b, I32X4_EXTRACT_LANE, "i32x4.extract_lane", LANE4, "V", "i", 3, "d y- I")
VM_RAW_VECTOR(0x1c, I32X4_REPLACE_LANE, "i32x4.replace_lane", LANE4, "Vi", "V", 3, "x yr I")
VM_RAW_VECTOR(0x1d, I64X2_EXTRACT_LANE, "i64x2.extract_lane", LANE2, "V", "I", 3, "d y- I")
VM_RAW_VECTOR(0x1e, I64X2_REPLACE_LANE, "i64x2.replace_lane", LANE2, "VI", "V", 3, "x yr I")
VM_RAW_VECTOR(0x1f, F32X4_EXTRACT_LANE, "f32x4.extract_lane", LANE4, "V", "f", 3, "d y- I")
VM_RAW_VECTOR(0x20, F32X4_REPLACE_LANE, "f32x4.replace_lane", LANE4, "Vf", "V", 3, "x yr I")
VM_RAW_VECTOR(0x21, F64X2_EXTRACT_LANE, "f64x2.extract_lane", LANE2, "V", "F", 3, "d y- I")
VM_RAW_VECTOR(0x22, F64X2_REPLACE_LANE, "f64x2.replace_lane", LANE2, "VF", "V", 3, "x yr I")
VM_RAW_VECTOR(0x4d, V128_NOT, "v128.not", NONE, "V", "V", 2, "x y-")
VM_RAW_VECTOR(0x4e, V128_AND, "v128.and", NONE, "VV", "V", 2, "x yy")
VM_RAW_VECTOR(0x4f, V128_ANDNOT, "v128.andnot", NONE, "VV", "V", 2, "x yy")
VM_RAW_VECTOR(0x50, V128_OR, "v128.or", NONE, "VV", "V", 2, "x yy")
VM_RAW_VECTOR(0x51, V128_XOR, "v128.xor", NONE, "VV", "V", 2, "x yy")
VM_RAW_VECTOR(0x52, V128_BITSELECT, "v128.bitselect", NONE, "VVV", "V", 3, "x yy y-")
VM_RAW_VECTOR(0x53, V128_ANY_TRUE, "v128.any_true", NONE, "V", "i", 2, "d y-")
VM_RAW_VECTOR(0x54, V128_LOAD8_LANE, "v128.load8_lane", MEMORY0_LANE, "iV", "V", 4, "x ry I I")
VM_RAW_VECTOR(0x55, V128_LOAD16_LANE, "v128.load16_lane", MEMORY1_LANE, "iV", "V", 4, "x ry I I")
VM_RAW_VECTOR(0x56, V128_LOAD32_LANE, "v128.load32_lane", MEMORY2_LANE, "iV", "V", 4, "x ry I I")
VM_RAW_VECTOR(0x57, V128_LOAD64_LANE, "v128.load64_lane", MEMORY3_LANE, "iV", "V", 4, "x ry I I")
VM_RAW_VECTOR(0x58, V128_STORE8_LANE, "v128.store8_lane", MEMORY0_LANE, "iV", "", 4, "- ry I I")
VM_RAW_VECTOR(0x59, V128_STORE16_LANE, "v128.store16_lane", MEMORY1_LANE, "iV", "", 4, "- ry I I")
VM_RAW_VECTOR(0x5a, V128_STORE32_LANE, "v128.store32_lane", MEMORY2_LANE, "iV", "", 4, "- ry I I")
VM_RAW_VECTOR(0x5b, V128_STORE64_LANE, "v128.store64_lane", MEMORY3_LANE, "iV", "", 4, "- ry I I")
VM_RAW_VECTOR(0x5c, V128_LOAD32_ZERO, "v128.load32_zero", MEMORY2, "i", "V", 3, "x r- I")
VM_RAW_VECTOR(0x5d, V128_LOAD64_ZERO, "v128.load64_zero", MEMORY3, "i", "V", 3, "x r- I")
