#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Builds the Moonphaser boot loader's stage 1 and probe stage 2, tests sd.c
against a model (tests/mp1-sd-host-test.c) and tests
bootloader/mp1/tools/mp1-stage.py.

    /usr/bin/python3 tests/mp1-stage-host-test.py [WORKDIR]

Without WORKDIR a new directory is made under build/tmp; nothing is removed.
The build uses build/llvm (clang) and build/zcc (made by "make toolchain-zcc").
The last line is PASS, FAIL, or SKIP (exit status 77) when a toolchain is
missing.  The addresses and the card layout below are
written here again from the specification, not taken from the sources under test.
"""

import importlib.util
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "bootloader", "mp1")
TOOL = os.path.join(SOURCE, "tools", "mp1-stage.py")
LLVM = os.path.join(ROOT, "build", "llvm", "bin")
ZCC = os.path.join(ROOT, "build", "zcc", "bin")

FLAGS = ["-march=rv64ima_zicsr_zifencei", "-mabi=lp64", "-mcmodel=medany",
         "-ffreestanding", "-fno-pic", "-Os", "-Wall", "-Wextra", "-Werror"]

COMMON_C = ["sd", "uart", "crc32", "stop"]
STAGE_OBJECTS = {
    "stage1": ["stage1-entry", "stage1"],
    "stage2": ["stage2-entry", "stage2-probe"],
}

# The card layout, in 512-byte blocks.
BLOCK = 512
STAGE1_MAX = 15872
STAGE2_LBA = 32
STAGE2_COPY_LBA = 1024
STAGE2_MAX = 507904
PARTITION_LBA = 2048
IMAGE_BLOCKS = 4096

failures = []
checks = 0


def expect(condition, message):
    """Counts one check and records a failure."""
    global checks
    checks += 1
    if not condition:
        failures.append(message)
        print("FAIL: " + message)


def run(command, what):
    """Runs a command that must succeed and print nothing."""
    result = subprocess.run(command, capture_output=True, text=True, timeout=300)
    output = result.stdout + result.stderr
    expect(result.returncode == 0 and output == "",
           "%s: status %d\n%s\n%s" % (what, result.returncode, " ".join(command), output))
    return result.returncode == 0


def capture(command):
    """Returns the standard output of a command that must succeed."""
    result = subprocess.run(command, capture_output=True, text=True, timeout=300)
    expect(result.returncode == 0, "%s: %s" % (" ".join(command), result.stderr))
    return result.stdout


def tool(*arguments):
    """Runs mp1-stage.py and returns its status, output and error text."""
    result = subprocess.run([sys.executable, TOOL] + list(arguments),
                            capture_output=True, text=True, timeout=300)
    return result.returncode, result.stdout, result.stderr


def read(path):
    """Returns the bytes of a file."""
    with open(path, "rb") as stream:
        return stream.read()


def write(path, data):
    """Writes a file."""
    with open(path, "wb") as stream:
        stream.write(data)


def symbols(elf):
    """Returns the addresses of the symbols of a linked file."""
    table = {}
    for line in capture([os.path.join(LLVM, "llvm-nm"), elf]).splitlines():
        parts = line.split()
        if len(parts) == 3:
            table[parts[2]] = int(parts[0], 16)
    return table


def build_rvcscan(work):
    """Builds the compressed-instruction scanner for the host."""
    scanner = os.path.join(work, "rvcscan")
    source = os.path.join(ROOT, "userland", "base", "cc", "tests", "rvcscan.c")
    run(["cc", "-O1", "-o", scanner, source], "build rvcscan")
    return scanner


def build(name, work, scanner):
    """Builds both stages with one toolchain and checks the result."""
    out = os.path.join(work, name)
    os.makedirs(out, exist_ok=True)
    if name == "clang":
        compile_command = [os.path.join(LLVM, "clang"), "--target=riscv64-unknown-elf"]
        link = [os.path.join(LLVM, "ld.lld")]
        objcopy = os.path.join(LLVM, "llvm-objcopy")
    else:
        # zcc carries no headers of its own; the tree's are those of its sysroot.
        compile_command = [os.path.join(ZCC, "cc"), "--target=riscv64-unknown-zedbsd",
                           "-nostdinc", "-isystem", os.path.join(ROOT, "include", "libc")]
        link = [os.path.join(ZCC, "ld"), "-m", "elf64lriscv"]
        objcopy = os.path.join(ZCC, "objcopy")

    units = [(unit, unit + ".c") for unit in COMMON_C]
    units += [("stage1", "stage1.c"), ("stage2-probe", "stage2-probe.c"),
              ("stage1-entry", "stage1.S"), ("stage2-entry", "stage2.S")]
    for unit, source in units:
        run(compile_command + FLAGS + ["-c", os.path.join(SOURCE, source),
                                        "-o", os.path.join(out, unit + ".o")],
            "%s: compile %s" % (name, source))

    built = {}
    for stage in ("stage1", "stage2"):
        elf = os.path.join(out, stage + ".elf")
        flat = os.path.join(out, stage + ".bin")
        objects = [os.path.join(out, unit + ".o") for unit in STAGE_OBJECTS[stage] + COMMON_C]
        if not run(link + ["-T", os.path.join(SOURCE, stage + ".ld"), "-o", elf] + objects,
                   "%s: link %s" % (name, stage)):
            return None
        run([objcopy, "-O", "binary", elf, flat], "%s: flatten %s" % (name, stage))

        undefined = capture([os.path.join(LLVM, "llvm-nm"), "-u", elf]).strip()
        expect(undefined == "", "%s: %s has undefined symbols: %s" % (name, stage, undefined))
        result = subprocess.run([scanner, "--linked", elf], capture_output=True, text=True, timeout=300)
        expect(result.returncode == 0, "%s: rvcscan %s: %s%s" % (name, stage, result.stdout, result.stderr))
        built[stage] = (elf, flat)

    check_layout(name, built)
    return built


def check_layout(name, built):
    """Checks the entry, bss and stack addresses of the linked stages."""
    ranges = {
        "stage1": (0xBF000200, 0xBF004000, 0xBF00F000, 0xBF010000),
        "stage2": (0xBF020040, 0xBF020040, 0xBF100000, 0xBF110000),
    }
    for stage, (entry, bss_low, bss_high, stack) in ranges.items():
        elf, flat = built[stage]
        table = symbols(elf)
        expect(table.get("_start") == entry, "%s: %s: _start is %#x" % (name, stage, table.get("_start", 0)))
        expect(table.get("__bss_start", 0) >= bss_low and table.get("__bss_end", bss_high + 1) <= bss_high,
               "%s: %s: bss %#x..%#x" % (name, stage, table.get("__bss_start", 0), table.get("__bss_end", 0)))
        expect(table.get("__stack_top") == stack, "%s: %s: stack top" % (name, stage))

        listing = capture([os.path.join(LLVM, "llvm-objdump"), "-d", "--no-show-raw-insn", elf])
        first = re.search(r"^\s*([0-9a-f]+):", listing[listing.find("<_start>:"):], re.M)
        expect(first is not None and int(first.group(1), 16) == entry,
               "%s: %s: the first instruction of _start" % (name, stage))
        expect(re.search(r"\bgp\b", listing) is None, "%s: %s uses gp" % (name, stage))
        start = listing[listing.find("<_start>:"):listing.find("<trap_entry>:")]
        expect("\tsd\tzero" in start, "%s: %s: _start clears bss" % (name, stage))
        expect(0 <= start.find("\tsd\tzero") < start.find("mtvec"),
               "%s: %s: the trap vector is set before bss is clear" % (name, stage))
        print("%s: %s is %d bytes, entry %#x, bss %#x..%#x" %
              (name, stage, os.path.getsize(flat), entry, table.get("__bss_start", 0), table.get("__bss_end", 0)))

    expect(os.path.getsize(built["stage1"][1]) <= STAGE1_MAX, "%s: stage 1 is too large" % name)
    expect(read(built["stage2"][1])[:64] == bytes(64), "%s: stage 2 has no empty header place" % name)


def test_crc32(work):
    """Compares crc32.c with zlib's CRC-32."""
    harness = os.path.join(work, "crc32-harness.c")
    write(harness, b'#include <stdio.h>\n#include "mp1.h"\n'
                   b"static unsigned char data[5000];\n"
                   b"int main(void)\n{\n\tsize_t size;\n\tsize = fread(data, 1, sizeof(data), stdin);\n"
                   b'\tprintf("%08x\\n", (unsigned)mp1_crc32(data, size));\n\treturn 0;\n}\n')
    program = os.path.join(work, "crc32-harness")
    run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", SOURCE, harness,
         os.path.join(SOURCE, "crc32.c"), "-o", program], "build the crc32 harness")

    generator = random.Random(1)
    samples = [b"", b"123456789"]
    samples += [bytes(generator.randrange(256) for _ in range(size)) for size in (1, 2, 3, 59, 60, 511, 4096)]
    for sample in samples:
        result = subprocess.run([program], input=sample, capture_output=True, timeout=60)
        expect(result.stdout.strip() == b"%08x" % zlib.crc32(sample), "crc32 of %d bytes" % len(sample))
    expect(zlib.crc32(b"123456789") == 0xCBF43926, "zlib's check value")


