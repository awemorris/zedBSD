#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Tests, on the host, what the Moonphaser SoC v1 build takes from lumiere-gpu.

    /usr/bin/python3 -I tests/mp1-source-host-test.py WORKDIR BUILDDIR llvm|zcc

It checks that the boot loader's idea of the kernel (where it is linked, the
boot parameter record, zedbsd.cfg) is zedBSD's, that the SBI firmware and the
loader BUILDDIR holds (make PLATFORM=mp1 bootloader) are images the machine
can start (the last argument names the compiler that built them), that the
build takes only the files of the commit mk/platform-mp1/lumiere-gpu.sha256
lists and repairs a cache that has lost them, and that what is built from a
tree without the check is built again when the build goes back to the commit.
The last of these needs the toolchain under build/ and is skipped without it.

lumiere-gpu's source is taken from MP1_LUMIERE_DIR, or from the cache of the
build (make PLATFORM=mp1 firmware).  MP1_LUMIERE_GIT names a clone of
lumiere-gpu that has the commit, for the case of a git work tree; without it
MP1_LUMIERE_DIR is used when it is one, and the case is skipped otherwise.
WORKDIR is made if it is missing and nothing is removed from it: each run
makes a directory of its own in it.  The last line is PASS or FAIL; the status
is 77 when a tool or the source is missing.  It needs gcc, git, make, curl and
/usr/bin/python3.
"""

import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PYTHON = "/usr/bin/python3"
FIRMWARE_MK = (ROOT / "mk/platform-mp1/firmware.mk").read_text()
REVISION = re.search(r"^override MP1_LUMIERE_REVISION := ([0-9a-f]{40})$", FIRMWARE_MK, re.MULTILINE).group(1)
LISTED = {name: value for value, name in
          (line.split() for line in (ROOT / "mk/platform-mp1/lumiere-gpu.sha256").read_text().splitlines())}
LUMIERE = Path(os.environ.get("MP1_LUMIERE_DIR") or ROOT / "build/sources/firmware/lumiere-gpu" / REVISION).resolve()
STAGE_TOOL = LUMIERE / "fw/mp1-bootloader/tools/mp1-stage.py"

FAILURES = []
CHECKS = [0]


def check(condition, what):
    """Counts one check and notes it when it fails."""
    CHECKS[0] += 1
    if not condition:
        FAILURES.append(what)
        print("FAIL: %s" % what)


def run(command, timeout=600, env=None):
    """Runs a command and returns its result."""
    return subprocess.run([str(part) for part in command], capture_output=True, timeout=timeout, env=env)


def compile_program(work, name, source, includes, others=()):
    """Builds a host program from source and returns its path, or None."""
    path = work / (name + ".c")
    path.write_text(source)
    program = work / name
    command = ["gcc", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
               "-fno-sanitize-recover=all"]
    for include in includes:
        command += ["-I", include]
    result = run(command + [path, *others, "-o", program])
    check(result.returncode == 0, "%s builds: %s" % (name, result.stderr.decode(errors="replace")))
    return program if result.returncode == 0 else None


# The kernel's contract.

VALUES = """
#include <stddef.h>
#include <stdio.h>

#include %s
#include %s

#define SHOW(name, value) printf("%%s %%llu\\n", name, (unsigned long long)(value))
#define OFFSET(field) offsetof(struct kern_boot_parameter_record, field)

