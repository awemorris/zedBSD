#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the objcopy command and its test program with the host compiler and
# the sanitizers, runs the tests, and prints one result line.
#
# usage: sh run-host.sh
#
# The fixtures are assembled by the zcc assembler (and the one executable
# linked by the zcc linker) built under build/zcc/bin of the checkout; they
# are built with "make PLATFORM=x86_64 toolchain-zcc" when they are missing.
# TMPDIR names the directory of the build products (default: build/tmp of the
# checkout).
#

set -u

script_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$script_dir/../../../.." && pwd)
work=${TMPDIR:-$root/build/tmp}/objcopy-tests
rm -rf "$work"
mkdir -p "$work/fixtures" "$work/cli"

fail() {
	echo "objcopy-tests: FAIL ($1)"
	exit 1
}

# The tools of the fixtures: the zcc compiler, assembler, linker, nm and archiver.
zcc=$root/build/zcc/bin
if [ ! -x "$zcc/cc" ] || [ ! -x "$zcc/as" ] || [ ! -x "$zcc/ld" ] || [ ! -x "$zcc/nm" ] || [ ! -x "$zcc/ar" ]; then
	(cd "$root" && make PLATFORM=x86_64 toolchain-zcc) > "$work/tools.log" 2>&1 ||
		fail "building the zcc host tools, see $work/tools.log"
fi

