#!/usr/bin/python3
# Writes a C program of random functions of integers and floating point, for
# clang to make a WebAssembly module of: large frames, loops over random
# statements (arithmetic, comparisons, loads and stores at random places of a
# memory, conversions, shifts, divisions, switches and calls of an import).
# The same seed gives the same program.
#   random-c.py SEED FUNCTIONS OUT
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import random
import sys

TYPES = ['u', 'ull', 'double', 'float', 'int']
COMPARISONS = ['<', '>', '==', '!=', '<=', '>=']
PARAMETERS = ['a', 'b', 'c', 'd']

HEADER = '''#define X(n) __attribute__((export_name(n)))
typedef unsigned u;typedef unsigned long long ull;
extern __attribute__((import_module("e"),import_name("cb"))) u cb(u);
static unsigned char mem[70000]; static volatile double vd[64]; static volatile float vf[64];'''


def statement(rng, integer, real):
    """One random statement of the loop's body; integer and real name a random variable of their kind."""
    kind = rng.randrange(16)
    if kind == 0:
        return f' {integer()} = {integer()} {rng.choice("+-*^&|")} {integer()};'
    if kind == 1:
        return f' {real()} = {real()} {rng.choice("+-*/")} {real()};'
    if kind == 2:
        return f' if ({integer()} {rng.choice(COMPARISONS)} {integer()}) {integer()} += {integer()};'
    if kind == 3:
        return f' if ({real()} {rng.choice(COMPARISONS)} {real()}) {real()} -= {real()};'
    if kind == 4:
        stored = rng.choice(['u', 'ull', 'float', 'double', 'short', 'char'])
        return f' *({stored}*)(mem+(((u){integer()})&65535)) = {integer()};'
    if kind == 5:
        target = integer()
        loaded = rng.choice(['u', 'ull', 'short', 'signed char', 'unsigned char', 'unsigned short', 'int'])
        return f' {target} = *({loaded}*)(mem+(((u){integer()})&65535));'
    if kind == 6:
        return f' {real()} = (float)({integer()}&0xffff);'
    if kind == 7:
        target = integer()
        signed = rng.choice(['s', 'u'])
        return f' {target} = __builtin_wasm_trunc_saturate_{signed}_i32_f64({real()});'
    if kind == 8:
        return f' {integer()} = (ull){integer()} {rng.choice(["<<", ">>"])} ({integer()}&63);'
    if kind == 9:
        return f' {integer()} = {integer()} {rng.choice("/%")} ({integer()}|1);'
    if kind == 10:
        return f' {real()} = __builtin_sqrt(__builtin_fabs({real()}));'
    if kind == 11:
        return (f' switch ({integer()}&7) {{ case 0: {integer()}++; break; case 1: {integer()}--; '
                f'case 2: {integer()}^=5; break; case 5: {real()}+=1; break; default: {integer()}+=2; }}')
    if kind == 12:
        return f' {real()} = __builtin_floor({real()});'
    if kind == 13:
        return f' {integer()} = (short){integer()};'
    if kind == 14:
        return f' if (({integer()}&63)==7) {integer()} = cb({integer()});'
    return f' {integer()} = __builtin_popcountll({integer()}) + __builtin_ctzll({integer()}|256);'


def function(rng, number, lines):
    """One function g<number>: variables of every type, a loop of statements and a sum of the variables."""
    lines.append(f'X("g{number}") double g{number}(u a, ull b, double c, float d) {{')
    variables = rng.choice([8, 20, 60])
    for index in range(variables):
        kind = TYPES[index % 5]
        source = 'a'
        if kind in ('double', 'float') or index % 4 < 2:
            source = PARAMETERS[index % 4]
        lines.append(f' {kind} v{index}=({kind})({source})+{index};')
    integers = [k for k in range(variables) if k % 5 in (0, 1, 4)]
    reals = [k for k in range(variables) if k % 5 in (2, 3)]

    def integer():
        return f'v{rng.choice(integers)}'

    def real():
        return f'v{rng.choice(reals)}'

    lines.append(' for (u i=0;i<(a&31)+3;i++) {')
    for _ in range(rng.choice([10, 40, 120])):
        lines.append(statement(rng, integer, real))
    lines.append(' }')
    lines.append(' double r=0;')
    for index in range(variables):
        lines.append(f' r=r*1.25+(double)v{index}; if (r!=r) r={index};')
    lines.append(' return r; }')


seed = int(sys.argv[1])
count = int(sys.argv[2])
rng = random.Random(seed)
lines = [HEADER]
for number in range(count):
    function(rng, number, lines)
with open(sys.argv[3], 'w') as output:
    output.write('\n'.join(lines) + '\n')
