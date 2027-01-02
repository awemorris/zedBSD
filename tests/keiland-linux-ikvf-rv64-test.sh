#!/bin/sh
# End-to-end host verification for apps/keiland/linux-ikvf on x86_64 (glibc)
# and RV64G (musl when MP1_LINUX_OUT is given).
#   sh tests/keiland-linux-ikvf-rv64-test.sh [BUILD_ROOT] [MP1_LINUX_OUT] [NO_COMPRESSED_PY]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."

root=${1:-build/keiland-linux-ikvf-verify}
mp1_out=${2:-}
no_comp=${3:-}
jobs=${JOBS:-4}

mkdir -p "$root/tmp" "$root/logs"
export ZEDBSD_DIRECT_PYTHON=1
export TMPDIR="$(pwd)/$root/tmp"

checks=0
pass_check() {
	checks=$((checks + 1))
	echo "OK [$checks]: $1"
}

# 1. Source and package list consistency check.
sh tests/keiland-linux-ikvf-lists.sh --check-only "$root/tmp/lists" >/dev/null
pass_check "source and package lists match upstream Makefiles"

# 2. x86_64 glibc build, no-op rebuild, warning check, GNU_STACK and ldd.
x86_build="$root/x86"
make -j"$jobs" -f apps/keiland/linux-ikvf/Makefile \
	KEILAND_LINUX_BUILD="$x86_build" all >"$root/logs/x86-1.log" 2>&1
if grep -i 'warning:' "$root/logs/x86-1.log" >/dev/null; then
	echo "FAIL: x86_64 build emitted warnings"
	grep -i 'warning:' "$root/logs/x86-1.log"
	exit 1
fi
pass_check "x86_64 glibc build rc=0 warnings=0"

make -j"$jobs" -f apps/keiland/linux-ikvf/Makefile \
	KEILAND_LINUX_BUILD="$x86_build" all >"$root/logs/x86-2.log" 2>&1
if ! grep -F "Nothing to be done for 'all'" "$root/logs/x86-2.log" >/dev/null; then
	echo "FAIL: x86_64 second build was not a no-op"
	cat "$root/logs/x86-2.log"
	exit 1
fi
pass_check "x86_64 second build is a no-op"

/usr/bin/python3 -I - "$x86_build" <<'PY'
import os
import re
import subprocess
import sys

bdir = sys.argv[1]
lib_abs = os.path.abspath(os.path.join(bdir, "lib"))
env = dict(os.environ, LD_LIBRARY_PATH=lib_abs)

progs = [
	"bin/wayland", "bin/wlshm", "bin/vkdemo", "bin/mediastorage",
	"bin/wltest", "bin/mview", "bin/terminal", "bin/files",
	"bin/settings", "bin/notes", "bin/monitor", "bin/textedit",
	"bin/imageview", "bin/pdfviewer", "bin/kuidemo", "bin/printtest",
	"bin/calculator", "libexec/keiland-pdf",
	"libexec/keiland-preview", "libexec/keiland-ime", "libexec/keiland-printd",
	"sbin/passkey",
]
libs = [
	"lib/libz.so", "lib/libpng.so", "lib/libjpeg.so", "lib/libgif.so",
	"lib/libwayland-client.so", "lib/libtruetype.so", "lib/libvulkan.so.1",
	"lib/libkeiland.so", "lib/libpdf.so",
]
expected = sorted(progs + libs)

found = []
for sub in ("bin", "libexec", "sbin", "lib"):
	d = os.path.join(bdir, sub)
	for name in sorted(os.listdir(d)):
		p = os.path.join(d, name)
		if os.path.islink(p) or not os.path.isfile(p):
			continue
		with open(p, "rb") as fh:
			if fh.read(4) == b"\x7fELF":
				found.append(f"{sub}/{name}")

if sorted(found) != expected:
	raise SystemExit(f"FAIL: x86_64 ELF list mismatch found={sorted(found)} expected={expected}")