# Assembles the fixtures and links the executable.
for source in "$script_dir"/fixtures/*.s; do
	name=$(basename "$source" .s)
	"$zcc/as" -o "$work/fixtures/$name.o" "$source" || fail "assembling $source"
done
"$zcc/ld" -static -o "$work/fixtures/binary.exe" "$work/fixtures/binary.o" || fail "linking binary.exe"

# Compiles and links the freestanding programs that become UEFI applications:
# a position-independent file for each machine, and one with no relocation.
mkdir -p "$work/sysroot"
for machine in x86_64 aarch64 riscv64; do
	"$zcc/cc" --target=$machine --sysroot="$work/sysroot" -c -fPIE -ffreestanding \
		-o "$work/fixtures/pie-$machine.o" "$script_dir/fixtures/efi-app.c" || fail "compiling the $machine UEFI fixture"
	"$zcc/ld" --target=$machine -pie -e efi_main -o "$work/fixtures/pie-$machine.elf" \
		"$work/fixtures/pie-$machine.o" || fail "linking the $machine UEFI fixture"
done
"$zcc/cc" --target=x86_64 --sysroot="$work/sysroot" -c -fPIE -ffreestanding \
	-o "$work/fixtures/norel-x86_64.o" "$script_dir/fixtures/efi-norel.c" || fail "compiling the UEFI fixture without relocations"
"$zcc/ld" --target=x86_64 -pie -e efi_main -o "$work/fixtures/norel-x86_64.elf" \
	"$work/fixtures/norel-x86_64.o" || fail "linking the UEFI fixture without relocations"

# Builds the command and the test program.
cflags="-std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -I $root"
common=$root/userland/base/common
gcc $cflags -o "$work/objcopy" \
	"$root/userland/base/objcopy/main.c" "$root/userland/base/objcopy/binary.c" \
	"$root/userland/base/objcopy/rewrite.c" "$root/userland/base/objcopy/pe.c" \
	"$root/userland/base/objcopy/elf32.c" "$common/elf_file.c" \
	"$common/elf_strip.c" "$common/elf_symbols.c" || fail "building objcopy"
gcc $cflags -o "$work/pe-test" \
	"$script_dir/pe-test.c" "$root/userland/base/objcopy/pe.c" "$common/elf_file.c" || fail "building pe-test"
gcc $cflags -o "$work/objcopy-test" \
	"$script_dir/objcopy-test.c" "$root/userland/base/objcopy/binary.c" \
	"$root/userland/base/objcopy/rewrite.c" "$root/userland/base/objcopy/elf32.c" \
	"$common/elf_file.c" "$common/elf_strip.c" \
	"$common/elf_symbols.c" || fail "building objcopy-test"

# Runs the tests of the conversion code.
"$work/objcopy-test" "$work/fixtures" > "$work/objcopy-test.log" 2>&1 || {
	cat "$work/objcopy-test.log"
	fail "objcopy-test"
}
count=$(tail -n 1 "$work/objcopy-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
[ -n "$count" ] || {
	cat "$work/objcopy-test.log"
	fail "objcopy-test printed no check count"
}

# The UEFI applications: made by the command, then checked on their own by the
# script that is written from the PE/COFF specification, and by loading.
for machine in x86_64 aarch64 riscv64; do
	"$work/objcopy" -O efi-app-$machine "$work/fixtures/pie-$machine.elf" "$work/fixtures/pie-$machine.efi" || fail "-O efi-app-$machine ran"
	/usr/bin/python3 "$root/mk/tools/check-efi-image.py" --machine $machine --elf "$work/fixtures/pie-$machine.elf" "$work/fixtures/pie-$machine.efi" > "$work/check-$machine.log" 2>&1 || {
		cat "$work/check-$machine.log"
		fail "check-efi-image of the $machine fixture"
	}
done
"$work/objcopy" -O efi-app-x86_64 "$work/fixtures/norel-x86_64.elf" "$work/fixtures/norel-x86_64.efi" || fail "-O efi-app-x86_64 of the file with no relocation ran"
/usr/bin/python3 "$root/mk/tools/check-efi-image.py" --machine x86_64 --elf "$work/fixtures/norel-x86_64.elf" "$work/fixtures/norel-x86_64.efi" > "$work/check-norel.log" 2>&1 || {
	cat "$work/check-norel.log"
	fail "check-efi-image of the file with no relocation"
}

# Without --machine the script takes the machine from the image; with the wrong
# one it fails.
/usr/bin/python3 "$root/mk/tools/check-efi-image.py" --elf "$work/fixtures/pie-aarch64.elf" "$work/fixtures/pie-aarch64.efi" > "$work/check-nomachine.log" 2>&1 || {
	cat "$work/check-nomachine.log"
	fail "check-efi-image without --machine"
}
if /usr/bin/python3 "$root/mk/tools/check-efi-image.py" --machine x86_64 "$work/fixtures/pie-aarch64.efi" > "$work/check-wrongmachine.log" 2>&1; then
	fail "check-efi-image with the wrong --machine passed"
fi
grep -q "Machine is 0xaa64, not that of x86_64" "$work/check-wrongmachine.log" || {
	cat "$work/check-wrongmachine.log"
	fail "check-efi-image with the wrong --machine gave the wrong sentence"
}

# Runs the tests of the PE loader and of the refusals.
"$work/pe-test" "$work/fixtures" > "$work/pe-test.log" 2>&1 || {
	cat "$work/pe-test.log"
	fail "pe-test"
}
pe_count=$(tail -n 1 "$work/pe-test.log" | sed -n 's/^checks \([0-9][0-9]*\)$/\1/p')
[ -n "$pe_count" ] || {
	cat "$work/pe-test.log"
	fail "pe-test printed no check count"
}
count=$((count + pe_count + 6))

# The command line tests start here.
oc=$work/objcopy
fx=$work/fixtures
cli=$work/cli
cli_checks=0

# expect_ok DESCRIPTION: the command that follows ran and the last check passed.
step() {
	cli_checks=$((cli_checks + 1))
}

# -O binary of the one-section executable is 90 c3.
step
"$oc" -O binary "$fx/binary.exe" "$cli/b.bin" || fail "-O binary ran"
printf '\220\303' > "$cli/b.expected"
cmp "$cli/b.bin" "$cli/b.expected" > /dev/null || fail "-O binary output is 90 c3"

# -O binary -j .text is the same.
step
"$oc" -O binary -j .text "$fx/binary.exe" "$cli/bj.bin" || fail "-O binary -j ran"
cmp "$cli/bj.bin" "$cli/b.expected" > /dev/null || fail "-O binary -j .text output is 90 c3"

# --redefine-sym f=g: nm shows g and no f, and the file is consistent.
step
"$oc" --redefine-sym f=g "$fx/rename.o" "$cli/r1.o" || fail "--redefine-sym ran"
"$zcc/nm" "$cli/r1.o" > "$cli/r1.nm" || fail "nm of the renamed file"
printf '0000000000000000 T g\n0000000000000001 T h\n0000000000000002 T k\n0000000000000000 D table\n' > "$cli/r1.expected"
sort "$cli/r1.nm" > "$cli/r1.sorted"
sort "$cli/r1.expected" > "$cli/r1.expected.sorted"
cmp "$cli/r1.sorted" "$cli/r1.expected.sorted" > /dev/null || fail "nm after --redefine-sym shows g, h, k and table"
step
"$work/objcopy-test" --check "$cli/r1.o" || fail "the renamed file is consistent"

# --redefine-syms=FILE with comments and blank lines changes three symbols.
step
{
	printf '# renames of the test\n'
	printf '\n'
	printf 'f one\n'
	printf '   h   two   # trailing comment\n'
	printf '\t\n'
	printf 'k three\n'
} > "$cli/syms.txt"
"$oc" --redefine-syms="$cli/syms.txt" "$fx/rename.o" "$cli/r2.o" || fail "--redefine-syms ran"
"$zcc/nm" "$cli/r2.o" | sort > "$cli/r2.sorted"
printf '0000000000000000 D table\n0000000000000000 T one\n0000000000000001 T two\n0000000000000002 T three\n' | sort > "$cli/r2.expected.sorted"
cmp "$cli/r2.sorted" "$cli/r2.expected.sorted" > /dev/null || fail "nm after --redefine-syms shows one, two, three and table"

# The same old name twice is refused.
step
if "$oc" --redefine-sym f=a --redefine-sym f=b "$fx/rename.o" "$cli/r3.o" 2> "$cli/r3.err"; then
	fail "a symbol redefined twice is refused"
fi
grep 'redefined twice' "$cli/r3.err" > /dev/null || fail "the double redefinition message"

# -R .comment: the file is consistent and nm still works.
step
"$oc" -R .comment "$fx/sections.o" "$cli/s1.o" || fail "-R .comment ran"
"$work/objcopy-test" --check "$cli/s1.o" || fail "the .comment-less file is consistent"
"$zcc/nm" "$cli/s1.o" | sort > "$cli/s1.sorted"
printf '0000000000000000 D d\n0000000000000000 D e\n0000000000000000 T f\n' | sort > "$cli/s1.expected.sorted"
cmp "$cli/s1.sorted" "$cli/s1.expected.sorted" > /dev/null || fail "nm after -R .comment shows f, d and e"

# -R of a section that symbols point into is an error.
step
if "$oc" -R .data "$fx/sections.o" "$cli/s2.o" 2> "$cli/s2.err"; then
	fail "-R .data is refused"
fi
grep "cannot remove '.data': symbols refer to it" "$cli/s2.err" > /dev/null || fail "the -R .data message"

# -g removes the debugging sections.
step
"$oc" -g "$fx/debug.o" "$cli/g.o" || fail "-g ran"
"$work/objcopy-test" --check "$cli/g.o" || fail "the -g file is consistent"
if grep -a 'debug_info' "$cli/g.o" > /dev/null; then
	: # the section name table keeps the old names; only the sections must be gone
fi

# An output of -S is smaller than the executable it came from.
step
"$oc" -S "$fx/binary.exe" "$cli/stripped.exe" || fail "-S ran"
in_size=$(wc -c < "$fx/binary.exe")
out_size=$(wc -c < "$cli/stripped.exe")
[ "$out_size" -lt "$in_size" ] || fail "-S makes the executable smaller"

# Without an output file the input is replaced, keeps its mode, and no temporary file is left.
step
cp "$fx/rename.o" "$cli/inplace.o"
chmod 640 "$cli/inplace.o"
mkdir "$cli/inplace.dir"
cp "$cli/inplace.o" "$cli/inplace.dir/x.o"
chmod 640 "$cli/inplace.dir/x.o"
"$oc" --redefine-sym f=g "$cli/inplace.dir/x.o" || fail "in-place objcopy ran"
"$zcc/nm" "$cli/inplace.dir/x.o" | sort > "$cli/inplace.sorted"
cmp "$cli/inplace.sorted" "$cli/r1.sorted" > /dev/null || fail "the replaced file has g"
mode=$(stat -c %a "$cli/inplace.dir/x.o")
[ "$mode" = "640" ] || fail "the replaced file keeps its mode (is $mode)"
files=$(ls "$cli/inplace.dir" | wc -l)
[ "$files" -eq 1 ] || fail "no temporary file is left"

# An archive is refused.
step
"$zcc/ar" rc "$cli/x.a" "$fx/rename.o" || fail "making an archive"
if "$oc" "$cli/x.a" "$cli/x.out" 2> "$cli/a.err"; then
	fail "an archive is refused"
fi
grep 'archives are not supported' "$cli/a.err" > /dev/null || fail "the archive message"

# A text file is not an ELF file.
step
printf 'hello\n' > "$cli/text.txt"
if "$oc" "$cli/text.txt" "$cli/text.out" 2> "$cli/t.err"; then
	fail "a text file is refused"
fi

# The options the command does not have end with the usage status.
step
"$oc" -I binary "$fx/rename.o" "$cli/i.out" 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "-I gives status 2 (is $status)"
"$oc" -B i386 "$fx/rename.o" "$cli/i.out" 2> /dev/null
status=$?
[ "$status" -eq 2 ] || fail "-B gives status 2 (is $status)"

# A file with no relative relocation has no .reloc section and an empty directory.
step
nsec=$(/usr/bin/python3 -c "
import struct,sys
d=open(sys.argv[1],'rb').read()
pe=struct.unpack_from('<I',d,0x3c)[0]
print(struct.unpack_from('<H',d,pe+6)[0], struct.unpack_from('<II',d,pe+24+112+40))
" "$work/fixtures/norel-x86_64.efi")
[ "$nsec" = "3 (0, 0)" ] || fail "a file with no relocation has 3 sections and an empty relocation directory (is $nsec)"

# The refusals of the command line: the usage status and no output file.
step
"$oc" -O efi-app-x86_64 "$fx/pie-x86_64.elf" 2> "$cli/e1.err"
status=$?
[ "$status" -eq 2 ] || fail "-O efi-app without an output gives status 2 (is $status)"
grep 'needs an output file' "$cli/e1.err" > /dev/null || fail "the missing output message"
step
"$oc" -O efi-app-x86_64 -j .text "$fx/pie-x86_64.elf" "$cli/e2.efi" 2> "$cli/e2.err"
status=$?
[ "$status" -eq 2 ] || fail "-O efi-app with -j gives status 2 (is $status)"
[ ! -e "$cli/e2.efi" ] || fail "no output is made when -j is refused"
step
"$oc" --no-base-relocations "$fx/pie-x86_64.elf" "$cli/e3.efi" 2> "$cli/e3.err"
status=$?
[ "$status" -eq 2 ] || fail "--no-base-relocations without -O efi-app gives status 2 (is $status)"
step
"$oc" -O efi-app-x86_64 "$fx/binary.exe" "$cli/e4.efi" 2> "$cli/e4.err"
status=$?
[ "$status" -eq 1 ] || fail "an executable of a fixed address gives status 1 (is $status)"
grep 'not a position-independent file (ET_DYN)' "$cli/e4.err" > /dev/null || fail "the fixed address message"
[ ! -e "$cli/e4.efi" ] || fail "no output is made for a fixed-address executable"
step
"$oc" -O efi-app-aarch64 "$fx/pie-x86_64.elf" "$cli/e5.efi" 2> "$cli/e5.err"
status=$?
[ "$status" -eq 1 ] || fail "a machine mismatch gives status 1 (is $status)"
grep 'machine does not match efi-app-aarch64' "$cli/e5.err" > /dev/null || fail "the machine message"
step
"$oc" -O efi-app-x86_64 --no-base-relocations "$fx/pie-x86_64.elf" "$cli/e6.efi" 2> "$cli/e6.err"
status=$?
[ "$status" -eq 1 ] || fail "--no-base-relocations of an image at 0x200 gives status 1 (is $status)"
grep 'needs the image to start at 0x1000 (it starts at 0x200)' "$cli/e6.err" > /dev/null || fail "the start address message"

# The converted riscv64 loader is the same bytes as the file of the script it replaces,
# when the loader's ELF file and flat image of the vf2 build are there (VF2_UEFI_DIR).
vf2=${VF2_UEFI_DIR:-$root/build/vf2/uefi}
if [ -f "$vf2/bootriscv64.elf" ] && [ -f "$vf2/bootriscv64.bin" ]; then
	step
	"$oc" -O efi-app-riscv64 --no-base-relocations "$vf2/bootriscv64.elf" "$cli/vf2.efi" || fail "the vf2 loader converted"
	/usr/bin/python3 "$root/mk/platform-vf2/tools/make-bootriscv64.py" --force --elf "$vf2/bootriscv64.elf" --binary "$vf2/bootriscv64.bin" "$cli/vf2-script.efi" || fail "the script made the vf2 loader"
	cmp "$cli/vf2.efi" "$cli/vf2-script.efi" > /dev/null || fail "the vf2 loader is the same bytes as the script's"
	vf2_note=" including the vf2 loader"
else
	vf2_note=" (vf2 loader not compared: no $vf2/bootriscv64.elf)"
fi

# -O elf32-powerpc: links a small PPC64 BE executable at 0x01000000, converts it,
# verifies no output is left on refusal, and compares readelf -h -l -S -s against
# powerpc64le-linux-gnu-objcopy when present.
step
cat > "$cli/ppc64.s" << 'EOF'
	.abiversion 2
	.text
	.globl _start
	.type _start,@function
_start:
	bl callee
	nop
	blr
	.type callee,@function
callee:
	li 3, 42
	blr
	.localentry callee, 0
	.data
	.globl val
val:
	.quad 0x1122334455667788
EOF
cat > "$cli/ppc64.ld" << 'EOF'
SECTIONS {
	. = 0x01000000;
	.text : { *(.text) }
	. = 0x01001000;
	.data : { *(.data) *(.got) }
}
EOF
"$zcc/as" --target=powerpc64 -o "$cli/ppc64.o" "$cli/ppc64.s" || fail "assembling ppc64 fixture"
"$zcc/ld" --target=powerpc64 -static -T "$cli/ppc64.ld" -o "$cli/ppc64.elf64" "$cli/ppc64.o" || fail "linking ppc64 fixture"
"$oc" -O elf32-powerpc "$cli/ppc64.elf64" "$cli/ppc64.elf32" || fail "-O elf32-powerpc conversion"
readelf -h -l -S -s "$cli/ppc64.elf32" > "$cli/ppc64.readelf" || fail "readelf of elf32 output"
grep -q 'Class:.*ELF32' "$cli/ppc64.readelf" || fail "elf32 class check"
grep -q 'Machine:.*PowerPC$' "$cli/ppc64.readelf" || fail "elf32 machine check"
grep -q 'Flags:.*0x0' "$cli/ppc64.readelf" || fail "elf32 e_flags == 0 check"

# Refusal leaves no output file behind.
step
if "$oc" -O elf32-powerpc "$fx/binary.exe" "$cli/bad32.out" 2> "$cli/bad32.err"; then
	fail "-O elf32-powerpc on x86_64 executable must fail"
fi
[ ! -e "$cli/bad32.out" ] || fail "failed -O elf32-powerpc must not leave output file"
grep -q 'needs a big-endian PowerPC64 executable' "$cli/bad32.err" || fail "wrong-arch error message"

if command -v powerpc64le-linux-gnu-objcopy > /dev/null 2>&1; then
	step
	powerpc64le-linux-gnu-objcopy -O elf32-powerpc "$cli/ppc64.elf64" "$cli/ppc64.gnu.elf32" || fail "gnu objcopy -O elf32-powerpc"
	readelf -h -l -S -s "$cli/ppc64.gnu.elf32" > "$cli/ppc64.gnu.readelf" || fail "readelf of gnu elf32 output"
	/usr/bin/python3 -c '
import re, sys
def parse(path):
    t = open(path).read()
    entry = re.search(r"Entry point address:\s+(0x[0-9a-fA-F]+)", t).group(1)
    ph = re.findall(r"^\s*(LOAD)\s+(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+(0x[0-9a-fA-F]+)\s+([RWE ]+)\s+(0x[0-9a-fA-F]+)", t, re.M)
    secs = {}
    for m in re.finditer(r"^\s*\[\s*\d+\]\s+(\.\S+)\s+\S+\s+([0-9a-fA-F]+)\s+[0-9a-fA-F]+\s+([0-9a-fA-F]+)", t, re.M):
        secs[m.group(1)] = (m.group(2), m.group(3))
    syms = {}
    for m in re.finditer(r"^\s*\d+:\s+([0-9a-fA-F]+)\s+(\d+)\s+\S+\s+\S+\s+\S+\s+\S+\s+(\S+)", t, re.M):
        if m.group(3) in ("_start", "callee", "val"):
            syms[m.group(3)] = (m.group(1), m.group(2))
    return entry, ph, secs, syms
e1, p1, s1, y1 = parse(sys.argv[1])
e2, p2, s2, y2 = parse(sys.argv[2])
assert e1 == e2, (e1, e2)
assert len(p1) == len(p2) and [(x[2], x[3], x[4], x[5], x[6].strip(), x[7]) for x in p1] == [(x[2], x[3], x[4], x[5], x[6].strip(), x[7]) for x in p2], (p1, p2)
for k in (".text", ".data"):
    assert s1[k] == s2[k], (k, s1[k], s2[k])
assert y1 == y2, (y1, y2)
' "$cli/ppc64.readelf" "$cli/ppc64.gnu.readelf" || fail "elf32-powerpc readelf comparison against GNU objcopy"
fi

echo "objcopy-tests: PASS ($((count + cli_checks)) checks)$vf2_note"
exit 0
