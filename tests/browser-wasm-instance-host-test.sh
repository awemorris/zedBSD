#!/bin/sh
# Checks WebAssembly's instances (libbrowser/wasm/instance.c, host.c and
# errors.c): the matching of imports, the order an instance is made in, its
# segments, start function and exports, the traps and errors, the functions of
# the embedder's, what instances share, how long they live, and each of the
# requests for memory failed once.  The modules are written here; the files of
# wasm/ are built again so that their requests for memory can be failed.  When
# clang has the wasm32 target, four functions of C are built for it and their
# answers compared with the same C built for the host.  It runs once as it is
# and once with the collector's tests of moving and of freeing bodies on.
# Last line: browser-wasm-instance-host-test: PASS or FAIL.
#   sh tests/browser-wasm-instance-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-${TMPDIR:-build/tmp}/browser-wasm-instance}
build=${MIKUSCAPE_LINUX_BUILD:-build/browser-linux}
library=$build/lib/libbrowser.so
directory=userland/desktop/libbrowser
name=browser-wasm-instance-host-test
mkdir -p "$out"
[ -f "$library" ] || { echo "$name: FAIL (no $library)"; exit 1; }
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }

link=$(make -s -f apps/browser/linux/Makefile MIKUSCAPE_LINUX_BUILD="$build" -n \
    -W "$build/obj/userland/desktop/libbrowser/vm/object.o" "$library" 2>/dev/null |
    grep -- '-soname,libbrowser.so ')