int main(void)
{
	SHOW("link virtual base", RISCV64_KERNEL_LINK_VIRT_BASE);
	SHOW("link physical start", RISCV64_KERNEL_LINK_PHYS_START);
	SHOW("kernel bytes at most", RISCV64_KERNEL_MAX_BYTES);
	SHOW("kernel alignment", RISCV64_KERNEL_PHYS_ALIGN);
	SHOW("kernel limit", RISCV64_KERNEL_PHYS_LIMIT);
	SHOW("text at most", KERN_BOOT_PARAMETERS_TEXT_MAX);
	SHOW("text storage", KERN_BOOT_PARAMETERS_STORAGE_SIZE);
	SHOW("record magic", KERN_BOOT_PARAMETER_RECORD_MAGIC);
	SHOW("record version", KERN_BOOT_PARAMETER_RECORD_VERSION);
	SHOW("record text flag", KERN_BOOT_PARAMETER_RECORD_FLAG_TEXT);
	SHOW("record header size", KERN_BOOT_PARAMETER_RECORD_HEADER_SIZE);
	SHOW("record size", KERN_BOOT_PARAMETER_RECORD_SIZE);
	SHOW("record bytes", sizeof(struct kern_boot_parameter_record));
	SHOW("magic offset", OFFSET(magic));
	SHOW("version offset", OFFSET(version));
	SHOW("size offset", OFFSET(size));
	SHOW("flags offset", OFFSET(flags));
	SHOW("length offset", OFFSET(length));
	SHOW("reserved offset", OFFSET(reserved));
	SHOW("text offset", OFFSET(text));
	return 0;
}
"""


def test_contract(work):
    """The loader's kernel placement and boot parameter record are zedBSD's."""
    loader = compile_program(work, "contract-loader", VALUES % ('"riscv64-kernel-image.h"', '"boot-parameters.h"'),
                             [LUMIERE / "fw/mp1-bootloader"])
    kernel = compile_program(work, "contract-kernel",
                             VALUES % ('"bootloader/include/riscv64-kernel-image.h"', "<kern/boot.h>"),
                             [ROOT / "include", ROOT])
    if loader is None or kernel is None:
        return
    of_loader = run([loader]).stdout.decode().splitlines()
    of_kernel = run([kernel]).stdout.decode().splitlines()
    check(len(of_loader) == 20 and of_loader == of_kernel,
          "contract: the loader's %r, zedBSD's %r" % (sorted(set(of_loader) - set(of_kernel)),
                                                    sorted(set(of_kernel) - set(of_loader))))


PARSE = r"""
#include <stdio.h>

#include "zedbsd-config.h"

