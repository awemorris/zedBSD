#!/bin/sh
# End-to-end host verification for apps/gpu0-linux shared libraries and
# dynamic programs (x86_64 glibc, and RV64G musl when MP1_LINUX_OUT is given).
#   sh tests/gpu0-linux-shared-test.sh [BUILD_ROOT] [MP1_LINUX_OUT] [NO_COMPRESSED_PY]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."

root=${1:-build/gpu0-linux-verify}
mp1_out=${2:-}
no_comp=${3:-}

mkdir -p "$root/tmp" "$root/logs"
export ZEDBSD_DIRECT_PYTHON=1
export TMPDIR="$(pwd)/$root/tmp"

checks=0
pass_check() {
	checks=$((checks + 1))
	echo "OK [$checks]: $1"
}

# 1. Source list verification (including mutations).
sh tests/gpu0-linux-lists.sh "$root/tmp/lists"
pass_check "source lists match upstream Makefiles"

# 2. x86_64 shared build (first + no-op rebuild + warning check + ldd + dlopen).
x86_build="$root/x86-shared"
make -j4 -f apps/gpu0-linux/Makefile GPU0_LINUX_BUILD="$x86_build" shared >"$root/logs/x86-shared-1.log" 2>&1
if grep -i 'warning:' "$root/logs/x86-shared-1.log" >/dev/null; then
	echo "FAIL: x86_64 shared build emitted warnings"
	grep -i 'warning:' "$root/logs/x86-shared-1.log"
	exit 1
fi
pass_check "x86_64 shared build rc=0 warnings=0"

make -j4 -f apps/gpu0-linux/Makefile GPU0_LINUX_BUILD="$x86_build" shared >"$root/logs/x86-shared-2.log" 2>&1
if grep -E '^(gcc|cp|ln|install) ' "$root/logs/x86-shared-2.log" >/dev/null; then
	echo "FAIL: x86_64 second shared build rebuilt files"
	cat "$root/logs/x86-shared-2.log"
	exit 1
fi
pass_check "x86_64 second shared build is a no-op"

# Check ldd resolution with LD_LIBRARY_PATH and verify zero RPATH/RUNPATH.
for f in \
	"$x86_build/lib/libwayland-client.so.0" \
	"$x86_build/lib/libwayland-egl.so.1" \
	"$x86_build/lib/libvulkan.so.1" \
	"$x86_build/lib/libEGL.so.1" \
	"$x86_build/lib/libGLESv2.so.2" \
	"$x86_build/lib/libGL.so.1" \
	"$x86_build/bin-shared/egltest" \
	"$x86_build/bin-shared/glescompute" \
	"$x86_build/bin-shared/mview" \
	"$x86_build/bin-shared/vkquad" \
	"$x86_build/bin-shared/vkcompute"; do
	ldd_out=$(LD_LIBRARY_PATH="$(pwd)/$x86_build/lib" ldd "$f")
	if printf '%s\n' "$ldd_out" | grep -i 'not found' >/dev/null; then
		echo "FAIL: x86_64 ldd unresolved in $f"
		printf '%s\n' "$ldd_out"
		exit 1
	fi
	if readelf -dW "$f" | grep -E 'RPATH|RUNPATH' >/dev/null; then
		echo "FAIL: unexpected RPATH/RUNPATH in $f"
		exit 1
	fi
done
pass_check "x86_64 ldd resolved all libraries and no RPATH/RUNPATH"

# Check x86_64 shared programs set GNU_STACK=0x100000.
for p in egltest glescompute mview vkquad vkcompute; do
	if ! readelf -lW "$x86_build/bin-shared/$p" | grep -E 'GNU_STACK.*0x100000' >/dev/null; then
		echo "FAIL: x86_64 shared $p missing GNU_STACK 0x100000"
		exit 1
	fi
done
pass_check "x86_64 shared programs set GNU_STACK=0x100000"

# Check x86_64 install-shared default (no mview data) and with mview data.
x86_stage="$root/x86-stage"
make -f apps/gpu0-linux/Makefile GPU0_LINUX_BUILD="$x86_build" DESTDIR="$(pwd)/$x86_stage" PREFIX=/usr install-shared >"$root/logs/x86-install-shared.log" 2>&1
if [ -d "$x86_stage/usr/share/mview" ]; then
	echo "FAIL: install-shared unexpectedly installed share/mview by default"
	exit 1