def test_sd_model(work):
    """Builds sd.c against the model of the controller and card, and runs it."""
    directory = os.path.join(work, "sd-model")
    os.makedirs(directory, exist_ok=True)
    header = read(os.path.join(SOURCE, "mp1.h")).decode()
    start = header.index("/* The device accesses. */")
    end = header.index("/* The clocks of the SoC. */")
    accesses = ("uint32_t mp1_read32(uintptr_t address);\n"
                "void mp1_write32(uintptr_t address, uint32_t value);\n"
                "uint64_t mp1_time(void);\n\n")
    write(os.path.join(directory, "mp1.h"), (header[:start] + accesses + header[end:]).encode())
    shutil.copyfile(os.path.join(SOURCE, "sd.c"), os.path.join(directory, "sd.c"))

    program = os.path.join(directory, "sd-test")
    if not run(["cc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-I", directory, os.path.join(directory, "sd.c"),
                os.path.join(ROOT, "tests", "mp1-sd-host-test.c"), "-o", program], "build the sd model test"):
        return
    result = subprocess.run([program], capture_output=True, text=True, timeout=120)
    print("sd model: " + result.stdout.strip())
    expect(result.returncode == 0, "sd model test: %d %s%s" % (result.returncode, result.stdout, result.stderr))


def stage2_header(body, **changes):
    """Builds a sealed stage 2 from the header table; changes override fields."""
    fields = {"magic": 0x3253504D, "version": 1, "size": 64 + len(body), "entry": 64,
              "load_low": 0xBF020000, "load_high": 0, "payload_crc": zlib.crc32(body)}
    fields.update(changes)
    head = struct.pack("<7I", fields["magic"], fields["version"], fields["size"], fields["entry"],
                       fields["load_low"], fields["load_high"], fields["payload_crc"])
    head += bytes(32)
    head += struct.pack("<I", zlib.crc32(head))
    return head + body