int main(int argc, char **argv)
{
	static struct zbl_uefi_kern_config config;
	static unsigned char data[8192];
	enum zbl_uefi_kern_config_result result;
	unsigned line;
	size_t size;
	FILE *file;

	if (argc != 2)
		return 2;
	file = fopen(argv[1], "rb");
	if (file == NULL)
		return 1;
	size = fread(data, 1U, sizeof(data), file);
	fclose(file);
	result = zbl_uefi_kern_config_parse(&config, data, size, "4D50-3146", 10U, &line);
	printf("%s\n%s\n%u\n", zbl_uefi_kern_config_result_name(result), config.kernel_path,
	       (unsigned)config.parameter_record.length);
	fwrite(config.parameter_record.text, 1U, config.parameter_record.length, stdout);
	return 0;
}
"""


def config_cases():
    """Returns (name, contents, what the loader's parser says)."""
    kernel = b"kernel=vmunix\n"
    long_line = b"a=" + b"b" * 509 + b"\n"
    cases = [
        ("one line", kernel, "ok"),
        ("CR LF and a slash", b"kernel=/vmunix\r\n\r\ncpus=1\r\n", "ok"),
        ("capitals", b"kernel=VMUNIX", "ok"),
        ("64 lines", kernel + b"\n" * 63, "ok"),
        ("65 lines", kernel + b"\n" * 64, "too-many-lines"),
        ("a line of 511", kernel + long_line, "ok"),
        ("a line of 512", kernel + b"a=" + b"b" * 510 + b"\n", "line-too-long"),
        ("raw swaps and boot0:", kernel + b"swap0=PARTUUID=7a656442-5244-4b76-a172-6d7031707433\nswap1=/dev/sd0c\n"
         b"overlay-root=boot0:../x\nswap2=swap.bin\n", "ok"),
        # 20 bytes of boot0=UUID=4D50-3146, five times a space and 511, and a
        # space and 490: 3071.
        ("a command line of 3071", kernel + long_line * 5 + b"a=" + b"b" * 488 + b"\n", "ok"),
        ("a command line of 3072", kernel + long_line * 5 + b"a=" + b"b" * 489 + b"\n", "parameters-too-long"),
        # The same with swap0=f last, which becomes the 13 bytes swap0=boot0:f:
        # 20 + 2560 + (1 + 476) + (1 + 13) = 3071.
        ("3071 with boot0:", kernel + long_line * 5 + b"a=" + b"b" * 474 + b"\nswap0=f\n", "ok"),
        ("3072 with boot0:", kernel + long_line * 5 + b"a=" + b"b" * 475 + b"\nswap0=f\n", "parameters-too-long"),
        ("a blank", kernel + b"a=b c\n", "invalid-character"),
        ("a byte outside ASCII", kernel + b"a=\xc3\xa9\n", "invalid-character"),
        ("a CR at the very end", kernel + b"a=b\r", "invalid-line-ending"),
        ("a CR inside a line", kernel + b"a=b\rc\n", "invalid-line-ending"),
        ("no kernel=", b"cpus=1\n", "missing-kernel"),
        ("two kernel=", kernel + kernel, "duplicate-kernel"),
        ("another kernel", b"kernel=other\n", "ok"),
        ("a kernel in a directory", b"kernel=a/vmunix\n", "ok"),
        ("two slashes", b"kernel=//vmunix\n", "invalid-kernel-path"),
        ("an overlay with ..", kernel + b"overlay-root=a/../b\n", "invalid-parameter-path"),
        ("an overlay of /", kernel + b"overlay-data=/\n", "invalid-parameter-path"),
        ("a swap with //", kernel + b"swap3=a//b\n", "invalid-parameter-path"),
        ("no name", kernel + b"=x\n", "malformed-line"),
        ("no value", kernel + b"x=\n", "malformed-line"),
    ]
    for character in b"\"'#;\\":
        cases.append(("the character %c" % character, kernel + b"a=b%cc\n" % character, "unsupported-syntax"))
    return cases


def test_config(work):
    """The loader's parser of zedbsd.cfg reads as zedBSD's does."""
    loader = compile_program(work, "parse-loader", PARSE, [LUMIERE / "fw/mp1-bootloader"],
                             [LUMIERE / "fw/mp1-bootloader/zedbsd-config.c"])
    zedbsd = compile_program(work, "parse-zedbsd", PARSE, [ROOT / "bootloader/uefi", ROOT],
                             [ROOT / "bootloader/uefi/zedbsd-config.c"])
    if loader is None or zedbsd is None:
        return
    for number, (name, contents, expected) in enumerate(config_cases()):
        config = work / ("%d.cfg" % number)
        config.write_bytes(contents)
        of_loader = run([loader, config], 60).stdout
        of_zedbsd = run([zedbsd, config], 60).stdout
        check(of_loader.split(b"\n")[0] == expected.encode(),
              "config, %s: the loader's parser says %r" % (name, of_loader[:80]))
        check(of_loader == of_zedbsd, "config, %s: the parsers differ" % name)
        if name.startswith("a command line of 3071") or name.startswith("3071 with"):
            check(of_loader.split(b"\n")[2] == b"3071", "config, %s: a command line of 3071" % name)


# The built images.


def read_elf(path):
    """Returns the flags, the entry, the symbols by name, the undefined names
    and the loaded sections of a 64-bit little-endian ELF file for RISC-V, or
    None."""
    data = path.read_bytes()
    if len(data) < 64 or data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 243:
        return None
    flags = struct.unpack_from("<I", data, 48)[0]
    entry, table = struct.unpack_from("<Q", data, 24)[0], struct.unpack_from("<Q", data, 40)[0]
    size, count = struct.unpack_from("<HH", data, 58)
    sections = [struct.unpack_from("<IIQQQQIIQQ", data, table + index * size) for index in range(count)]
    symbols, undefined, loaded = {}, [], []
    for _, kind, flags, address, offset, length, link, *_ in sections:
        if flags & 2 and kind != 8:
            loaded.append((address, data[offset:offset + length]))
        if kind != 2:
            continue
        strings = data[sections[link][4]:sections[link][4] + sections[link][5]]
        for at in range(offset + 24, offset + length, 24):
            name_at, _, _, section, value, _ = struct.unpack_from("<IBBHQQ", data, at)
            name = strings[name_at:strings.index(b"\0", name_at)].decode()
            if section == 0:
                undefined.append(name)
            elif name:
                symbols[name] = value
    return flags, entry, symbols, undefined, loaded


def test_images(work, build, toolchain):
    """The firmware and both stages are images the machine can start."""
    firmware = build / "sbi/firmware.elf"
    stage1 = build / "mp1-loader/stage1.elf"
    stage2 = build / "mp1-loader/stage2.elf"
    flat = {firmware: build / "sbi/firmware.bin", stage1: build / "mp1-loader/stage1.bin",
            stage2: build / "mp1-loader/stage2.bin"}
    missing = [str(path) for pair in flat.items() for path in pair if not path.is_file()]
    check(not missing, "images: missing %s" % ", ".join(missing))
    if missing:
        return
    # The harts have no compressed instructions.  An image of llvm's has only
    # instructions in its executable sections, and lumiere-gpu's
    # no-compressed.py looks at each of them.  zcc puts the tables of its
    # switches there too, so its images are read by the tree's rvcscan, which
    # tells the tables from the instructions by their mapping symbols.
    if toolchain == "llvm":
        result = run([PYTHON, "-I", LUMIERE / "fw/mp1-common/no-compressed.py", firmware, stage1, stage2], 60)
        check(result.returncode == 0, "images: compressed instructions: %s" % result.stderr.decode(errors="replace"))
    else:
        scanner = work / "rvcscan"
        result = run(["gcc", "-std=c89", "-pedantic", "-D_POSIX_C_SOURCE=200809L", "-g", "-Wall", "-Wextra",
                      "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                      ROOT / "userland/base/cc/tests/rvcscan.c", "-o", scanner])
        check(result.returncode == 0, "images: rvcscan builds: %s" % result.stderr.decode(errors="replace"))
        if result.returncode == 0:
            result = run([scanner, "--linked", firmware, stage1, stage2], 60)
            check(result.returncode == 0, "images: compressed instructions: %s%s"
                  % (result.stdout.decode(errors="replace"), result.stderr.decode(errors="replace")))

    # The entry, the most bytes of the flat image, and the ends of bss and of
    # the stack: the firmware's below the device tree, the stages' in their
    # memory.
    expected = {firmware: (0x80000000, 1048576), stage1: (0xBF000200, 31 * 512), stage2: (0xBF020040, 491520)}
    for elf, (start, most) in expected.items():
        name = elf.name
        image = read_elf(elf)
        check(image is not None, "%s: not a little-endian ELF64 file for RISC-V" % name)
        if image is None:
            continue
        flags, entry, symbols, undefined, loaded = image
        check(not flags & 1, "%s: e_flags 0x%x has the compressed instruction bit" % (name, flags))
        check(not undefined or undefined == [""] * len(undefined), "%s: undefined %r" % (name, undefined))
        check(entry == start and symbols.get("_start") == start,
              "%s: entry 0x%x, _start 0x%x" % (name, entry, symbols.get("_start", 0)))
        word = next((part[start - address:start - address + 4] for address, part in loaded
                     if address <= start < address + len(part)), b"")
        check(len(word) == 4 and word[0] & 3 == 3, "%s: the first instruction %r" % (name, word))
        check(flat[elf].stat().st_size <= most, "%s: %d bytes" % (name, flat[elf].stat().st_size))
        bss = symbols.get("__bss_start", 0), symbols.get("__bss_end", 0)
        check(start < bss[0] <= bss[1], "%s: bss 0x%x to 0x%x" % (name, *bss))
        if elf == firmware:
            stacks = symbols.get("__stacks_start", 0)
            check(bss[1] <= stacks and stacks + 8 * 4096 <= 0x80100000, "%s: the stacks at 0x%x" % (name, stacks))
        elif elf == stage1:
            check(bss[0] >= 0xBF004000 and bss[1] <= 0xBF00F000 and symbols.get("__stack_top") == 0xBF010000,
                  "%s: bss 0x%x to 0x%x" % (name, *bss))
        else:
            check(bss[1] <= 0xBF100000 and symbols.get("__stack_top") == 0xBF110000,
                  "%s: bss ends at 0x%x" % (name, bss[1]))

    # The stages go on a card of 3 MiB with one partition from block 2048.
    card = work / "stages.img"
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0x0C, b"\xff\xff\xff", 2048, 4096)
    mbr[510:512] = b"\x55\xaa"
    with card.open("wb") as stream:
        stream.write(mbr)
        stream.truncate(3 * 1024 * 1024)
    result = run([PYTHON, "-I", STAGE_TOOL, "install", "--stage1", flat[stage1], "--stage2", flat[stage2], card], 60)
    check(result.returncode == 0, "stages: install: %s" % result.stderr.decode(errors="replace"))
    result = run([PYTHON, "-I", STAGE_TOOL, "check", card], 60)
    lines = result.stdout.decode().splitlines()
    check(result.returncode == 0 and lines == ["MPBT: ok", "stage 2 at block 96: ok", "stage 2 at block 1056: ok",
                                               "header copy at block 64: ok", "partition table: ok"],
          "stages: check: %r %s" % (lines, result.stderr.decode(errors="replace")))
    written = card.read_bytes()
    first, second = flat[stage1].read_bytes(), flat[stage2].read_bytes()
    check(written[65 * 512:96 * 512] == first.ljust(31 * 512, b"\0"), "stages: stage 1 on the card")
    check(written[96 * 512:96 * 512 + len(second)] == second, "stages: stage 2 on the card")


# What the build takes from lumiere-gpu.


def copy_listed(target):
    """Copies the listed files of the source into target."""
    for name in LISTED:
        path = target / name
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(LUMIERE / name, path)
    return target


def download(work, name, tree, wrapper=()):
    """Runs the platform's download with its own cache; returns the result and
    the cache's directory of the commit."""
    config = work / "config.mk"
    config.write_bytes(b"")
    cache = work / (name + "-cache")
    environment = {key: value for key, value in os.environ.items()
                   if key not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL") and not key.startswith("MP1_")}
    command = [*wrapper, "make", "-j4", "--no-print-directory", "-C", ROOT, "-f", "mk/platform-mp1/Makefile",
               "download",
               "PLATFORM=mp1", "ZEDBSD_CONFIGMK=%s" % config, "KERNEL_LTO=full",
               "MP1_LUMIERE_CACHE_ROOT=%s" % cache, "MP1_LUMIERE_TREE=%s" % tree, "BUILD=%s" % (work / name)]
    return run(command, 600, environment), cache / REVISION


def check_taken(result, directory, name):
    """The download passed and the cache holds exactly the listed contents."""
    check(result.returncode == 0, "%s: %s" % (name, result.stderr.decode(errors="replace")))
    if result.returncode != 0:
        return
    check((directory / ".verified").is_file(), "%s: verified" % name)
    wrong = [path for path, value in LISTED.items()
             if not (directory / path).is_file() or hashlib.sha256((directory / path).read_bytes()).hexdigest() != value]
    check(not wrong, "%s: not the listed files: %s" % (name, wrong))


def check_refused(result, directory, name, message):
    """The download failed with the message and nothing entered the cache."""
    check(result.returncode != 0 and message in result.stderr.decode(errors="replace").splitlines(),
          "%s: status %d: %s" % (name, result.returncode, result.stderr.decode(errors="replace")))
    check(not (directory / ".verified").exists() and not any((directory / path).exists() for path in LISTED),
          "%s: nothing in the cache" % name)
    check(not list(directory.parent.glob("*.tmp.*")), "%s: no temporary directory left" % name)


def offline():
    """Returns the wrapper that runs a command without a network, or None."""
    if shutil.which("unshare") and run(["unshare", "-rn", "true"], 60).returncode == 0:
        return ("unshare", "-rn")
    return None


def times(directory):
    """Returns the modification time of every listed file in directory."""
    return {name: (directory / name).stat().st_mtime for name in LISTED}


def test_cache(work, tree):
    """A cache that holds the listed contents is used as it is, whatever the
    times say; one that lost them is filled again."""
    wrapper = offline()
    if wrapper is None:
        print("skipped: the cache: unshare -rn cannot be used")
        return
    result, directory = download(work, "cache", tree)
    check_taken(result, directory, "cache, filled")
    if result.returncode != 0:
        return

    # Files older than the list, and no tree and no network.
    old = 1000.0
    for name in [*LISTED, ".verified"]:
        os.utime(directory / name, (old, old))
    check_taken(*download(work, "cache", "", wrapper), "cache older than the list, no network")
    check(set(times(directory).values()) == {old}, "cache older than the list: a file was written again")

    # One file moved aside and one with a changed byte.
    lost, changed = "fw/mp1-sbi/uart.c", "fw/mp1-sbi/main.c"
    (directory / lost).rename(directory / (lost + ".aside"))
    data = (directory / changed).read_bytes()
    (directory / changed).write_bytes(bytes([data[0] ^ 1]) + data[1:])
    result, _ = download(work, "cache", "", wrapper)
    check(result.returncode != 0 and b"mp1: cannot fetch the boot loader's source" in result.stderr,
          "cache broken, no tree: status %d: %s" % (result.returncode, result.stderr.decode(errors="replace")))
    check_taken(*download(work, "cache", tree, wrapper), "cache broken, filled from the tree")
    if (directory / lost).is_file():
        rewritten = sorted(name for name, when in times(directory).items() if when != old)
        check(rewritten == sorted([lost, changed]), "cache broken: written again: %s" % rewritten)


def git_source():
    """Returns a lumiere-gpu clone with the commit, or None."""
    named = os.environ.get("MP1_LUMIERE_GIT")
    source = Path(named).resolve() if named else LUMIERE
    result = run(["git", "-C", source, "rev-parse", "--show-prefix"], 60)
    if result.returncode != 0 or result.stdout.strip():
        return None
    return source if run(["git", "-C", source, "cat-file", "-e", REVISION + "^{commit}"], 60).returncode == 0 else None


def test_fetch(work):
    """The build takes the listed contents and nothing else."""
    tree = copy_listed(work / "tree")
    check_taken(*download(work, "good", tree), "a copy of the source")

    changed = copy_listed(work / "changed")
    path = changed / "fw/mp1-sbi/main.c"
    data = path.read_bytes()
    path.write_bytes(bytes([data[0] ^ 1]) + data[1:])
    check_refused(*download(work, "changed-one", changed), "one byte changed",
                  "mp1: fw/mp1-sbi/main.c is not the one of lumiere-gpu %s. Fetch it with \"make PLATFORM=mp1 "
                  "firmware\" and a network, or give an MP1_LUMIERE_TREE that has this commit." % REVISION)

    nothing = work / "nothing"
    check_refused(*download(work, "missing", nothing), "no source there",
                  "mp1: MP1_LUMIERE_TREE=%s has no fw/mp1-bootloader. Give a checkout of lumiere-gpu, or leave "
                  "MP1_LUMIERE_TREE out to fetch commit %s." % (nothing, REVISION))

    test_cache(work, tree)

    if offline() is not None:
        check_refused(*download(work, "offline", "", offline()), "no network",
                      "mp1: cannot fetch the boot loader's source (lumiere-gpu %s). Run \"make PLATFORM=mp1 "
                      "firmware\" once with a network, or give MP1_LUMIERE_TREE=/path/to/lumiere-gpu, a clone that "
                      "has this commit." % REVISION)
    else:
        print("skipped: no network: unshare -rn cannot be used")

    source = git_source()
    if source is None:
        print("skipped: a git work tree: no clone with the commit (MP1_LUMIERE_GIT)")
        return
    # A clone that has another branch checked out and a changed file: the
    # commit's files are taken.
    clone = work / "clone"
    for command in (["clone", "--quiet", "--shared", "--no-checkout", source, clone],
                    ["-C", clone, "branch", "-f", "other", REVISION + "~1"],
                    ["-C", clone, "symbolic-ref", "HEAD", "refs/heads/other"]):
        result = run(["git", *command], 600)
        check(result.returncode == 0, "git %s: %s" % (command[0], result.stderr.decode(errors="replace")))
    changed_file = clone / "fw/mp1-sbi/main.c"
    changed_file.parent.mkdir(parents=True, exist_ok=True)
    changed_file.write_bytes(b"changed\n")
    check_taken(*download(work, "git", clone), "a git work tree")


def missing_tools(toolchain):
    """Returns the files of the compiler's toolchain that are not built."""
    needed = [ROOT / "build/llvm/bin" / name for name in ("clang", "ld.lld", "llvm-objcopy")]
    if toolchain == "zcc":
        needed.append(ROOT / "build/zcc/.cc-stamp")
    return [str(path) for path in needed if not path.exists()]


def test_unverified(work, toolchain):
    """What is built from a tree without the check is built again when the build
    goes back to the commit, and a changed cache is repaired before anything is
    compiled from it."""
    missing = missing_tools(toolchain)
    if missing:
        print("skipped: an unverified tree and back: no %s" % ", ".join(missing))
        return

    good = copy_listed(work / "round-good")
    other = copy_listed(work / "round-other")
    marker = b"mp1-round-trip"
    with (other / "fw/mp1-bootloader/stage2.c").open("ab") as stream:
        stream.write(b'\nconst char mp1_round_trip[] = "%s";\n' % marker)

    config = work / "round-config.mk"
    config.write_bytes(b"")
    build = work / "round-build"
    cache = work / "round-cache"
    environment = {key: value for key, value in os.environ.items()
                   if key not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL") and not key.startswith("MP1_")}
    environment["ZEDBSD_DIRECT_PYTHON"] = "1"

    def make(name, tree, *more):
        """Builds the loader and returns the number of files compiled and
        stage 2, or None when the build fails."""
        command = ["make", "-j4", "--no-print-directory", "-C", ROOT, "-f", "mk/platform-mp1/Makefile",
                   "bootloader-platform", "PLATFORM=mp1", "ZEDBSD_CONFIGMK=%s" % config, "BUILD=%s" % build,
                   "HOST_CC=cc", "HOST_CXX=c++", "PYTHON=%s" % PYTHON, "VERSION=1.0.0", "KERNEL_LTO=full",
                   "TOPLEVEL_BUILD=1", "KERNEL_TOOLCHAIN=%s" % toolchain, "MP1_LUMIERE_CACHE_ROOT=%s" % cache,
                   "MP1_LUMIERE_TREE=%s" % tree, *more]
        result = run(command, 1800, environment)
        check(result.returncode == 0, "%s: %s" % (name, result.stderr.decode(errors="replace")))
        if result.returncode != 0:
            return None
        compiled = len(re.findall(rb"^  (?:CC|AS) ", result.stdout, re.MULTILINE))
        return compiled, (build / "mp1-loader/stage2.bin").read_bytes()

    first = make("round trip, verified", good)
    if first is None:
        return
    check(first[0] > 0 and marker not in first[1], "round trip: the first build compiled %d" % first[0])
    unverified = make("round trip, unverified", other, "MP1_LUMIERE_UNVERIFIED=y")
    if unverified is None:
        return
    check(unverified[0] == first[0] and marker in unverified[1],
          "round trip: the unverified build compiled %d of %d" % (unverified[0], first[0]))
    back = make("round trip, back", good)
    if back is None:
        return
    check(back == first, "round trip: back compiled %d and stage 2 %s"
          % (back[0], "is the same" if back[1] == first[1] else "differs"))
    again = make("round trip, again", good)
    if again is None:
        return
    check(again == (0, first[1]), "round trip: a second build compiled %d" % again[0])

    # A changed file of the cache is never compiled: it would not get past the
    # compiler.
    directory = cache / REVISION
    with (directory / "fw/mp1-bootloader/stage2.c").open("ab") as stream:
        stream.write(b"\n#error changed\n")
    repaired = make("round trip, changed cache", good)
    if repaired is None:
        return
    check(repaired[1] == first[1], "round trip: stage 2 after a repaired cache")
    wrong = [path for path, value in LISTED.items()
             if hashlib.sha256((directory / path).read_bytes()).hexdigest() != value]
    check(not wrong, "round trip: the repaired cache: %s" % wrong)


def main():
    if len(sys.argv) != 4 or sys.argv[3] not in ("llvm", "zcc"):
        print("usage: %s WORKDIR BUILDDIR llvm|zcc" % sys.argv[0], file=sys.stderr)
        print("FAIL: the compiler of BUILDDIR's images is not given")
        return 1
    for name in ("gcc", "git", "make", "curl", PYTHON):
        if shutil.which(name) is None:
            print("SKIP: no %s" % name)
            return 77
    if not (LUMIERE / "fw/mp1-bootloader").is_dir():
        print("SKIP: no lumiere-gpu source in %s; run \"make PLATFORM=mp1 firmware\" or set MP1_LUMIERE_DIR" % LUMIERE)
        return 77

    top = Path(sys.argv[1]).resolve()
    top.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="run-", dir=top))
    os.environ["TMPDIR"] = str(work)

    test_contract(work)
    test_config(work)
    test_images(work, Path(sys.argv[2]).resolve(), sys.argv[3])
    test_fetch(work)
    test_unverified(work, sys.argv[3])

    print("%d checks in %s" % (CHECKS[0], work))
    if FAILURES:
        print("FAIL: %d checks failed" % len(FAILURES))
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
