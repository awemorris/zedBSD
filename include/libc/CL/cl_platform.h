/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL 3.0 scalar types and calling conventions for zedBSD.
 *
 * Numeric type widths follow the Khronos OpenCL 3.0 C specification.
 */

#ifndef CL_CL_PLATFORM_H_
#define CL_CL_PLATFORM_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CL_API_ENTRY
#define CL_API_CALL
#define CL_CALLBACK

/* OpenCL scalar types. */
typedef int8_t		cl_char;
typedef uint8_t		cl_uchar;
typedef int16_t		cl_short;
typedef uint16_t	cl_ushort;
typedef int32_t		cl_int;
typedef uint32_t	cl_uint;
typedef int64_t		cl_long;
typedef uint64_t	cl_ulong;
typedef uint16_t	cl_half;
typedef float		cl_float;
typedef double		cl_double;

#ifdef __cplusplus
}
#endif

#endif /* CL_CL_PLATFORM_H_ */