def mbr_image(start=PARTITION_LBA, signature=True, blocks=IMAGE_BLOCKS):
    """Builds a card image with an MBR, one FAT32 partition and a marked rest."""
    generator = random.Random(2)
    image = bytearray(blocks * BLOCK)
    for offset in range(PARTITION_LBA * BLOCK, len(image)):
        image[offset] = generator.randrange(256)
    # Bytes of block 0 between the ROM's header and the disk signature.
    for offset in range(28, 440):
        image[offset] = offset & 0xFF
    image[440:444] = struct.pack("<I", 0x5EED1234)
    image[446 + 4] = 0x0C
    image[446 + 8:446 + 16] = struct.pack("<II", start, max(blocks - start, 1))
    if signature:
        image[510:512] = b"\x55\xaa"
    return bytes(image)


def test_seal(work, flat_stage2):
    """Tests the seal command."""
    source = read(flat_stage2)
    body = source[64:]
    sealed = os.path.join(work, "stage2.sealed")
    status, _, error = tool("seal", flat_stage2, sealed)
    expect(status == 0, "seal: %s" % error)
    expected = stage2_header(body)
    expect(read(sealed) == expected, "seal: the header differs from the specified one")

    again = os.path.join(work, "stage2.sealed-again")
    expect(tool("seal", sealed, again)[0] == 0 and read(again) == expected, "seal: sealing twice")

    largest = os.path.join(work, "largest.in")
    write(largest, bytes(STAGE2_MAX))
    expect(tool("seal", largest, os.path.join(work, "largest.out"))[0] == 0, "seal: the largest image")

    same = os.path.join(work, "same.bin")
    shutil.copyfile(flat_stage2, same)
    status, _, error = tool("seal", same, same)
    expect(status == 1 and read(same) == source, "seal onto the input: %d %r" % (status, error))

    for label, data in (("too large", bytes(STAGE2_MAX + 1)), ("only a header", bytes(64)),
                        ("header place in use", b"\x01" + bytes(200))):
        bad = os.path.join(work, "seal-bad.in")
        out = os.path.join(work, "seal-bad-%s.out" % label.replace(" ", "-"))
        write(bad, data)
        status, _, error = tool("seal", bad, out)
        expect(status == 1 and error.count("\n") == 1, "seal: %s: status %d %r" % (label, status, error))
        expect(not os.path.exists(out), "seal: %s wrote an output" % label)

    status, _, error = tool("seal", flat_stage2, "/dev/null")
    expect(status == 1 and "not a regular file" in error, "seal: a device as output: %r" % error)
    status, _, error = tool("frobnicate")
    expect(status == 1 and error.count("\n") == 1, "usage error: %d %r" % (status, error))
    return sealed


