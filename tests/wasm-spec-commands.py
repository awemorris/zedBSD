#!/usr/bin/python3
# Turns the specification's tests of WebAssembly in JavaScript (one statement a
# line) into the commands tests/wasm-spec-run.c runs, one a line.
#   /usr/bin/python3 -I tests/wasm-spec-commands.py DIR OUTPUT
# The commands of each file follow a "file" line.  A string travels as "x" and
# the hexadecimal of its bytes; a number as "n:" and C's form of it, a BigInt
# as "b:" and its decimal.  A module of the "wrapper" kind has the reference
# types 0x6e and 0x6d of its type section read as externref.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
import os
import re
import sys

TOKEN = re.compile(
    r'\s*(?:(?P<comment>//.*)'
    r'|(?P<string>"(?:\\.|[^"\\])*")'
    r'|(?P<number>(?:0[xX][0-9a-fA-F_]+|[0-9][0-9_]*(?:\.[0-9_]*)?(?:[eE][-+]?[0-9_]+)?|\.[0-9_]+(?:[eE][-+]?[0-9_]+)?)n?)'
    r'|(?P<name>[A-Za-z_$][A-Za-z0-9_$]*)'
    r'|(?P<punct>=>|[()\[\]{},;=.\-+:]))')

SKIPPED = re.compile(r'^\s*(?:\(function\b.*\{|\}\)\(\);?)\s*$')


class Parser:
    def __init__(self, line):
        self.tokens = []
        at = 0
        line = line.rstrip()
        while at < len(line):
            found = TOKEN.match(line, at)
            if found is None:
                raise ValueError("cannot read: " + line[at:at + 40])
            at = found.end()
            if found.lastgroup != "comment":
                self.tokens.append((found.lastgroup, found.group(found.lastgroup)))
        self.at = 0

    def peek(self, text=None):
        if self.at >= len(self.tokens):
            return False if text else None
        if text is None:
            return self.tokens[self.at]
        return self.tokens[self.at][1] == text

    def take(self, text=None):
        kind, value = self.tokens[self.at]
        if text is not None and value != text:
            raise ValueError("expected %s, found %s" % (text, value))
        self.at += 1
        return kind, value

    def sequence(self, end):
        items = []
        while not self.peek(end):
            items.append(self.expression())
            if self.peek(","):
                self.take(",")
        self.take(end)
        return items

    def expression(self):
        kind, value = self.take()
        if value == "(":
            self.take(")")
            self.take("=>")
            return self.expression()
        if value == "[":
            return ("list", self.sequence("]"))
        if value == "-":
            inner = self.expression()
            if inner[0] == "number":
                return ("number", "-" + inner[1])
            if inner == ("name", "NaN"):
                return ("number", "-NaN")
            if inner == ("name", "Infinity"):
                return ("number", "-Infinity")
            raise ValueError("cannot negate")
        if kind == "string":
            return ("string", decode(value[1:-1]))
        if kind == "number":
            return ("number", value)
        if kind == "name":
            if self.peek("("):
                self.take("(")
                return ("call", value, self.sequence(")"))
            return ("name", value)
        raise ValueError("unexpected " + value)


def decode(text):
    """The code points of the inside of a JavaScript string."""
    result = []
    at = 0
    simple = {"n": "\n", "t": "\t", "r": "\r", "b": "\b", "f": "\f", "v": "\v", "0": "\0"}
    while at < len(text):
        unit = text[at]
        if unit != "\\":
            result.append(unit)
            at += 1
            continue
        kind = text[at + 1]
        if kind == "x":
            result.append(chr(int(text[at + 2:at + 4], 16)))
            at += 4
        elif kind == "u" and text[at + 2] == "{":
            end = text.index("}", at)
            result.append(chr(int(text[at + 3:end], 16)))
            at = end + 1
        elif kind == "u":
            result.append(chr(int(text[at + 2:at + 6], 16)))
            at += 6
        else:
            result.append(simple.get(kind, kind))
            at += 2
    return "".join(result)


def name_hex(text):
    """A name as the bytes of a module's export: its UTF-8, surrogate pairs joined."""
    joined = text.encode("utf-16-le", "surrogatepass").decode("utf-16-le", "surrogatepass")
    return "x" + joined.encode("utf-8", "surrogatepass").hex()


def read_unsigned(data, at):
    value = 0
    shift = 0
    while True:
        byte = data[at]
        at += 1
        value |= (byte & 0x7f) << shift
        shift += 7
        if not byte & 0x80:
            return value, at


def module_hex(arguments):
    """The bytes of a module() call, those of a wrapper with their reference types made externref."""
    data = bytearray(ord(c) & 0xff for c in arguments[0][1])
    wrapper = len(arguments) > 1 and arguments[1] == ("string", "wrapper")
    if wrapper and len(data) > 9 and data[8] == 1:
        size, at = read_unsigned(data, 9)
        for index in range(at, at + size):
            if data[index] in (0x6d, 0x6e):
                data[index] = 0x6f
    return "x" + data.hex()