[ -n "$link" ] || { echo "$name: FAIL (no link command for $library)"; exit 1; }
objects=
libraries=
for word in $link; do
	case $word in
	*/libbrowser/wasm/*.o) ;;
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*) libraries="$libraries $word" ;;
	esac
done

cc=${CC:-cc}
flags="-std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags"
includes="-I. -Iapps/keiland/include -I$build/include -I$directory -I$out"

# The modules of the test, written from their instructions into a header.
/usr/bin/python3 -I - "$out/modules.h" <<'PY' || { echo "$name: FAIL (modules)"; exit 1; }
import sys

I32, I64, F32, F64, FUNCREF, EXTERNREF = 0x7f, 0x7e, 0x7d, 0x7c, 0x70, 0x6f
FUNC, TABLE, MEMORY, GLOBAL, TAG = 0, 1, 2, 3, 4

def u(value):
    result = bytearray()
    while True:
        byte = value & 0x7f
        value >>= 7
        if value == 0:
            result.append(byte)
            return bytes(result)
        result.append(byte | 0x80)

def s(value):
    result = bytearray()
    while True:
        byte = value & 0x7f
        value >>= 7
        if (value == 0 and not byte & 0x40) or (value == -1 and byte & 0x40):
            result.append(byte)
            return bytes(result)
        result.append(byte | 0x80)

def vec(items):
    return u(len(items)) + b"".join(items)

def string(text):
    return u(len(text)) + text.encode()

def limits(minimum, maximum=None):
    if maximum is None:
        return b"\x00" + u(minimum)
    return b"\x01" + u(minimum) + u(maximum)

def i32(value):
    return b"\x41" + s(value)

def get(index):
    return b"\x20" + u(index)

def call(index):
    return b"\x10" + u(index)

def misc(code, *operands):
    return b"\xfc" + u(code) + b"".join(u(o) for o in operands)

END = b"\x0b"

def const(value):
    return i32(value) + END

def active(offset, functions):
    return b"\x00" + const(offset) + vec([u(f) for f in functions])

def passive(functions):
    return b"\x01\x00" + vec([u(f) for f in functions])

def data(offset, payload):
    return b"\x00" + const(offset) + u(len(payload)) + payload

def data_passive(payload):
    return b"\x01" + u(len(payload)) + payload

def module(types=(), imports=(), funcs=(), tables=(), memory=None, globals_=(),
           exports=(), start=None, elements=(), datas=(), data_count=False, tags=()):
    sections = []
    def section(number, payload):
        sections.append(bytes([number]) + u(len(payload)) + payload)
    types = list(types)
    if types:
        section(1, vec([b"\x60" + vec([bytes([t]) for t in p]) + vec([bytes([t]) for t in r]) for p, r in types]))
    if imports:
        entries = []
        for where, what, kind, described in imports:
            if kind == FUNC:
                detail = u(described)
            elif kind == TABLE:
                detail = bytes([described[0]]) + limits(*described[1:])
            elif kind == MEMORY:
                detail = limits(*described)
            elif kind == TAG:
                detail = b"\x00" + u(described)
            else:
                detail = bytes([described[0], described[1]])
            entries.append(string(where) + string(what) + bytes([kind]) + detail)
        section(2, vec(entries))
    if funcs:
        section(3, vec([u(f[0]) for f in funcs]))
    if tables:
        section(4, vec([bytes([t[0]]) + limits(*t[1:]) for t in tables]))
    if memory is not None:
        section(5, vec([limits(*memory)]))
    if tags:
        section(13, vec([b"\x00" + u(t) for t in tags]))
    if globals_:
        section(6, vec([bytes([kind, changes]) + init for kind, changes, init in globals_]))
    if exports:
        section(7, vec([string(n) + bytes([kind]) + u(index) for n, kind, index in exports]))
    if start is not None:
        section(8, u(start))
    if elements:
        section(9, vec(list(elements)))
    if data_count:
        section(12, u(len(datas)))
    if funcs:
        bodies = []
        for f in funcs:
            declared = f[2] if len(f) > 2 else ()
            body = vec([u(count) + bytes([kind]) for count, kind in declared]) + f[1] + END
            bodies.append(u(len(body)) + body)
        section(10, vec(bodies))
    if datas:
        section(11, vec(list(datas)))
    return b"\x00asm\x01\x00\x00\x00" + b"".join(sections)

modules = {}

# The example: a function of the embedder's and a data segment.
modules["basic"] = module(
    types=[([I32], []), ([], [I32]), ([I32], [])],
    imports=[("m", "print", FUNC, 0)],
    memory=(1,),
    funcs=[(1, i32(1) + b"\x2d\x00\x00"), (2, get(0) + call(0))],
    exports=[("f", FUNC, 1), ("g", FUNC, 2), ("mem", MEMORY, 0)],
    datas=[data(0, b"ab")])

# Every trap, and every instruction of the host's.
T_VOID_I32, T_I32_I32, T_I32X2, T_I32X2_I32, T_F32_I32, T_I32_VOID, T_VOID, T_I32X3 = range(8)
traps = [
    ("seven", T_VOID_I32, i32(7)),
    ("unreachable", T_VOID, b"\x00"),
    ("load", T_I32_I32, get(0) + b"\x28\x02\x00"),
    ("store", T_I32X2, get(0) + get(1) + b"\x36\x02\x00"),
    ("div", T_I32X2_I32, get(0) + get(1) + b"\x6d"),
    ("rem", T_I32X2_I32, get(0) + get(1) + b"\x6f"),
    ("trunc", T_F32_I32, get(0) + b"\xa8"),
    ("icall", T_I32_I32, get(0) + b"\x11" + u(T_VOID_I32) + u(0)),
    ("icall_wrong", T_I32_VOID, i32(0) + get(0) + b"\x11" + u(T_I32_VOID) + u(0)),
    ("table_set", T_I32_VOID, get(0) + b"\xd0\x70" + b"\x26\x00"),
    ("table_null", T_I32_I32, get(0) + b"\x25\x00" + b"\xd1"),
    ("table_fill", T_I32X2, get(0) + b"\xd0\x70" + get(1) + misc(0x11, 0)),
    ("table_copy", T_I32X3, get(0) + get(1) + get(2) + misc(0x0e, 0, 0)),
    ("table_init", T_I32X3, get(0) + get(1) + get(2) + misc(0x0c, 1, 0)),
    ("elem_drop", T_VOID, misc(0x0d, 1)),
    ("mem_init", T_I32X3, get(0) + get(1) + get(2) + misc(0x08, 0, 0)),
    ("data_drop", T_VOID, misc(0x09, 0)),
    ("mem_copy", T_I32X3, get(0) + get(1) + get(2) + misc(0x0a, 0, 0)),
    ("mem_fill", T_I32X3, get(0) + get(1) + get(2) + misc(0x0b, 0)),
    ("byte", T_I32_I32, get(0) + b"\x2d\x00\x00"),
    ("table_grow", T_I32_I32, b"\xd0\x70" + get(0) + misc(0x0f, 0)),
    ("table_size", T_VOID_I32, misc(0x10, 0)),
    ("grow", T_I32_I32, get(0) + b"\x40\x00"),
    ("size", T_VOID_I32, b"\x3f\x00"),
]
modules["traps"] = module(
    types=[([], [I32]), ([I32], [I32]), ([I32, I32], []), ([I32, I32], [I32]), ([F32], [I32]),
           ([I32], []), ([], []), ([I32, I32, I32], [])],
    funcs=[(t, body) for _, t, body in traps],
    tables=[(FUNCREF, 10, 100)],
    memory=(1,),
    exports=[(n, FUNC, i) for i, (n, _, _) in enumerate(traps)],
    elements=[active(0, [0]), passive([0, 0])],
    datas=[data_passive(b"abcd")],
    data_count=True)

# Imports to be matched.
modules["need_func"] = module(types=[([I32], [])], imports=[("m", "f", FUNC, 0)])
modules["need_table"] = module(imports=[("m", "t", TABLE, (FUNCREF, 5))])
modules["need_table_max"] = module(imports=[("m", "t", TABLE, (FUNCREF, 1, 2))])
modules["need_memory"] = module(imports=[("m", "mem", MEMORY, (5,))])
modules["need_memory_max"] = module(imports=[("m", "mem", MEMORY, (1, 2))])
modules["need_global"] = module(imports=[("m", "g", GLOBAL, (I32, 0))])
modules["nothing_written"] = module(
    types=[([], [I32])],
    imports=[("m", "mem", MEMORY, (1,)), ("m", "t", TABLE, (FUNCREF, 1)), ("m", "g", GLOBAL, (I32, 0))],
    funcs=[(0, i32(1))],
    elements=[active(0, [0])],
    datas=[data(0, b"xy")])

# Segments past the end.
IMPORT_TABLE4 = ("m", "t", TABLE, (FUNCREF, 4))
IMPORT_MEMORY = ("m", "mem", MEMORY, (1,))
modules["bad_elements"] = module(
    types=[([], [I32])], imports=[IMPORT_TABLE4, IMPORT_MEMORY], funcs=[(0, i32(11))],
    elements=[active(0, [0]), active(4, [0])], datas=[data(0, b"ab")])
modules["bad_data"] = module(
    types=[([], [I32])], imports=[IMPORT_MEMORY], funcs=[(0, i32(11))],
    datas=[data(65536, b"cd")])
modules["bad_data_later"] = module(
    types=[([], [I32])], imports=[IMPORT_TABLE4, IMPORT_MEMORY], funcs=[(0, i32(11))],
    elements=[active(0, [0])], datas=[data(0, b"ab"), data(65536, b"cd")])

# A start function that traps after the elements were written, and one that runs.
modules["start_trap"] = module(
    types=[([], [I32]), ([], [])], imports=[IMPORT_TABLE4], funcs=[(0, i32(13)), (1, b"\x00")],
    start=1, elements=[active(0, [0])])
modules["start_runs"] = module(
    types=[([], []), ([], [I32])],
    funcs=[(0, b"\x23\x00" + i32(1) + b"\x6a\x24\x00"), (1, b"\x23\x00")],
    globals_=[(I32, 1, const(40))], start=0, exports=[("count", FUNC, 1)])

# One value for each function, wherever it is seen.
modules["values"] = module(
    types=[([], [I32]), ([], [FUNCREF])],
    funcs=[(0, i32(5)), (1, b"\xd2\x00")],
    tables=[(FUNCREF, 1)],
    exports=[("a", FUNC, 0), ("ref", FUNC, 1), ("t", TABLE, 0)],
    elements=[active(0, [0])])
modules["take_func"] = module(
    types=[([], [I32])], imports=[("m", "f", FUNC, 0)], funcs=[(0, call(0))],
    exports=[("f", FUNC, 0), ("call", FUNC, 1)])

# Functions of the embedder's.
modules["host"] = module(
    types=[([I32, I64], [I64, I32]), ([EXTERNREF], [EXTERNREF]), ([], [FUNCREF]), ([], [I32])],
    imports=[("m", "swap", FUNC, 0), ("m", "extern", FUNC, 1), ("m", "func", FUNC, 2), ("m", "nine", FUNC, 3)],
    funcs=[(0, get(0) + get(1) + call(0)), (1, get(0) + call(1)), (2, call(2)),
           (3, i32(0) + b"\x11" + u(3) + u(0))],
    tables=[(FUNCREF, 1)],
    exports=[("swap", FUNC, 4), ("extern", FUNC, 5), ("func", FUNC, 6)] + [("icall", FUNC, 7)],
    elements=[active(0, [3])])
# A function too large for the loop beside one that is not.
modules["large"] = module(
    types=[([], [I32])],
    funcs=[(0, i32(0) * 16000 + b"\x1a" * 16000 + i32(1), ((50000, I32),)), (0, i32(3))],
    exports=[("big", FUNC, 0), ("small", FUNC, 1)])

# Two instances of one memory, table and global.
SHARED = [("m", "mem", MEMORY, (1, 10)), ("m", "t", TABLE, (FUNCREF, 2, 10)), ("m", "g", GLOBAL, (I32, 1))]
modules["share_a"] = module(
    types=[([I32, I32], []), ([], [I32]), ([], [])],
    imports=SHARED,
    funcs=[(1, i32(77)), (0, get(0) + get(1) + b"\x3a\x00\x00"), (1, i32(1) + b"\x40\x00"),
           (2, b"\x23\x00" + i32(1) + b"\x6a\x24\x00"), (2, i32(0) + b"\xd2\x00\x26\x00"),
           (2, b"\xd0\x70" + i32(1) + misc(0x0f, 0) + b"\x1a")],
    exports=[("seven", FUNC, 0), ("write", FUNC, 1), ("grow", FUNC, 2), ("bump", FUNC, 3), ("put", FUNC, 4),
             ("table_grow", FUNC, 5)])
modules["share_b"] = module(
    types=[([I32], [I32]), ([], [I32])],
    imports=SHARED + [("a", "grow", FUNC, 1)],
    funcs=[(0, get(0) + b"\x2d\x00\x00"), (1, call(0) + b"\x1a\x3f\x00"), (1, b"\x23\x00"),
           (0, get(0) + b"\x11\x01\x00"), (1, misc(0x10, 0))],
    exports=[("read", FUNC, 1), ("after_grow", FUNC, 2), ("global", FUNC, 3), ("icall", FUNC, 4),
             ("table_size", FUNC, 5)])

# Active segments are dropped once written.
modules["dropped"] = module(
    types=[([I32], [])],
    funcs=[(0, i32(0) + i32(0) + get(0) + misc(0x08, 0, 0)), (0, i32(0) + i32(0) + get(0) + misc(0x0c, 0, 0))],
    tables=[(FUNCREF, 4)], memory=(1,),
    exports=[("memory", FUNC, 0), ("table", FUNC, 1)],
    elements=[active(0, [0])], datas=[data(0, b"zz")], data_count=True)

# Constant expressions of globals and offsets.
modules["expressions"] = module(
    types=[([], [I32]), ([], [I64])],
    imports=[("m", "g", GLOBAL, (I32, 0))],
    funcs=[(0, b"\x23\x01"), (1, b"\x23\x02"), (0, i32(100) + b"\x2d\x00\x00"), (0, i32(2) + b"\x11\x00\x00")],
    tables=[(FUNCREF, 3)], memory=(1,),
    globals_=[(I32, 0, b"\x23\x00" + i32(5) + b"\x6a" + i32(3) + b"\x6c" + END),
              (I64, 0, b"\x42\x0a\x42\x03\x7d" + END)],
    exports=[("sum", FUNC, 0), ("long", FUNC, 1), ("at", FUNC, 2), ("third", FUNC, 3)],
    elements=[b"\x00" + b"\x23\x00" + i32(-98) + b"\x6a" + END + vec([u(0)])],
    datas=[b"\x00" + b"\x23\x00" + END + u(2) + b"q\x07"])

# For the failing of each request: one of everything.
modules["everything"] = module(
    types=[([], [I32]), ([], []), ([I32], [])],
    imports=[("m", "print", FUNC, 2)],
    funcs=[(0, i32(1)), (1, i32(4) + call(0)), (0, b"\xd2\x01" + b"\x1a" + i32(2))],
    tables=[(FUNCREF, 3, 5)], memory=(1, 2),
    globals_=[(I32, 1, const(3)), (FUNCREF, 0, b"\xd2\x01" + END), (EXTERNREF, 1, b"\xd0\x6f" + END)],
    exports=[("f", FUNC, 1), ("t", TABLE, 0), ("m", MEMORY, 0), ("g", GLOBAL, 0), ("h", FUNC, 3), ("tag", TAG, 0)],
    tags=[2],
    start=2, elements=[active(0, [1, 2]), passive([1])],
    datas=[data(0, b"hello"), data_passive(b"world")], data_count=True)

# A cycle: a table holds a function of the instance that imports it.
modules["cycle_a"] = module(
    types=[([], [I32])], funcs=[(0, i32(1))], tables=[(FUNCREF, 2)],
    exports=[("t", TABLE, 0), ("one", FUNC, 0)], elements=[active(0, [0])])
modules["cycle_b"] = module(
    types=[([], [I32])], imports=[("a", "t", TABLE, (FUNCREF, 2))],
    funcs=[(0, i32(1) + b"\x11\x00\x00"), (0, i32(2))],
    exports=[("first", FUNC, 0)], elements=[active(1, [1])])

# Tags: of two of one type, of nothing and of a thousand mixed parameters.
T_MIXED = [I32, EXTERNREF, F64]
modules["tags"] = module(
    types=[([], []), (T_MIXED, []), ([I32, EXTERNREF] * 500, [])],
    tags=[1, 1, 0, 2],
    exports=[("a", TAG, 0), ("b", TAG, 1), ("e", TAG, 2), ("w", TAG, 3), ("a2", TAG, 0)])
modules["need_tag"] = module(types=[(T_MIXED, [])], imports=[("m", "t", TAG, 0)], exports=[("t", TAG, 0)])
modules["need_tag_extern"] = module(types=[([EXTERNREF], [])], imports=[("m", "t", TAG, 0)])
modules["need_tag_funcref"] = module(types=[([FUNCREF], [])], imports=[("m", "t", TAG, 0)])

with open(sys.argv[1], "w") as header:
    for key, value in sorted(modules.items()):
        header.write("static const unsigned char module_%s[] = {\n" % key)
        for start in range(0, len(value), 16):
            header.write("\t" + " ".join("0x%02x," % b for b in value[start:start + 16]) + "\n")
        header.write("};\n\n")
PY

# The C of the real programs, built for wasm32 and for the host.
cat >"$out/guest.c" <<'GUEST'
typedef unsigned int u32;

static int items[4096];
static unsigned char message[512];
static float left[64][64];
static float right[64][64];
static float product[64][64];

static u32 guest_random(u32 *state)
{
	*state = *state * 1103515245U + 12345U;
	return *state >> 8;
}

/* An insertion sort of a few thousand numbers, then a sum of where they ended. */
int guest_sort(int seed)
{
	u32 state = (u32)seed;
	u32 sum = 0U;
	int i;
	int j;
	int held;

	for (i = 0; i < 4096; i++)
		items[i] = (int)(guest_random(&state) % 100000U);
	for (i = 1; i < 4096; i++) {
		held = items[i];
		for (j = i; j > 0 && items[j - 1] > held; j--)
			items[j] = items[j - 1];
		items[j] = held;
	}
	for (i = 0; i < 4096; i++)
		sum = sum * 31U + (u32)items[i];
	return (int)sum;
}