for rel in expected:
	p = os.path.join(bdir, rel)
	phdrs = subprocess.check_output(["readelf", "-lW", p], text=True)
	if not re.search(r"GNU_STACK\s+\S+\s+\S+\s+\S+\s+\S+\s+0x100000\s+RW", phdrs):
		raise SystemExit(f"FAIL: x86_64 {rel} missing GNU_STACK 0x100000")
	ldd = subprocess.check_output(["ldd", p], env=env, text=True)
	if "not found" in ldd:
		raise SystemExit(f"FAIL: x86_64 ldd unresolved in {rel}:\n{ldd}")
PY
pass_check "x86_64 all 31 ELFs set GNU_STACK=0x100000 and resolve under ldd"

if [ -z "$mp1_out" ]; then
	echo "keiland-linux-ikvf-rv64-test: OK ($checks checks, x86_64 only)"
	exit 0
fi

# 3. RV64G musl build A (with -ffile-prefix-map), no-op rebuild, and install into combined stage.
tree_abs="$(pwd)"
rv64_cc="$mp1_out/bin/mp1-linux-cc-shared -idirafter $mp1_out/linux-headers/include"
rv64_a="$root/rv64-a"
rv64_b="$root/rv64-second-dir"
rv64_opt_a="-O2 -g -ffile-prefix-map=$rv64_a=out -ffile-prefix-map=$tree_abs=."
rv64_opt_b="-O2 -g -ffile-prefix-map=$rv64_b=out -ffile-prefix-map=$tree_abs=."

make -j"$jobs" -f apps/keiland/linux-ikvf/Makefile \
	KEILAND_LINUX_BUILD="$rv64_a" \
	KEILAND_LINUX_OPT="$rv64_opt_a" \
	CC="$rv64_cc" AR=riscv64-linux-gnu-ar \
	KEILAND_LINUX_EXTRA_CPPFLAGS=-DCONFINE_ARCH=AUDIT_ARCH_RISCV64 all >"$root/logs/rv64-a-1.log" 2>&1
if grep -i 'warning:' "$root/logs/rv64-a-1.log" >/dev/null; then
	echo "FAIL: RV64G build A emitted warnings"
	grep -i 'warning:' "$root/logs/rv64-a-1.log"
	exit 1
fi
pass_check "RV64G musl build A rc=0 warnings=0"

make -j"$jobs" -f apps/keiland/linux-ikvf/Makefile \
	KEILAND_LINUX_BUILD="$rv64_a" \
	KEILAND_LINUX_OPT="$rv64_opt_a" \
	CC="$rv64_cc" AR=riscv64-linux-gnu-ar \
	KEILAND_LINUX_EXTRA_CPPFLAGS=-DCONFINE_ARCH=AUDIT_ARCH_RISCV64 all >"$root/logs/rv64-a-2.log" 2>&1
if ! grep -F "Nothing to be done for 'all'" "$root/logs/rv64-a-2.log" >/dev/null; then
	echo "FAIL: RV64G second build was not a no-op"
	cat "$root/logs/rv64-a-2.log"
	exit 1
fi
pass_check "RV64G second build is a no-op"

rv64_stage="$root/rv64-stage"
stage_abs="$tree_abs/$rv64_stage"
mkdir -p "$rv64_stage"
cp -a "$mp1_out/musl-shared/." "$rv64_stage/"
make -f apps/keiland/linux-ikvf/Makefile \
	KEILAND_LINUX_BUILD="$rv64_a" \
	KEILAND_LINUX_OPT="$rv64_opt_a" \
	CC="$rv64_cc" AR=riscv64-linux-gnu-ar \
	KEILAND_LINUX_EXTRA_CPPFLAGS=-DCONFINE_ARCH=AUDIT_ARCH_RISCV64 \
	DESTDIR="$stage_abs" install >"$root/logs/rv64-install.log" 2>&1
