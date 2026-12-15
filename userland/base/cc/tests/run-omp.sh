#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the OpenMP conformance programs of tests/omp.
#
# usage: sh userland/base/cc/tests/run-omp.sh [-o OUTDIR] [NAME...]
#
# Each tests/omp/a_*.c and b_*.c (or each NAME) runs:
# 1. through omprun with OMP_NUM_THREADS 1, 2, 3 and 4, 20 times each, each
#    run under a time limit;
# 2. in the IR interpreter (ccrun -fopenmp) as a team of 1;
# 3. in the interpreter as a sequential team of 4, unless the program
#    defines OMPTEST_NO_SEQ.
# A program with an OMPTEST_CONTROL part is also built with
# -DOMPTEST_CONTROL and run with 4 threads up to 100 times until it fails;
# a control that never fails prints "NAME WARNING (control not seen)" and
# does not fail the run.  The interpreter runs pass a smaller
# -DOMPTEST_ITERATIONS.
# A run passes when the program exits 0; exit status 77 (OMPTEST_TODO)
# counts it as todo.  The programs under bench and hw are not run here.
# Each program prints NAME PASS, FAIL or TODO; the last line is
# "run-omp: PASS", "run-omp: TODO N" or "run-omp: FAIL N".
#

echo "run-omp: FAIL (not written yet)"
exit 1