static u32 rotate(u32 value, int by)
{
	return (value >> by) | (value << (32 - by));
}

/* SHA-256 of n bytes, n below 448, and the first word of the digest xored with the last. */
int guest_sha256(int n)
{
	static const u32 k[64] = {
		0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
		0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
		0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
		0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
		0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
		0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
		0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
		0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
	};
	u32 h[8] = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU, 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
	u32 w[64];
	u32 v[8];
	u32 t1;
	u32 t2;
	int blocks;
	int block;
	int i;

	blocks = (n + 9 + 63) / 64;
	for (i = 0; i < 512; i++)
		message[i] = 0;
	for (i = 0; i < n; i++)
		message[i] = (unsigned char)(i * 7 + 3);
	message[n] = 0x80;
	message[blocks * 64 - 2] = (unsigned char)((n * 8) >> 8);
	message[blocks * 64 - 1] = (unsigned char)(n * 8);

	for (block = 0; block < blocks; block++) {
		for (i = 0; i < 16; i++)
			w[i] = ((u32)message[block * 64 + i * 4] << 24) | ((u32)message[block * 64 + i * 4 + 1] << 16) |
			    ((u32)message[block * 64 + i * 4 + 2] << 8) | (u32)message[block * 64 + i * 4 + 3];
		for (i = 16; i < 64; i++)
			w[i] = w[i - 16] + (rotate(w[i - 15], 7) ^ rotate(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
			    (rotate(w[i - 2], 17) ^ rotate(w[i - 2], 19) ^ (w[i - 2] >> 10));
		for (i = 0; i < 8; i++)
			v[i] = h[i];
		for (i = 0; i < 64; i++) {
			t1 = v[7] + (rotate(v[4], 6) ^ rotate(v[4], 11) ^ rotate(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
			t2 = (rotate(v[0], 2) ^ rotate(v[0], 13) ^ rotate(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
			v[7] = v[6];
			v[6] = v[5];
			v[5] = v[4];
			v[4] = v[3] + t1;
			v[3] = v[2];
			v[2] = v[1];
			v[1] = v[0];
			v[0] = t1 + t2;
		}
		for (i = 0; i < 8; i++)
			h[i] += v[i];
	}
	return (int)(h[0] ^ h[7]);
}

static int up(const void *a, const void *b)
{
	return *(const int *)a - *(const int *)b;
}

static int down(const void *a, const void *b)
{
	return *(const int *)b - *(const int *)a;
}

typedef int (*compare_function)(const void *, const void *);

/* A quick sort that calls its comparison through a pointer. */
static void quick(int *first, int count, compare_function compare)
{
	int pivot;
	int i;
	int last;
	int held;

	if (count < 2)
		return;
	pivot = count / 2;
	held = first[0];
	first[0] = first[pivot];
	first[pivot] = held;
	last = 0;
	for (i = 1; i < count; i++) {
		if (compare(&first[i], &first[0]) < 0) {
			last++;
			held = first[last];
			first[last] = first[i];
			first[i] = held;
		}
	}
	held = first[0];
	first[0] = first[last];
	first[last] = held;
	quick(first, last, compare);
	quick(first + last + 1, count - last - 1, compare);
}

int guest_qsort(int seed)
{
	static const compare_function compares[2] = {up, down};
	u32 state = (u32)seed;
	u32 sum = 0U;
	int pass;
	int i;

	for (i = 0; i < 4096; i++)
		items[i] = (int)(guest_random(&state) % 1000000U);
	for (pass = 0; pass < 2; pass++) {
		quick(items, 4096, compares[(seed + pass) & 1]);
		for (i = 0; i < 4096; i++)
			sum = sum * 33U + (u32)items[i];
	}
	return (int)sum;
}

/* A product of two matrices of floats, and its trace. */
double guest_matrix(int n)
{
	double trace = 0.0;
	float sum;
	int i;
	int j;
	int k;

	for (i = 0; i < n; i++) {
		for (j = 0; j < n; j++) {
			left[i][j] = (float)(i + 2 * j) / (float)(n + 1);
			right[i][j] = (float)(3 * i - j) / (float)(n + 3);
		}
	}
	for (i = 0; i < n; i++) {
		for (j = 0; j < n; j++) {
			sum = 0.0f;
			for (k = 0; k < n; k++)
				sum += left[i][k] * right[k][j];
			product[i][j] = sum;
		}
	}
	for (i = 0; i < n; i++)
		trace += product[i][i];
	return trace;
}
GUEST
guest_flags=
guest_objects=
guest_module=
if command -v clang >/dev/null 2>&1 &&
    clang --target=wasm32 -O2 -nostdlib -fno-builtin -ffp-contract=off -Wl,--no-entry -Wl,--export-all \
        -o "$out/guest.wasm" "$out/guest.c" 2>"$out/clang.log"; then
	"$cc" -std=gnu17 -O2 -ffp-contract=off -c "$out/guest.c" -o "$out/guest.o" || { echo "$name: FAIL (build guest.c)"; exit 1; }
	guest_flags=-DTEST_GUEST
	guest_objects=$out/guest.o
	guest_module=$out/guest.wasm
else
	echo "SKIP real C (clang has no wasm32 target here)"
fi

# The engine is compiled with the test's allocator and address space, so that each request can be made to fail.
cat >"$out/wrap.h" <<'WRAP'
#include <stddef.h>
#include <stdlib.h>
#include "base/os-system.h"
void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);
void wasm_test_free(void *pointer);
int wasm_test_reserve(size_t size, void **memory);
int wasm_test_commit(void *memory, size_t offset, size_t size);
void wasm_test_release(void *memory, size_t size);
#define malloc(sz) wasm_test_malloc(sz)
#define calloc(n, sz) wasm_test_calloc((n), (sz))
#define realloc(p, sz) wasm_test_realloc((p), (sz))
#define free(p) wasm_test_free(p)
#define wb_os_reserve wasm_test_reserve
#define wb_os_commit wasm_test_commit
#define wb_os_release wasm_test_release
WRAP
for source in "$directory"/wasm/*.c; do
	object=$out/$(basename "$source" .c).o
	# shellcheck disable=SC2086
	"$cc" $flags $includes -include "$out/wrap.h" -c "$source" -o "$object" || {
		echo "$name: FAIL (build $source)"
		exit 1
	}
	objects="$objects $object"
done

# shellcheck disable=SC2086
"$cc" $flags $includes $guest_flags tests/browser-wasm-instance-host-test.c userland/tests/browser-threads/threads-posix.c \
    $objects $guest_objects $libraries -lpthread -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
timeout 600 "$out/test" $guest_module || { echo "$name: FAIL"; exit 1; }
VM_GC_MOVE=64 VM_GC_BODIES=1 timeout 1200 "$out/test" $guest_module || { echo "$name: FAIL (moving and freeing)"; exit 1; }
echo "$name: PASS"
