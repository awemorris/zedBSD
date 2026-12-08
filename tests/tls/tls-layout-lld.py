#!/usr/bin/env python3
"""Links small executables with lld and checks uapi/tls.h against them.

Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

For each processor and each shape of TLS segment (the alignment of .tbss,
and whether the segment starts on its alignment or 4 bytes past it, which a
linker script that puts data before .tdata gives), the script assembles a
program whose code reaches two thread-local variables with local-exec
accesses, links it with ld.lld, reads the PT_TLS segment and the two
symbols from the result, decodes the thread-pointer offset that lld wrote
into the instructions, and gives one line per variable to the host test
(tls-layout-host-test.c), which places the block with uapi/tls.h and
compares.

    python3 -I tests/tls/tls-layout-lld.py --llvm build/llvm/bin HOST_TEST

The last line is the host test's "tls-layout-host-test: PASS N".
"""
from __future__ import annotations

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile

# The processors, their clang target, their ELF byte order and the
# local-exec sequence that loads each variable's offset from the thread
# pointer into a register.
PROCESSORS = {
	"aarch64": {
		"target": "aarch64-unknown-linux-gnu",
		"type": "%tls_object",
		"access": (
			"\tadd x0, x0, #:tprel_hi12:{name}, lsl #12\n"
			"\tadd x0, x0, #:tprel_lo12_nc:{name}\n"
		),
	},
	"riscv64": {
		"target": "riscv64-unknown-linux-gnu",
		"type": "@tls_object",
		"prologue": "\t.option norelax\n",
		"access": (
			"\tlui a0, %tprel_hi({name})\n"
			"\tadd a0, a0, tp, %tprel_add({name})\n"
			"\taddi a0, a0, %tprel_lo({name})\n"
		),
		"link": ["-Wl,--no-relax"],
	},
	"x86_64": {
		"target": "x86_64-unknown-linux-gnu",
		"type": "@tls_object",
		"access": "\tleaq {name}@tpoff(%rax), %rcx\n",
	},
	"ppc64": {
		"target": "powerpc64-unknown-linux-gnu",
		"type": "@tls_object",
		"access": (
			"\taddis 3, 13, {name}@tprel@ha\n"
			"\taddi 3, 3, {name}@tprel@l\n"
		),
		"compile": ["-mabi=elfv2"],
	},
}

# The alignments of .tbss each processor is tried with.
ALIGNMENTS = [8, 16, 32, 64, 128, 4096]

# The linker script that puts 4 bytes of data in front of .tdata, so that
# the TLS segment starts off its alignment inside its load segment.
SCRIPT = """SECTIONS {
	. = 0x200000;
	.text : { *(.text) }
	. = ALIGN(0x10000);
	.data : { *(.data) }
	.tdata : { *(.tdata) }
	.tbss : { *(.tbss) }
}
"""


def source(processor: dict, alignment: int, displaced: bool) -> str:
	"""The program: two accesses, a 4-aligned .tdata word and an aligned .tbss block."""
	text = processor.get("prologue", "")
	text += "\t.text\n\t.globl _start\n_start:\n"
	text += processor["access"].format(name="tls_data")
	text += processor["access"].format(name="tls_zero")
	if displaced:
		text += '\t.section .data,"aw",@progbits\n\t.long 1\n'
	text += '\t.section .tdata,"awT",@progbits\n\t.p2align 2\n'
	text += "\t.globl tls_data\n\t.type tls_data, " + processor["type"] + "\n"
	text += "tls_data:\n\t.quad 0x1122334455667788\n"
	text += '\t.section .tbss,"awT",@nobits\n'
	text += "\t.p2align %d\n" % (alignment.bit_length() - 1)
	text += "\t.globl tls_zero\n\t.type tls_zero, " + processor["type"] + "\n"
	text += "tls_zero:\n\t.zero 64\n"
	return text.replace("@progbits", "%progbits").replace("@nobits", "%nobits")