def test_install(work, stage1_path, stage1_elf, sealed):
    """Tests the install command on a good image and on refusals."""
    stage1 = read(stage1_path)
    stage2 = read(sealed)
    image = os.path.join(work, "card.img")
    before = mbr_image()
    write(image, before)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, image)
    expect(status == 0, "install: %s" % error)
    after = read(image)

    expect(len(after) == len(before), "install changed the size")
    expected_header = struct.pack("<7I", 0x5442504D, 0, 32, 0xBF000000, 0, 0xBF000200, 0)
    expect(after[:28] == expected_header, "install: the ROM's header")
    expect(after[28:512] == before[28:512], "install: block 0 beyond the header changed")
    expect(after[512:512 + STAGE1_MAX] == stage1 + bytes(STAGE1_MAX - len(stage1)), "install: stage 1")
    padded = stage2 + bytes(-len(stage2) % BLOCK)
    for lba in (STAGE2_LBA, STAGE2_COPY_LBA):
        expect(after[lba * BLOCK:lba * BLOCK + len(padded)] == padded, "install: stage 2 at %d" % lba)
        expect(after[lba * BLOCK + len(padded):(lba + 992) * BLOCK] == bytes(992 * BLOCK - len(padded)),
               "install: the rest of the slot at %d changed" % lba)
    expect(after[2016 * BLOCK:] == before[2016 * BLOCK:], "install: blocks from 2016 on changed")

    status, output, error = tool("check", image)
    expect(status == 0 and "MPBT: ok" in output and output.count(": ok") == 3,
           "check of a good image: %d %r %r" % (status, output, error))

    second = bytearray(mbr_image())
    second[446 + 16 + 4] = 0x83
    second[446 + 16 + 8:446 + 16 + 12] = struct.pack("<I", 100)
    fourth = bytearray(mbr_image())
    fourth[446 + 48 + 4] = 0x82
    fourth[446 + 48 + 8:446 + 48 + 12] = struct.pack("<I", 2047)
    zero1 = os.path.join(work, "zero-stage1")
    write(zero1, bytes(STAGE1_MAX))
    refusals = [
        ("partition at 2047", mbr_image(start=2047), stage1_path, sealed),
        ("second partition early", bytes(second), stage1_path, sealed),
        ("fourth partition early", bytes(fourth), stage1_path, sealed),
        ("stage 1 is the ELF file", mbr_image(), stage1_elf, sealed),
        ("stage 1 all zeros", mbr_image(), zero1, sealed),
        ("protective MBR", mbr_image(start=1), stage1_path, sealed),
        ("no MBR signature", mbr_image(signature=False), stage1_path, sealed),
        ("small image", mbr_image()[:2047 * BLOCK], stage1_path, sealed),
    ]
    large1 = os.path.join(work, "large-stage1")
    write(large1, bytes(STAGE1_MAX + 1))
    large2 = os.path.join(work, "large-stage2")
    write(large2, stage2_header(bytes(STAGE2_MAX - 63)))
    empty1 = os.path.join(work, "empty-stage1")
    write(empty1, b"")
    unsealed = os.path.join(work, "unsealed-stage2")
    write(unsealed, bytes(600))
    refusals += [
        ("stage 1 too large", mbr_image(), large1, sealed),
        ("stage 1 empty", mbr_image(), empty1, sealed),
        ("stage 2 too large", mbr_image(), stage1_path, large2),
        ("stage 2 not sealed", mbr_image(), stage1_path, unsealed),
    ]
    for label, content, first, second in refusals:
        refused = os.path.join(work, "refused.img")
        write(refused, content)
        status, _, error = tool("install", "--stage1", first, "--stage2", second, refused)
        expect(status == 1 and error.count("\n") == 1, "install: %s: status %d %r" % (label, status, error))
        expect(read(refused) == content, "install: %s wrote to the image" % label)

    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, "/dev/null")
    expect(status == 1 and "not a regular file" in error, "install to a device: %r" % error)
    device_link = os.path.join(work, "device-link")
    if not os.path.lexists(device_link):
        os.symlink("/dev/null", device_link)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, device_link)
    expect(status == 1 and "not a regular file" in error, "install through a link to a device: %r" % error)
    target = os.path.join(work, "linked.img")
    write(target, mbr_image())
    file_link = os.path.join(work, "file-link")
    if not os.path.lexists(file_link):
        os.symlink(target, file_link)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, file_link)
    expect(status == 0 and os.path.islink(file_link) and tool("check", target)[0] == 0,
           "install through a link to a file: %d %r" % (status, error))
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed,
                            os.path.join(work, "missing.img"))
    expect(status == 1 and not os.path.exists(os.path.join(work, "missing.img")), "install to no image")

    # The largest stage 2 fills both slots exactly.
    big = os.path.join(work, "big-stage2")
    write(big, stage2_header(os.urandom(STAGE2_MAX - 64)))
    full = os.path.join(work, "full.img")
    write(full, mbr_image())
    expect(tool("install", "--stage1", stage1_path, "--stage2", big, full)[0] == 0, "install: largest stage 2")
    expect(tool("check", full)[0] == 0, "check: largest stage 2")
    return image