pass_check "RV64G stage combined musl-shared and install"

# 4. Verify ELF headers, symbol visibility, zero RVC, and musl loader --list (never executing programs).
/usr/bin/python3 -I - "$stage_abs" "$rv64_a" "$mp1_out/runtime-shared/libmp1rt-pic.a" "$no_comp" <<'PY'
import os
import re
import subprocess
import sys

stage, build_dir, rt_archive, no_comp = sys.argv[1:5]
prefix = "/opt/keiland-ikvf"

progs = [
	"bin/wayland", "bin/wlshm", "bin/vkdemo", "bin/mediastorage",
	"bin/wltest", "bin/mview", "bin/terminal", "bin/files",
	"bin/settings", "bin/notes", "bin/monitor", "bin/textedit",
	"bin/imageview", "bin/pdfviewer", "bin/kuidemo", "bin/printtest",
	"bin/calculator", "libexec/keiland-pdf",
	"libexec/keiland-preview", "libexec/keiland-ime", "libexec/keiland-printd",
	"sbin/passkey",
]
libs = [
	"lib/libz.so", "lib/libpng.so", "lib/libjpeg.so", "lib/libgif.so",
	"lib/libwayland-client.so", "lib/libtruetype.so", "lib/libvulkan.so.1",
	"lib/libkeiland.so", "lib/libpdf.so",
]
all_elfs = progs + libs

found = []
for sub in ("bin", "libexec", "sbin", "lib"):
	d = os.path.join(build_dir, sub)
	for name in sorted(os.listdir(d)):
		p = os.path.join(d, name)
		if os.path.islink(p) or not os.path.isfile(p):
			continue
		with open(p, "rb") as fh:
			if fh.read(4) == b"\x7fELF":
				found.append(f"{sub}/{name}")

if sorted(found) != sorted(all_elfs):
	raise SystemExit(f"FAIL: RV64G ELF list mismatch found={sorted(found)} expected={sorted(all_elfs)}")

stage_paths = [os.path.join(stage, prefix.lstrip("/"), rel) for rel in all_elfs]
if no_comp:
	subprocess.run(["/usr/bin/python3", "-I", no_comp] + stage_paths, check=True)

rt_out = subprocess.check_output(["riscv64-linux-gnu-nm", "--defined-only", "-g", rt_archive], text=True)
rt_syms = {
	line.split()[2]
	for line in rt_out.splitlines()
	if len(line.split()) >= 3 and line.split()[1] in ("T", "D", "R", "B", "W")
}
compat_syms = {
	"sysctlbyname",
	"closefrom",
	"close_range",
	"arc4random_buf",
	"posix_spawn_file_actions_addclosefrom_np",
}

for rel in all_elfs:
	p = os.path.join(stage, prefix.lstrip("/"), rel)
	phdrs = subprocess.check_output(["riscv64-linux-gnu-readelf", "-lW", p], text=True)
	if not re.search(r"GNU_STACK\s+\S+\s+\S+\s+\S+\s+\S+\s+0x100000\s+RW", phdrs):
		raise SystemExit(f"FAIL: RV64G {rel} missing GNU_STACK 0x100000")
	if rel in progs:
		if "[Requesting program interpreter: /lib/ld-musl-riscv64.so.1]" not in phdrs:
			raise SystemExit(f"FAIL: RV64G {rel} missing PT_INTERP /lib/ld-musl-riscv64.so.1")
	dyn = subprocess.check_output(["riscv64-linux-gnu-readelf", "-dW", p], text=True)
	if f"Library runpath: [{prefix}/lib]" not in dyn:
		raise SystemExit(f"FAIL: RV64G {rel} missing RUNPATH {prefix}/lib")
	if rel in libs:
		nm_out = subprocess.check_output(["riscv64-linux-gnu-nm", "-D", "--defined-only", "-g", p], text=True)
		syms = {line.split()[2] for line in nm_out.splitlines() if len(line.split()) >= 3}
		leaked = sorted((syms & rt_syms) | (syms & compat_syms))
		if leaked:
			raise SystemExit(f"FAIL: RV64G {rel} leaked hidden symbols: {leaked}")
	res = subprocess.run(
		[
			"/usr/bin/qemu-riscv64",
			"-cpu", "rv64,c=false,zca=false,zcd=false",
			"-L", stage,
			os.path.join(stage, "usr/lib/libc.so"),
			"--list",
			p,
		],
		stdout=subprocess.PIPE,
		stderr=subprocess.STDOUT,
		text=True,
	)
	if res.returncode != 0:
		raise SystemExit(f"FAIL: loader --list rc={res.returncode} on {rel}:\n{res.stdout}")
	if re.search(r"not found|Error relocating", res.stdout):
		raise SystemExit(f"FAIL: loader --list unresolved on {rel}:\n{res.stdout}")