fi
test -L "$x86_stage/usr/lib/libGLESv2.so"
test "$(readlink "$x86_stage/usr/lib/libGLESv2.so")" = "libGLESv2.so.2"
pass_check "x86_64 install-shared layout and libGLESv2.so symlink"

x86_stage_data="$root/x86-stage-data"
make -f apps/gpu0-linux/Makefile GPU0_LINUX_BUILD="$x86_build" DESTDIR="$(pwd)/$x86_stage_data" PREFIX=/usr GPU0_LINUX_INSTALL_MVIEW_DATA=y install-shared >"$root/logs/x86-install-shared-data.log" 2>&1
test -f "$x86_stage_data/usr/share/mview/qs40/model.txt"
pass_check "x86_64 install-shared with GPU0_LINUX_INSTALL_MVIEW_DATA=y"

# Build and run dlopen identity test on x86_64 (both linked and egl-only).
gcc -std=gnu17 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE \
	-I"$x86_build/include" \
	-L"$x86_stage/usr/lib" -Wl,-rpath-link,"$x86_stage/usr/lib" \
	tests/gpu0-linux-dlopen-test.c \
	-l:libEGL.so.1 -l:libGLESv2.so.2 -ldl -o "$root/tmp/dlopen-x86-linked"
LD_LIBRARY_PATH="$(pwd)/$x86_stage/usr/lib" "$root/tmp/dlopen-x86-linked"
pass_check "x86_64 dlopen(libGLESv2.so) matches preloaded libGLESv2.so.2"

gcc -std=gnu17 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE \
	-DGPU0_LINUX_DLOPEN_EGL_ONLY \
	-I"$x86_build/include" \
	-L"$x86_stage/usr/lib" -Wl,-rpath-link,"$x86_stage/usr/lib" \
	tests/gpu0-linux-dlopen-test.c \
	-l:libEGL.so.1 -ldl -o "$root/tmp/dlopen-x86-eglonly"
LD_LIBRARY_PATH="$(pwd)/$x86_stage/usr/lib" "$root/tmp/dlopen-x86-eglonly"
pass_check "x86_64 eglGetProcAddress lazy-loads libGLESv2.so -> libGLESv2.so.2"

# Check static all build and GNU_STACK=0x100000.
x86_static="$root/x86-static"
make -j4 -f apps/gpu0-linux/Makefile GPU0_LINUX_BUILD="$x86_static" all >"$root/logs/x86-static.log" 2>&1
if grep -i 'warning:' "$root/logs/x86-static.log" >/dev/null; then
	echo "FAIL: x86_64 static build emitted warnings"
	exit 1
fi
for p in mview vkquad vkcompute; do
	if ! readelf -lW "$x86_static/bin/$p" | grep -E 'GNU_STACK.*0x100000' >/dev/null; then
		echo "FAIL: static $p missing GNU_STACK 0x100000"
		exit 1
	fi
done
if [ -d "$x86_static/include/EGL" ] || [ -d "$x86_static/bin-shared" ]; then
	echo "FAIL: static build created shared-only files"
	exit 1
fi
pass_check "x86_64 static all build unchanged and GNU_STACK=0x100000"

if [ -z "$mp1_out" ]; then
	echo "gpu0-linux-shared-test: OK ($checks checks, x86_64 only)"
	exit 0
fi

# 3. RV64G shared build and full ELF + qemu-riscv64 checks.
rv64_cc="$mp1_out/bin/mp1-linux-cc-shared"
rv64_build="$root/rv64-shared"

make -j4 -f apps/gpu0-linux/Makefile \
	GPU0_LINUX_CC="$rv64_cc" \
	GPU0_LINUX_BUILD="$rv64_build" shared >"$root/logs/rv64-shared-1.log" 2>&1
if grep -i 'warning:' "$root/logs/rv64-shared-1.log" >/dev/null; then
	echo "FAIL: RV64G shared build emitted warnings"
	grep -i 'warning:' "$root/logs/rv64-shared-1.log"
	exit 1
