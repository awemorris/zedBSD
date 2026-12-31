#!/usr/bin/python3
# Writes random but valid WebAssembly modules of integers for the test of the
# machine code (tests/browser-wasm-jit-random-host-test.sh): a line for each,
# "<seed> <the module's bytes in hex>".  The same seed gives the same bytes.
#
# Each module has eight functions f0..f7 of up to four i32 or i64 parameters
# and one i32 or i64 result, a memory of one page (at most three) exported as
# "mem", three mutable globals (the fuel, an i32 and an i64), a table of eight
# items of which one is null, and the functions "reset" (the fuel to 20000),
# "fuel", "g0" and "g1".  Every function and every loop takes one of the fuel
# and traps when none is left, so every call ends.  No floating point.
#   wasm-jit-modules.py SEED COUNT OUT
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import random
import sys

I32, I64, FUNCREF, EXTERNREF = 0x7f, 0x7e, 0x70, 0x6f
FUNCTIONS = 8
FUEL = 20000
MAXIMUM_DEPTH = 5

# The constants at the edges of the widths, the shifts and the memory.
EDGES = [0, 1, -1, 31, 32, 33, 63, 64, 0x7fffffff, 0x80000000, 0xffff, 0x10000,
         0x7fffffffffffffff, -0x8000000000000000]

# The offsets past the memory, and the ones near the start of it.
FAR_OFFSETS = [0x7fffffff, 0x80000000, 0xffffffff]

# The opcodes by the type of their two operands and their result.
BINARY32 = [0x6a, 0x6b, 0x6c, 0x6d, 0x6e, 0x6f, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78]
COMPARE32 = [0x46, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f]
BINARY64 = [0x7c, 0x7d, 0x7e, 0x7f, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a]
COMPARE64 = [0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a]
DIVIDES = {0x6d, 0x6e, 0x6f, 0x70, 0x7f, 0x80, 0x81, 0x82}
UNARY32 = [0x45, 0x67, 0x68, 0x69, 0xc0, 0xc1]
UNARY64 = [0x79, 0x7a, 0x7b, 0xc2, 0xc3, 0xc4]
LOADS32 = [(0x28, 2), (0x2c, 0), (0x2d, 0), (0x2e, 1), (0x2f, 1)]
LOADS64 = [(0x29, 3), (0x30, 0), (0x31, 0), (0x32, 1), (0x33, 1), (0x34, 2), (0x35, 2)]
STORES32 = [(0x36, 2), (0x3a, 0), (0x3b, 1)]
STORES64 = [(0x37, 3), (0x3c, 0), (0x3d, 1), (0x3e, 2)]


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


def signed(value, bits):
    value &= (1 << bits) - 1
    if value >= 1 << (bits - 1):
        value -= 1 << bits
    return value


def const32(value):
    return b"\x41" + s(signed(value, 32))


def const64(value):
    return b"\x42" + s(signed(value, 64))


def get(index):
    return b"\x20" + u(index)


def put(index):
    return b"\x21" + u(index)


def tee(index):
    return b"\x22" + u(index)


def global_get(index):
    return b"\x23" + u(index)


def global_set(index):
    return b"\x24" + u(index)