def test_order(work, stage1_path, sealed):
    """The slot holding a good stage 2 is written last; block 0 is last of all."""
    spec = importlib.util.spec_from_file_location("mp1_stage", TOOL)
    module = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(module)
    written = []
    original = module.write_at

    def recording(descriptor, offset, data):
        written.append(offset // BLOCK)
        original(descriptor, offset, data)

    module.write_at = recording
    image = os.path.join(work, "order.img")
    good = os.path.join(work, "card.img")
    for label, content, expected in (
            ("a good stage 2", read(good), [1024, 32, 1, 0]),
            ("a damaged stage 2", patched(read(good), STAGE2_LBA * BLOCK + 100, b"\x00\xff\x00\xff"),
             [32, 1024, 1, 0]),
            ("an empty card", mbr_image(), [32, 1024, 1, 0])):
        write(image, content)
        del written[:]
        module.install(stage1_path, sealed, image)
        expect(written == expected, "install order with %s: %r" % (label, written))


def patched(image, offset, data):
    """Returns a copy of the image with data at offset."""
    copy = bytearray(image)
    copy[offset:offset + len(data)] = data
    return bytes(copy)


def test_check(work, image_path, sealed):
    """Tests the check command on broken images."""
    good = read(image_path)
    body = read(sealed)[64:]
    path = os.path.join(work, "broken.img")

    def check_of(content):
        write(path, content)
        return tool("check", path)

    # The ROM's header.
    for label, offset, value in (("magic", 0, 0), ("start block", 4, 1), ("sector count 0", 8, 0),
                                 ("sector count 31", 8, 31), ("load unaligned", 12, 0xBF000002),
                                 ("load below the DDR", 12, 0x7FFFF000), ("load high word", 16, 1),
                                 ("entry outside", 20, 0xBF004000), ("entry at the load", 20, 0xBF000000),
                                 ("entry high word", 24, 1)):
        status, _, error = check_of(patched(good, offset, struct.pack("<I", value)))
        expect(status == 1 and "ROM:" in error, "check: ROM %s: %d %r" % (label, status, error))
    expect(check_of(good[:31 * BLOCK])[0] == 1, "check: an image that ends inside stage 1")
    for label, data in (("all zeros", bytes(STAGE1_MAX)), ("an ELF file", b"\x7fELF" + bytes(60))):
        status, _, error = check_of(patched(good, BLOCK, data))
        expect(status == 1 and "stage 1" in error, "check: stage 1 %s: %d %r" % (label, status, error))

    # The header of stage 2: each field wrong under a correct header checksum.
    cases = [
        ({"magic": 0x3353504D}, "bad magic"),
        ({"version": 2}, "unknown version"),
        ({"size": 64}, "bad size"),
        ({"size": 0}, "bad size"),
        ({"size": STAGE2_MAX + 1}, "bad size"),
        ({"entry": 60}, "bad entry"),
        ({"entry": 66}, "bad entry"),
        ({"entry": 64 + len(body)}, "bad entry"),
        ({"load_low": 0xBF030000}, "bad load address"),
        ({"load_high": 1}, "bad load address"),
        ({"payload_crc": 0}, "bad image checksum"),
    ]
    damaged = [(stage2_header(body, **changes), reason) for changes, reason in cases]
    head = bytearray(read(sealed))
    head[60] ^= 1
    damaged.append((bytes(head), "bad header checksum"))
    head = bytearray(read(sealed))
    head[24] ^= 1
    damaged.append((bytes(head), "bad header checksum"))
    head = bytearray(read(sealed))
    head[64 + len(body) // 2] ^= 1
    damaged.append((bytes(head), "bad image checksum"))

    for data, reason in damaged:
        first = patched(good, STAGE2_LBA * BLOCK, data)
        status, output, error = check_of(first)
        expect(status == 0 and "block 32: " + reason in output and "block 1024: ok" in output,
               "check: primary %s: %d %r %r" % (reason, status, output, error))
        status, output, error = check_of(patched(good, STAGE2_COPY_LBA * BLOCK, data))
        expect(status == 0 and "block 32: ok" in output and "block 1024: " + reason in output,
               "check: copy %s: %d %r %r" % (reason, status, output, error))
        status, output, error = check_of(patched(first, STAGE2_COPY_LBA * BLOCK, data))
        expect(status == 1 and "stage 2: %s; copy: %s" % (reason, reason) in error,
               "check: both %s: %d %r %r" % (reason, status, output, error))


def main():
    """Runs the whole test."""
    if len(sys.argv) > 1:
        work = os.path.abspath(sys.argv[1])
        os.makedirs(work, exist_ok=True)
    else:
        os.makedirs(os.path.join(ROOT, "build", "tmp"), exist_ok=True)
        work = tempfile.mkdtemp(prefix="mp1-stage.", dir=os.path.join(ROOT, "build", "tmp"))
    print("work directory: " + work)

    missing = []
    for name, path in (("clang", os.path.join(LLVM, "clang")), ("zcc", os.path.join(ZCC, "cc"))):
        if shutil.which(path) is None:
            missing.append("%s (%s)" % (name, path))
    if missing:
        print("SKIP: no " + ", ".join(missing))
        return 77

    scanner = build_rvcscan(work)
    built = {name: build(name, work, scanner) for name in ("clang", "zcc")}
    test_crc32(work)
    test_sd_model(work)
    for name, stages in built.items():
        if stages is None:
            continue
        part = os.path.join(work, name, "tool")
        os.makedirs(part, exist_ok=True)
        sealed = test_seal(part, stages["stage2"][1])
        image = test_install(part, stages["stage1"][1], stages["stage1"][0], sealed)
        test_order(part, stages["stage1"][1], sealed)
        test_check(part, image, sealed)

    print("%d checks, %d failed" % (checks, len(failures)))
    print("FAIL" if failures else "PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