fi
pass_check "RV64G shared build rc=0 warnings=0"

make -j4 -f apps/gpu0-linux/Makefile \
	GPU0_LINUX_CC="$rv64_cc" \
	GPU0_LINUX_BUILD="$rv64_build" shared >"$root/logs/rv64-shared-2.log" 2>&1
if grep -E '^(cp|ln|install) |mp1-linux-cc-shared' "$root/logs/rv64-shared-2.log" >/dev/null; then
	echo "FAIL: RV64G second shared build rebuilt files"
	cat "$root/logs/rv64-shared-2.log"
	exit 1
fi
pass_check "RV64G second shared build is a no-op"

# Verify NEEDED, SONAME, no RPATH/RUNPATH, PT_INTERP, GNU_STACK, and exports.map.
/usr/bin/python3 -I - "$rv64_build" "$mp1_out/runtime-shared/libmp1rt-pic.a" <<'PY'
import fnmatch
import re
import subprocess
import sys

rv64_build = sys.argv[1]
rt_archive = sys.argv[2]

expected_libs = {
	"libwayland-client.so.0": (["libc.so"], "userland/desktop/libwayland/exports.map"),
	"libwayland-egl.so.1": (["libc.so"], "userland/desktop/libwayland-egl/exports.map"),
	"libvulkan.so.1": (["libwayland-client.so.0", "libc.so"], "userland/desktop/libvulkan/exports.map"),
	"libEGL.so.1": (
		["libvulkan.so.1", "libwayland-client.so.0", "libwayland-egl.so.1", "libc.so"],
		"userland/desktop/libegl/exports.map",
	),
	"libGLESv2.so.2": (
		["libEGL.so.1", "libvulkan.so.1", "libc.so"],
		"userland/desktop/libglesv2/exports.map",
	),
	"libGL.so.1": (
		["libEGL.so.1", "libvulkan.so.1", "libc.so"],
		"userland/desktop/libGL/exports.map",
	),
}

expected_progs = ["egltest", "glescompute", "mview", "vkquad", "vkcompute"]


def parse_map(path):
	text = open(path, "r", encoding="utf-8").read()
	text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
	m = re.search(r"global\s*:(.*?)local\s*:", text, flags=re.S)
	if not m:
		raise SystemExit(f"FAIL: missing global/local in {path}")
	return [tok.strip() for tok in m.group(1).split(";") if tok.strip()]


def parse_dynamic(elf):
	out = subprocess.check_output(["riscv64-linux-gnu-readelf", "-dW", elf], text=True)
	needed = []
	soname = None
	rpath = []
	for line in out.splitlines():
		m = re.search(r"\(NEEDED\).*Shared library: \[([^\]]+)\]", line)
		if m:
			needed.append(m.group(1))
		m = re.search(r"\(SONAME\).*Library soname: \[([^\]]+)\]", line)
		if m:
			soname = m.group(1)
		if "(RPATH)" in line or "(RUNPATH)" in line:
			rpath.append(line.strip())
	return needed, soname, rpath


def nm_defined(elf):
	out = subprocess.check_output(
		["riscv64-linux-gnu-nm", "-D", "--defined-only", "-g", elf], text=True
	)
	syms = []
	for line in out.splitlines():
		parts = line.split()
		if len(parts) >= 3:
			syms.append(parts[2])
	return syms


rt_out = subprocess.check_output(
	["riscv64-linux-gnu-nm", "--defined-only", "-g", rt_archive], text=True
)
rt_syms = set()
for line in rt_out.splitlines():
	parts = line.split()
	if len(parts) >= 3 and parts[1] in ("T", "D", "R", "B", "W"):
		rt_syms.add(parts[2])

errors = []
for soname, (exp_needed, map_path) in expected_libs.items():
	elf = f"{rv64_build}/lib/{soname}"
	needed, got_soname, rpath = parse_dynamic(elf)
	if got_soname != soname:
		errors.append(f"{soname}: SONAME={got_soname}")
	if needed != exp_needed:
		errors.append(f"{soname}: NEEDED={needed} expected={exp_needed}")
	if rpath:
		errors.append(f"{soname}: unexpected RPATH/RUNPATH={rpath}")
	pats = parse_map(map_path)
	syms = nm_defined(elf)
	has_glob = any("*" in p or "?" in p for p in pats)
	extra = [s for s in syms if not any(fnmatch.fnmatchcase(s, p) for p in pats)]
	missing = [] if has_glob else [p for p in pats if p not in set(syms)]
	if extra or missing or not syms:
		errors.append(f"{soname}: exports mismatch extra={extra} missing={missing}")
	leaked = sorted(set(syms) & rt_syms)
	if leaked:
		errors.append(f"{soname}: leaked compiler runtime symbols: {leaked}")