def number_text(literal):
    """A literal of a Number (a double) or a BigInt as a command's value."""
    text = literal.replace("_", "")
    negative = text.startswith("-")
    if negative:
        text = text[1:]
    if text == "NaN":
        return "n:-nan" if negative else "n:nan"
    if text == "Infinity":
        return "n:-inf" if negative else "n:inf"
    if text.endswith("n"):
        value = int(text[:-1], 0)
        return "b:%d" % (-value if negative else value)
    if text.lower().startswith("0x"):
        value = float(int(text, 16))
    else:
        value = float(text)
    return "n:" + (-value if negative else value).hex()


def value_text(node):
    """An argument or an expected value as a command's token."""
    if node[0] == "number":
        return number_text(node[1])
    if node == ("name", "null"):
        return "null"
    if node[0] == "name" and node[1] in ("NaN", "Infinity"):
        return number_text(node[1])
    if node[0] == "call" and node[1] in ("hostref", "externref"):
        return "%s:%d" % (node[1][0], int(node[2][0][1]))
    if node[0] == "string":
        known = {"nan:canonical": "canonical", "nan:arithmetic": "arithmetic", "nan:any": "anynan",
                 "ref.func": "func", "ref.extern": "extern", "ref.null": "refnull"}
        return known[node[1]]
    raise ValueError("unknown value %r" % (node,))


def values_text(nodes):
    if not nodes:
        return "-"
    return ",".join(value_text(n) for n in nodes)


def fail(path, number, why):
    raise SystemExit("%s:%d: %s" % (path, number, why))


class Writer:
    def __init__(self, out):
        self.out = out
        self.inline = 0

    def emit(self, *words):
        self.out.write(" ".join(str(w) for w in words) + "\n")

    def instance(self, node, line):
        """The name of the instance an action is on; an inline one is made first."""
        if node[0] == "name":
            return node[1]
        if node[0] != "call" or node[1] != "instance":
            raise ValueError("unknown instance")
        module, imports = node[2]
        if module[0] != "call" or module[1] != "module" or imports[0] != "call" or imports[1] != "exports":
            raise ValueError("unknown inline instance")
        self.inline += 1
        module_name = "__m%d" % self.inline
        instance_name = "__i%d" % self.inline
        self.emit("module", module_name, module_hex(module[2]), line)
        self.emit("inline", instance_name, module_name, imports[2][0][1], line)
        return instance_name

    def action(self, node, line):
        """The words of a call or a get."""
        if node[0] != "call" or node[1] not in ("call", "get"):
            raise ValueError("unknown action")
        target = self.instance(node[2][0], line)
        name = name_hex(node[2][1][1])
        if node[1] == "get":
            return ["get", target, name]
        return ["call", target, name, values_text(node[2][2][1])]

    def statement(self, parser, line):
        if parser.peek("let"):
            parser.take("let")
            _, target = parser.take()
            parser.take("=")
            value = parser.expression()
            if value[0] == "name":
                self.emit("alias", target, value[1])
            elif value[1] == "module":
                self.emit("module", target, module_hex(value[2]), line)
            elif value[1] == "instance" and len(value[2]) == 1:
                self.emit("instance", target, value[2][0][1], line)
            else:
                raise ValueError("unknown let")
            return
        node = parser.expression()
        if node[0] != "call":
            raise ValueError("unknown statement")
        kind, arguments = node[1], node[2]
        if kind == "reinitializeRegistry":
            self.emit("reset")
        elif kind == "register":
            self.emit("register", name_hex(arguments[0][1]), arguments[1][1])
        elif kind in ("assert_invalid", "assert_malformed"):
            self.emit("invalid", module_hex(arguments[:1]), line)
        elif kind == "assert_unlinkable":
            self.emit("unlinkable", arguments[0][1], line)
        elif kind == "assert_uninstantiable":
            self.emit("uninstantiable", arguments[0][1], line)
        elif kind in ("run", "assert_trap", "assert_exhaustion", "assert_exception"):
            words = self.action(arguments[0], line)
            command = {"run": "run", "assert_trap": "trap", "assert_exhaustion": "exhaust",
                       "assert_exception": "exception"}[kind]
            self.emit(command, line, *words)
        elif kind == "assert_return":
            words = self.action(arguments[0], line)
            self.emit("return", line, values_text(arguments[2:]), *words)
        else:
            raise ValueError("unknown statement " + kind)


def main():
    directory, output = sys.argv[1], sys.argv[2]
    names = sorted(n for n in os.listdir(directory) if n.endswith(".wast.js"))
    for part in ("bulk-memory", "exceptions"):
        under = os.path.join(directory, part)
        if os.path.isdir(under):
            names += [part + "/" + n for n in sorted(os.listdir(under)) if n.endswith(".wast.js")]
    with open(output, "w") as out:
        writer = Writer(out)
        for name in names:
            path = os.path.join(directory, name)
            writer.emit("file", name)
            with open(path, encoding="utf-8") as source:
                for number, line in enumerate(source, 1):
                    stripped = line.strip()
                    if not stripped or stripped.startswith("//") or SKIPPED.match(line):
                        continue
                    try:
                        parser = Parser(line)
                        writer.statement(parser, number)
                    except (ValueError, IndexError, KeyError) as problem:
                        fail(path, number, problem)
    print("spec files: %d" % len(names))


main()