class Function:
    """One function's body as it is written: its locals and its random code."""

    def __init__(self, module, number):
        self.module = module
        self.number = number
        self.rng = module.rng
        parameters, result = module.signatures[number]
        self.parameters = list(parameters)
        self.result = result
        count = len(self.parameters)
        self.locals32 = list(range(count, count + 3))
        self.locals64 = list(range(count + 3, count + 5))
        self.references = list(range(count + 5, count + 7))
        self.counters = 0
        self.first_counter = count + 7
        self.nodes = 0
        self.gets32 = self.locals32 + [i for i, t in enumerate(self.parameters) if t == I32]
        self.gets64 = self.locals64 + [i for i, t in enumerate(self.parameters) if t == I64]

    def leaf(self, depth):
        self.nodes += 1
        return depth >= MAXIMUM_DEPTH or self.nodes > 120 or self.rng.random() < 0.12 * depth

    def constant(self, wide):
        rng = self.rng
        if rng.random() < 0.5:
            value = rng.choice(EDGES)
        elif rng.random() < 0.5:
            value = rng.randrange(-20, 200)
        else:
            value = rng.getrandbits(64 if wide else 32)
        return const64(value) if wide else const32(value)

    def expression(self, kind, depth):
        if kind == I32:
            return self.expression32(depth)
        if kind == I64:
            return self.expression64(depth)
        return self.reference(depth)

    def local32(self):
        return self.rng.choice(self.gets32)

    def local64(self):
        return self.rng.choice(self.gets64)

    def reference(self, depth):
        rng = self.rng
        choice = rng.randrange(4 if depth < MAXIMUM_DEPTH else 2)
        if choice == 0:
            return b"\xd0\x70"
        if choice == 1:
            return get(rng.choice(self.references))
        if choice == 2:
            return b"\xd2" + u(rng.randrange(FUNCTIONS))
        return (self.reference(depth + 1) + self.reference(depth + 1) +
                self.expression32(depth + 1) + b"\x1c\x01\x70")

    def address(self, depth):
        code = self.expression32(depth + 1)
        if self.rng.random() < 0.7:
            code += const32(0xffff) + b"\x71"
        return code

    def offset(self):
        choice = self.rng.random()
        if choice < 0.6:
            return 0
        if choice < 0.99:
            return self.rng.randrange(1, 200)
        return self.rng.choice(FAR_OFFSETS)

    def load(self, kind, depth):
        opcode, alignment = self.rng.choice(LOADS32 if kind == I32 else LOADS64)
        return self.address(depth) + bytes([opcode]) + u(self.rng.randrange(alignment + 1)) + u(self.offset())

    def block_value(self, kind, depth):
        rng = self.rng
        inner = depth + 1
        choice = rng.randrange(4)
        if choice == 0:
            # A block that gives a value by br_if or falls out with another.
            return (b"\x02" + bytes([kind]) + self.expression(kind, inner) + self.condition(inner) +
                    b"\x0d\x00\x1a" + self.expression(kind, inner) + b"\x0b")
        if choice == 1:
            return (self.condition(inner) + b"\x04" + bytes([kind]) + self.expression(kind, inner) +
                    b"\x05" + self.expression(kind, inner) + b"\x0b")
        if choice == 2:
            return (self.expression(kind, inner) + self.expression(kind, inner) +
                    self.condition(inner) + b"\x1b")
        local = rng.choice(self.locals32 if kind == I32 else self.locals64)
        return self.expression(kind, inner) + tee(local)

    def call(self, result, depth):
        # A call of a function before this one that gives the type, if there is one.
        rng = self.rng
        choices = [i for i in range(self.number) if self.module.signatures[i][1] == result]
        if choices and rng.random() < 0.6:
            target = rng.choice(choices)
            code = b"".join(self.expression(t, depth + 2) for t in self.module.signatures[target][0])
            return code + b"\x10" + u(target)
        # Through the table: mostly of a function before this one, which ends without calling itself.
        choices = [f for f in self.module.table if f is not None and self.module.signatures[f][1] == result]
        lower = [f for f in choices if f < self.number]
        if rng.random() < 0.97:
            choices = lower
        if not choices:
            return None
        signature = self.module.signatures[rng.choice(choices)]
        code = b"".join(self.expression(t, depth + 2) for t in signature[0])
        slots = [slot for slot, f in enumerate(self.module.table) if f is not None and
                 self.module.signatures[f] == signature]
        if rng.random() < 0.97:
            code += const32(rng.choice(slots))
        else:
            code += self.expression32(depth + 2) + const32(7) + b"\x71"
        return code + b"\x11" + u(self.module.type_of(signature)) + u(0)

    def divisor(self, wide, depth):
        code = self.expression(I64 if wide else I32, depth)
        if self.rng.random() < 0.95:
            code += (const64(1) + b"\x84") if wide else (const32(1) + b"\x72")
        return code

    def binary(self, wide, opcode, depth):
        kind = I64 if wide else I32
        left = self.expression(kind, depth + 1)
        if opcode in DIVIDES:
            right = self.divisor(wide, depth + 1)
        elif self.rng.random() < 0.35:
            right = self.constant(wide)
        else:
            right = self.expression(kind, depth + 1)
        return left + right + bytes([opcode])

    def condition(self, depth):
        rng = self.rng
        if rng.random() < 0.7:
            wide = rng.random() < 0.3
            if wide:
                return self.expression64(depth + 1) + self.expression64(depth + 1) + bytes([rng.choice(COMPARE64)])
            left = self.expression32(depth + 1)
            right = self.constant(False) if rng.random() < 0.4 else self.expression32(depth + 1)
            return left + right + bytes([rng.choice(COMPARE32)])
        return self.expression32(depth + 1)

    def expression32(self, depth):
        rng = self.rng
        if self.leaf(depth):
            choice = rng.randrange(3)
            if choice == 0:
                return self.constant(False)
            if choice == 1:
                return global_get(1)
            return get(self.local32())
        choice = rng.randrange(100)
        if choice < 30:
            return self.binary(False, rng.choice(BINARY32), depth)
        if choice < 40:
            return self.binary(False, rng.choice(COMPARE32), depth)
        if choice < 47:
            return (self.expression64(depth + 1) + self.expression64(depth + 1) +
                    bytes([rng.choice(COMPARE64)]))
        if choice < 55:
            return self.expression32(depth + 1) + bytes([rng.choice(UNARY32)])
        if choice < 59:
            return self.expression64(depth + 1) + b"\x50"
        if choice < 63:
            return self.expression64(depth + 1) + b"\xa7"
        if choice < 69:
            return self.load(I32, depth)
        if choice < 83:
            return self.block_value(I32, depth)
        if choice < 87:
            return self.reference(depth + 1) + b"\xd1"
        if choice < 89:
            return b"\x3f\x00"
        if choice < 91:
            return const32(rng.randrange(2)) + b"\x40\x00"
        if choice < 98:
            code = self.call(I32, depth)
            if code is not None:
                return code
        return get(self.local32())

    def expression64(self, depth):
        rng = self.rng
        if self.leaf(depth):
            choice = rng.randrange(3)
            if choice == 0:
                return self.constant(True)
            if choice == 1:
                return global_get(2)
            return get(self.local64())
        choice = rng.randrange(100)
        if choice < 35:
            return self.binary(True, rng.choice(BINARY64), depth)
        if choice < 45:
            return self.expression64(depth + 1) + bytes([rng.choice(UNARY64)])
        if choice < 55:
            return self.expression32(depth + 1) + bytes([rng.choice([0xac, 0xad])])
        if choice < 63:
            return self.load(I64, depth)
        if choice < 85:
            return self.block_value(I64, depth)
        if choice < 95:
            code = self.call(I64, depth)
            if code is not None:
                return code
        return get(self.local64())

    def fuel(self):
        return (global_get(0) + const32(1) + b"\x6b" + global_set(0) +
                global_get(0) + const32(0) + b"\x48\x04\x40\x00\x0b")

    def statement(self, depth):
        rng = self.rng
        inner = depth + 1
        choice = rng.randrange(100)
        if choice < 14:
            kind = rng.choice([I32, I64])
            local = rng.choice(self.locals32 if kind == I32 else self.locals64)
            return self.expression(kind, inner) + put(local)
        if choice < 17:
            return self.reference(inner) + put(rng.choice(self.references))
        if choice < 25:
            number = rng.choice([1, 2])
            return self.expression(I32 if number == 1 else I64, inner) + global_set(number)
        if choice < 34:
            kind = rng.choice([I32, I64])
            opcode, alignment = rng.choice(STORES32 if kind == I32 else STORES64)
            return (self.address(inner) + self.expression(kind, inner) + bytes([opcode]) +
                    u(rng.randrange(alignment + 1)) + u(self.offset()))
        if choice < 37:
            # memory.copy and memory.fill, mostly short.
            length = self.expression32(inner)
            if rng.random() < 0.9:
                length += const32(0xff) + b"\x71"
            if rng.random() < 0.5:
                return self.address(inner) + self.address(inner) + length + b"\xfc\x0a\x00\x00"
            return self.address(inner) + self.expression32(inner) + length + b"\xfc\x0b\x00"
        if choice < 39:
            return const32(rng.randrange(2)) + b"\x40\x00\x1a"
        if depth < MAXIMUM_DEPTH - 1 and self.nodes <= 120:
            if choice < 54:
                code = self.condition(inner) + b"\x04\x40" + self.statements(inner, 2)
                if rng.random() < 0.5:
                    code += b"\x05" + self.statements(inner, 2)
                return code + b"\x0b"
            if choice < 61:
                return (b"\x02\x40" + self.statements(inner, 1) + self.condition(inner) + b"\x0d\x00" +
                        self.statements(inner, 2) + b"\x0b")
            if choice < 70:
                counter = self.first_counter + self.counters
                self.counters += 1
                body = self.fuel() + self.statements(inner, 2)
                body += get(counter) + const32(1) + b"\x6b" + tee(counter)
                if rng.random() < 0.5:
                    body += const32(0) + b"\x4a"
                body += b"\x0d\x00"
                return const32(rng.randrange(1, 6)) + put(counter) + b"\x03\x40" + body + b"\x0b"
            if choice < 77:
                index = self.expression32(inner)
                if rng.random() < 0.6:
                    index += const32(3) + b"\x71"
                body = b"\x02\x40\x02\x40\x02\x40" + index + b"\x0e\x03\x00\x01\x02\x02\x0b"
                body += self.statements(inner, 1) + b"\x0c\x01\x0b"
                body += self.statements(inner, 1) + b"\x0b"
                return body
        if choice < 80:
            return (self.condition(inner) + b"\x04\x40" + self.expression(self.result, inner) +
                    b"\x0f\x0b")
        if choice < 90:
            result = rng.choice([I32, I64])
            code = self.call(result, inner)
            if code is not None:
                return code + b"\x1a"
        kind = rng.choice([I32, I64])
        return self.expression(kind, inner) + b"\x1a"

    def statements(self, depth, most):
        return b"".join(self.statement(depth) for _ in range(self.rng.randrange(1, most + 1)))

    def body(self):
        code = self.fuel() + self.statements(0, 5) + self.expression(self.result, 0) + b"\x0b"
        declared = [u(3) + bytes([I32]), u(2) + bytes([I64]), u(2) + bytes([FUNCREF])]
        if self.counters:
            declared.append(u(self.counters) + bytes([I32]))
        return vec(declared) + code