for prog in expected_progs:
	elf = f"{rv64_build}/bin-shared/{prog}"
	needed, _, rpath = parse_dynamic(elf)
	if rpath:
		errors.append(f"{prog}: unexpected RPATH/RUNPATH={rpath}")
	if "libc.so" not in needed:
		errors.append(f"{prog}: missing libc.so in NEEDED={needed}")
	phdrs = subprocess.check_output(["riscv64-linux-gnu-readelf", "-lW", elf], text=True)
	if "[Requesting program interpreter: /lib/ld-musl-riscv64.so.1]" not in phdrs:
		errors.append(f"{prog}: wrong PT_INTERP")
	if not re.search(r"GNU_STACK\s+\S+\s+\S+\s+\S+\s+\S+\s+0x100000\s+RW", phdrs):
		errors.append(f"{prog}: missing GNU_STACK 0x100000")

if errors:
	for e in errors:
		print(f"FAIL: {e}")
	sys.exit(1)
PY
pass_check "RV64G NEEDED, SONAME, PT_INTERP, GNU_STACK, exports.map, runtime visibility"

# Stage musl-shared + install-shared into a combined root.
rv64_stage="$root/rv64-stage"
mkdir -p "$rv64_stage"
cp -a "$mp1_out/musl-shared/." "$rv64_stage/"
make -f apps/gpu0-linux/Makefile \
	GPU0_LINUX_CC="$rv64_cc" \
	GPU0_LINUX_BUILD="$rv64_build" \
	DESTDIR="$(pwd)/$rv64_stage" PREFIX=/usr install-shared >"$root/logs/rv64-install-shared.log" 2>&1
test ! -d "$rv64_stage/usr/share/mview"
test -L "$rv64_stage/usr/lib/libGLESv2.so"
test "$(readlink "$rv64_stage/usr/lib/libGLESv2.so")" = "libGLESv2.so.2"
pass_check "RV64G stage install-shared layout and symlinks"

# Build RV64G dlopen test binaries (linked + egl-only).
"$rv64_cc" -std=gnu17 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE \
	-Wl,-z,stack-size=0x100000 \
	-I"$rv64_build/include" \
	-L"$rv64_stage/usr/lib" -Wl,-rpath-link,"$rv64_stage/usr/lib" \
	tests/gpu0-linux-dlopen-test.c \
	-l:libEGL.so.1 -l:libGLESv2.so.2 -o "$root/tmp/dlopen-rv64-linked"

"$rv64_cc" -std=gnu17 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE \
	-DGPU0_LINUX_DLOPEN_EGL_ONLY \
	-Wl,-z,stack-size=0x100000 \
	-I"$rv64_build/include" \
	-L"$rv64_stage/usr/lib" -Wl,-rpath-link,"$rv64_stage/usr/lib" \
	tests/gpu0-linux-dlopen-test.c \
	-l:libEGL.so.1 -o "$root/tmp/dlopen-rv64-eglonly"

# Check zero compressed instructions if no-compressed.py was provided.
if [ -n "$no_comp" ]; then
	/usr/bin/python3 -I "$no_comp" \
		"$rv64_build/lib/libwayland-client.so.0" \
		"$rv64_build/lib/libwayland-egl.so.1" \
		"$rv64_build/lib/libvulkan.so.1" \
		"$rv64_build/lib/libEGL.so.1" \
		"$rv64_build/lib/libGLESv2.so.2" \
		"$rv64_build/lib/libGL.so.1" \
		"$rv64_build/bin-shared/egltest" \
		"$rv64_build/bin-shared/glescompute" \
		"$rv64_build/bin-shared/mview" \
		"$rv64_build/bin-shared/vkquad" \
		"$rv64_build/bin-shared/vkcompute" \
		"$root/tmp/dlopen-rv64-linked" \
		"$root/tmp/dlopen-rv64-eglonly"
	pass_check "RV64G zero compressed instructions (13 ELFs)"