PY
pass_check "RV64G all 31 ELFs passed GNU_STACK, PT_INTERP, RUNPATH, visibility, no-compressed, and loader --list"

# 5. Reproducibility: build into a second directory with different path length and compare stripped ELFs.
make -j"$jobs" -f apps/keiland/linux-ikvf/Makefile \
	KEILAND_LINUX_BUILD="$rv64_b" \
	KEILAND_LINUX_OPT="$rv64_opt_b" \
	CC="$rv64_cc" AR=riscv64-linux-gnu-ar \
	KEILAND_LINUX_EXTRA_CPPFLAGS=-DCONFINE_ARCH=AUDIT_ARCH_RISCV64 all >"$root/logs/rv64-b-1.log" 2>&1
if grep -i 'warning:' "$root/logs/rv64-b-1.log" >/dev/null; then
	echo "FAIL: RV64G build B emitted warnings"
	grep -i 'warning:' "$root/logs/rv64-b-1.log"
	exit 1
fi
pass_check "RV64G musl build B rc=0 warnings=0"

/usr/bin/python3 -I - "$rv64_a" "$rv64_b" "$root/tmp/repro-strip" <<'PY'
import os
import shutil
import subprocess
import sys

dir_a, dir_b, work = sys.argv[1:4]
strip_a = os.path.join(work, "a")
strip_b = os.path.join(work, "b")

elfs = []
for sub in ("bin", "libexec", "sbin", "lib"):
	d = os.path.join(dir_a, sub)
	for name in sorted(os.listdir(d)):
		p = os.path.join(d, name)
		if os.path.islink(p) or not os.path.isfile(p):
			continue
		with open(p, "rb") as fh:
			if fh.read(4) == b"\x7fELF":
				elfs.append(f"{sub}/{name}")

if len(elfs) != 31:
	raise SystemExit(f"FAIL: expected 31 ELFs, found {len(elfs)}")

diffs = []
for rel in elfs:
	pa = os.path.join(strip_a, rel)
	pb = os.path.join(strip_b, rel)
	os.makedirs(os.path.dirname(pa), exist_ok=True)
	os.makedirs(os.path.dirname(pb), exist_ok=True)
	shutil.copy2(os.path.join(dir_a, rel), pa)
	shutil.copy2(os.path.join(dir_b, rel), pb)
	subprocess.run(["riscv64-linux-gnu-strip", "--strip-unneeded", pa], check=True)
	subprocess.run(["riscv64-linux-gnu-strip", "--strip-unneeded", pb], check=True)
	if open(pa, "rb").read() != open(pb, "rb").read():
		diffs.append(rel)

if diffs:
	raise SystemExit(f"FAIL: stripped ELF mismatch in {diffs}")
PY
pass_check "RV64G reproducibility: all 31 ELFs byte-identical after strip --strip-unneeded"

echo "keiland-linux-ikvf-rv64-test: OK ($checks checks)"
