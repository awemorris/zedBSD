/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_FENV_H
#define LIBC_FENV_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int fexcept_t;

/*
 * The floating-point environment.
 *
 * On an architecture whose FPU is driven by this library the structure holds
 * the control and status words of the hardware, so a saved environment is
 * exactly what the hardware would be given back.  Every other architecture
 * keeps the exception flags and the rounding direction in software.  The
 * structure is eight bytes on every architecture.
 */
#if defined(__x86_64__)
#define __ZED_FENV_HARDWARE 1
typedef struct {
	unsigned short __control_word;
	unsigned short __status_word;
	unsigned int __mxcsr;
} fenv_t;
#elif defined(__aarch64__)
#define __ZED_FENV_HARDWARE 1
typedef struct {
	unsigned int __fpcr;
	unsigned int __fpsr;
} fenv_t;
#elif defined(__riscv) && defined(__riscv_xlen) && __riscv_xlen == 64
#define __ZED_FENV_HARDWARE 1
typedef struct {
	unsigned int __fcsr;
	unsigned int __reserved;
} fenv_t;
#else
typedef struct {
	unsigned int __exceptions;
	int __rounding;
} fenv_t;
#endif

#define FE_INVALID    0x01
#define FE_DIVBYZERO  0x02
#define FE_OVERFLOW   0x04
#define FE_UNDERFLOW  0x08
#define FE_INEXACT    0x10
#define FE_ALL_EXCEPT 0x1f

#define FE_TONEAREST 0
#ifdef __ZED_FENV_HARDWARE
/*
 * The directed rounding modes.  The values are the ones the decimal
 * conversion code uses for its rounding direction, so the two never need a
 * translation between them.
 */
#define FE_TOWARDZERO 1
#define FE_DOWNWARD   2
#define FE_UPWARD     3
#endif
#define FE_DFL_ENV ((const fenv_t *)-1)

int feclearexcept(int);
int fegetenv(fenv_t *);
int fegetexceptflag(fexcept_t *, int);
int fegetround(void);
int feholdexcept(fenv_t *);
int feraiseexcept(int);
int fesetenv(const fenv_t *);
int fesetexceptflag(const fexcept_t *, int);
int fesetround(int);
int fetestexcept(int);
int feupdateenv(const fenv_t *);

#ifdef __cplusplus
}
#endif

#endif