fi

# Run musl loader --list on all 5 programs and all 6 libraries under qemu-riscv64.
stage_abs="$(pwd)/$rv64_stage"
for target in \
	"$stage_abs/usr/bin/egltest" \
	"$stage_abs/usr/bin/glescompute" \
	"$stage_abs/usr/bin/mview" \
	"$stage_abs/usr/bin/vkquad" \
	"$stage_abs/usr/bin/vkcompute" \
	"$stage_abs/usr/lib/libwayland-client.so.0" \
	"$stage_abs/usr/lib/libwayland-egl.so.1" \
	"$stage_abs/usr/lib/libvulkan.so.1" \
	"$stage_abs/usr/lib/libEGL.so.1" \
	"$stage_abs/usr/lib/libGLESv2.so.2" \
	"$stage_abs/usr/lib/libGL.so.1"; do
	list_out=$(/usr/bin/qemu-riscv64 -cpu rv64,c=false,zca=false,zcd=false -L "$stage_abs" "$stage_abs/usr/lib/libc.so" --list "$target" 2>&1)
	if printf '%s\n' "$list_out" | grep -E 'not found|Error relocating' >/dev/null; then
		echo "FAIL: loader --list error on $target"
		printf '%s\n' "$list_out"
		exit 1
	fi
done
pass_check "RV64G qemu-riscv64 libc.so --list passed for all 5 programs and 6 libraries"

# Run glescompute when no /dev/gpu* exists on host.
if ls /dev/gpu* >/dev/null 2>&1; then
	echo "SKIP: /dev/gpu* present on host; skipping glescompute execution"
else
	set +e
	gc_out=$(/usr/bin/qemu-riscv64 -cpu rv64,c=false,zca=false,zcd=false -L "$stage_abs" "$stage_abs/usr/bin/glescompute" 2>&1)
	gc_rc=$?
	set -e
	if [ "$gc_rc" -ne 1 ]; then
		echo "FAIL: glescompute expected rc=1 got rc=$gc_rc"
		printf '%s\n' "$gc_out"
		exit 1
	fi
	if ! printf '%s\n' "$gc_out" | grep -F 'GLESCOMPUTE FAIL eglInitialize (0x3001)' >/dev/null; then
		echo "FAIL: glescompute unexpected output:"
		printf '%s\n' "$gc_out"
		exit 1
	fi
	pass_check "RV64G qemu-riscv64 glescompute failed cleanly with 0x3001 (rc=1)"
fi

# Run egltest --help.
set +e
et_out=$(/usr/bin/qemu-riscv64 -cpu rv64,c=false,zca=false,zcd=false -L "$stage_abs" "$stage_abs/usr/bin/egltest" --help 2>&1)
et_rc=$?
set -e
if [ "$et_rc" -ne 2 ]; then
	echo "FAIL: egltest --help expected rc=2 got rc=$et_rc"
	printf '%s\n' "$et_out"
	exit 1
fi
if ! printf '%s\n' "$et_out" | grep -F 'usage: egltest' >/dev/null; then
	echo "FAIL: egltest --help missing usage line:"
	printf '%s\n' "$et_out"
	exit 1
fi
pass_check "RV64G qemu-riscv64 egltest --help printed usage (rc=2)"

# Run RV64G dlopen identity tests under qemu-riscv64.
/usr/bin/qemu-riscv64 -cpu rv64,c=false,zca=false,zcd=false -L "$stage_abs" "$root/tmp/dlopen-rv64-linked"
pass_check "RV64G dlopen(libGLESv2.so) matches preloaded libGLESv2.so.2"

/usr/bin/qemu-riscv64 -cpu rv64,c=false,zca=false,zcd=false -L "$stage_abs" "$root/tmp/dlopen-rv64-eglonly"
pass_check "RV64G eglGetProcAddress lazy-loads libGLESv2.so -> libGLESv2.so.2"

echo "gpu0-linux-shared-test: OK ($checks checks)"