def elf_tls(path: str) -> tuple[dict, dict]:
	"""The PT_TLS segment's p_vaddr, p_align and p_memsz, and the symbols' values."""
	with open(path, "rb") as handle:
		data = handle.read()
	order = "<" if data[5] == 1 else ">"
	phoff, shoff = struct.unpack_from(order + "QQ", data, 0x20)
	phentsize, phnum, shentsize, shnum = struct.unpack_from(order + "HHHH", data, 0x36)
	segment = {}
	for i in range(phnum):
		fields = struct.unpack_from(order + "IIQQQQQQ", data, phoff + i * phentsize)
		if fields[0] == 7:
			segment = {"vaddr": fields[3], "memsz": fields[6], "align": fields[7]}
	symbols = {}
	sections = [struct.unpack_from(order + "IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
	for header in sections:
		if header[1] != 2:
			continue
		strings = sections[header[6]]
		for j in range(header[5] // 24):
			name, info, other, index, value, size = struct.unpack_from(order + "IBBHQQ", data, header[4] + j * 24)
			end = data.index(b"\0", strings[4] + name)
			symbols[data[strings[4] + name:end].decode()] = value
	return segment, symbols


def immediate(text: str) -> int:
	"""An immediate as objdump prints it, in hexadecimal or decimal."""
	return int(text, 0)


def linked_offsets(llvm: str, name: str, path: str) -> list[int]:
	"""The thread-pointer offsets lld wrote into the two accesses, in order."""
	# The instructions as they are, not their aliases (riscv64 shows addi 0 as mv).
	options = ["-M", "no-aliases"] if name in ("aarch64", "riscv64") else []
	listing = subprocess.run([os.path.join(llvm, "llvm-objdump"), "-d", "--no-show-raw-insn"] + options + [path],
				 check=True, capture_output=True, text=True).stdout
	offsets = []
	if name == "aarch64":
		# lld turns a high half of zero into a nop.
		high = 0
		for match in re.finditer(r"\t(hint\s+#0|add\s+x0, x0, #(-?(?:0x)?[0-9a-f]+)(, lsl #12)?)", listing):
			if match.group(1).startswith("hint"):
				high = 0
			elif match.group(3):
				high = immediate(match.group(2)) << 12
			else:
				offsets.append(high + immediate(match.group(2)))
				high = 0
	elif name == "riscv64":
		high = None
		for match in re.finditer(r"(lui|addi)\s+a0, (?:a0, )?(-?(?:0x)?[0-9a-f]+)", listing):
			value = immediate(match.group(2))
			if match.group(1) == "lui":
				high = (value << 12) if value < 0x80000 else ((value - 0x100000) << 12)
			else:
				offsets.append(high + value)
	elif name == "x86_64":
		for match in re.finditer(r"leaq\s+(-?(?:0x)?[0-9a-f]+)\(%rax\)", listing):
			offsets.append(immediate(match.group(1)))
	elif name == "ppc64":
		high = None
		for match in re.finditer(r"(addis|addi)\s+3, (?:13|3), (-?(?:0x)?[0-9a-f]+)", listing):
			value = immediate(match.group(2))
			if match.group(1) == "addis":
				high = value << 16
			else:
				offsets.append(high + value)
	return offsets


def main() -> int:
	parser = argparse.ArgumentParser()
	parser.add_argument("--llvm", default="build/llvm/bin")
	parser.add_argument("--print-lines", action="store_true", help="also print the lines given to the host test")
	parser.add_argument("host_test")
	arguments = parser.parse_args()
	clang = os.path.join(arguments.llvm, "clang")
	lines = []
	with tempfile.TemporaryDirectory() as work:
		script = os.path.join(work, "tls.ld")
		with open(script, "w") as handle:
			handle.write(SCRIPT)
		for name, processor in PROCESSORS.items():
			for alignment in ALIGNMENTS:
				for displaced in (False, True):
					if name == "ppc64" and displaced:
						continue
					for pie in (False, True):
						program = os.path.join(work, "%s-%d-%d-%d" % (name, alignment, displaced, pie))
						with open(program + ".s", "w") as handle:
							handle.write(source(processor, alignment, displaced))
						command = [clang, "--target=" + processor["target"], "-nostdlib",
							   "-fuse-ld=lld", "-o", program, program + ".s"]
						command += processor.get("compile", [])
						command += processor.get("link", [])
						command += ["-pie"] if pie else ["-static"]
						if displaced:
							command.append("-Wl,-T," + script)
						subprocess.run(command, check=True)
						segment, symbols = elf_tls(program)
						offsets = linked_offsets(arguments.llvm, name, program)
						if not segment or len(offsets) != 2:
							print("tls-layout-lld: FAIL cannot read %s" % program)
							return 1
						if displaced and segment["vaddr"] % segment["align"] == 0:
							print("tls-layout-lld: FAIL %s starts on its alignment" % program)
							return 1
						for symbol, offset in zip(("tls_data", "tls_zero"), offsets):
							lines.append("%s %x %x %x %x %d\n" % (name, segment["vaddr"], segment["align"],
											   segment["memsz"], symbols[symbol], offset))
	if arguments.print_lines:
		sys.stdout.write("".join(lines))
	result = subprocess.run([arguments.host_test], input="".join(lines), text=True, capture_output=True)
	sys.stdout.write(result.stdout)
	return result.returncode


if __name__ == "__main__":
	sys.exit(main())