class Module:
    def __init__(self, seed):
        self.rng = random.Random(seed)
        self.types = []
        self.signatures = []
        for _ in range(FUNCTIONS):
            parameters = tuple(self.rng.choice([I32, I64]) for _ in range(self.rng.randrange(5)))
            self.signatures.append((parameters, self.rng.choice([I32, I64])))
        null = self.rng.randrange(FUNCTIONS)
        order = list(range(FUNCTIONS))
        self.rng.shuffle(order)
        self.table = [None if slot == null else order[slot] for slot in range(FUNCTIONS)]

    def type_of(self, signature):
        if signature not in self.types:
            self.types.append(signature)
        return self.types.index(signature)

    def bytes(self):
        function_types = [self.type_of(signature) for signature in self.signatures]
        bodies = [Function(self, number).body() for number in range(FUNCTIONS)]
        helpers = [
            ("reset", ((), None), b"\x00" + const32(FUEL) + global_set(0) + b"\x0b"),
            ("fuel", ((), I32), b"\x00" + global_get(0) + b"\x0b"),
            ("g0", ((), I32), b"\x00" + global_get(1) + b"\x0b"),
            ("g1", ((), I64), b"\x00" + global_get(2) + b"\x0b"),
        ]
        for _, signature, body in helpers:
            function_types.append(self.type_of(signature))
            bodies.append(body)

        sections = []

        def section(number, payload):
            sections.append(bytes([number]) + u(len(payload)) + payload)

        section(1, vec([b"\x60" + vec([bytes([t]) for t in p]) + vec([] if r is None else [bytes([r])])
                        for p, r in self.types]))
        section(3, vec([u(t) for t in function_types]))
        section(4, vec([bytes([FUNCREF]) + b"\x00" + u(FUNCTIONS)]))
        section(5, vec([b"\x01" + u(1) + u(3)]))
        rng = self.rng
        section(6, vec([
            bytes([I32, 1]) + const32(FUEL) + b"\x0b",
            bytes([I32, 1]) + const32(rng.getrandbits(32)) + b"\x0b",
            bytes([I64, 1]) + const64(rng.getrandbits(64)) + b"\x0b",
        ]))
        exports = [string("f%d" % i) + b"\x00" + u(i) for i in range(FUNCTIONS)]
        exports += [string(name) + b"\x00" + u(FUNCTIONS + i) for i, (name, _, _) in enumerate(helpers)]
        exports.append(string("mem") + b"\x02" + u(0))
        section(7, vec(exports))
        # The segments of the table's items, then one that declares every function for ref.func.
        segments = [b"\x00" + const32(slot) + b"\x0b" + vec([u(f)])
                    for slot, f in enumerate(self.table) if f is not None]
        segments.append(b"\x03\x00" + vec([u(i) for i in range(FUNCTIONS)]))
        section(9, vec(segments))
        section(10, vec([u(len(body)) + body for body in bodies]))
        data = bytes(rng.getrandbits(8) for _ in range(512))
        section(11, vec([b"\x00" + const32(0) + b"\x0b" + u(len(data)) + data]))
        return b"\x00asm\x01\x00\x00\x00" + b"".join(sections)


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: wasm-jit-modules.py SEED COUNT OUT")
    seed = int(sys.argv[1])
    count = int(sys.argv[2])
    with open(sys.argv[3], "w") as output:
        for number in range(seed, seed + count):
            output.write("%d %s\n" % (number, Module(number).bytes().hex()))


main()
