#!/bin/sh
# Verifies that the shared-build source lists in apps/gpu0-linux match the
# upstream userland Makefiles (including libGL excluding es31.c and without
# relying on $(wildcard) for libGL or libGLESv2).
#   sh tests/gpu0-linux-lists.sh [--check-only] [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."

mode="full"
if [ "${1:-}" = "--check-only" ]; then
	mode="check"
	shift
fi

out=${1:-build/tmp/gpu0-linux-lists}
mkdir -p "$out"

export ZEDBSD_DIRECT_PYTHON=1
export TMPDIR="$out"

run_check() {
	/usr/bin/python3 -I - "$@" <<'PY'
import glob
import os
import re
import sys

(
	shared_mk,
	libgl_mk,
	libglesv2_mk,
	libegl_mk,
	libwayland_egl_mk,
	libvulkan_mk,
	libwayland_mk,
	egltest_mk,
	glescompute_mk,
) = sys.argv[1:10]


def parse_all_vars(path):
	with open(path, "r", encoding="utf-8") as fh:
		lines = fh.readlines()
	result = {}
	pat = re.compile(r"^\s*([A-Za-z0-9_]+)\s*(?:\?=|:=|=)\s*(.*)$")
	i = 0
	while i < len(lines):
		m = pat.match(lines[i])
		if m:
			name = m.group(1)
			raw_parts = []
			chunk = m.group(2).strip()
			while chunk.endswith("\\"):
				chunk = chunk[:-1].strip()
				if chunk:
					raw_parts.append(chunk)
				i += 1
				if i >= len(lines):
					break
				chunk = lines[i].strip()
			if chunk:
				raw_parts.append(chunk)
			result[name] = " ".join(raw_parts)
		i += 1
	return result


def expand_var(vars_map, name, path, disallow_wildcard=False):
	if name not in vars_map:
		raise SystemExit(f"FAIL: variable {name} not found in {path}")
	raw = vars_map[name]
	if disallow_wildcard and "$(wildcard" in raw:
		raise SystemExit(f"FAIL: {name} in {path} must not use $(wildcard)")
	out = []
	for tok in raw.split():
		if tok.startswith("$(") and tok.endswith(")"):
			ref = tok[2:-1]
			out.extend(expand_var(vars_map, ref, path, disallow_wildcard))
		else:
			out.append(tok)
	return out


def ensure_unique(label, items):
	seen = set()
	dups = []
	for item in items:
		if item in seen:
			dups.append(item)
		seen.add(item)
	if dups:
		raise SystemExit(f"FAIL: duplicate entries in {label}: {dups}")


shared_vars = parse_all_vars(shared_mk)
errors = []

explicit_pairs = [
	("libGL", "GPU0_LINUX_LIBGL_SOURCES", libgl_mk, "LIBGL_SOURCES"),
	("libGLESv2", "GPU0_LINUX_LIBGLESV2_SOURCES", libglesv2_mk, "LIBGLESV2_SOURCES"),
	("libEGL", "GPU0_LINUX_LIBEGL_SOURCES", libegl_mk, "LIBEGL_SOURCES"),
	(
		"libwayland-egl",
		"GPU0_LINUX_LIBWAYLAND_EGL_SOURCES",
		libwayland_egl_mk,
		"LIBWAYLAND_EGL_SOURCES",
	),
	("egltest", "GPU0_LINUX_EGLTEST_SOURCES", egltest_mk, "EGLTEST_SOURCES"),
	(
		"glescompute",
		"GPU0_LINUX_GLESCOMPUTE_SOURCES",
		glescompute_mk,
		"GLESCOMPUTE_SOURCES",
	),
]

counts = {}

for label, gpu0_var, up_path, up_var in explicit_pairs:
	gpu0_list = expand_var(shared_vars, gpu0_var, shared_mk, disallow_wildcard=True)
	up_vars = parse_all_vars(up_path)
	up_list = expand_var(up_vars, up_var, up_path, disallow_wildcard=False)
	ensure_unique(f"{shared_mk}:{gpu0_var}", gpu0_list)
	ensure_unique(f"{up_path}:{up_var}", up_list)
	if set(gpu0_list) != set(up_list):
		only_up = sorted(set(up_list) - set(gpu0_list))
		only_gpu0 = sorted(set(gpu0_list) - set(up_list))
		errors.append(
			f"{label} mismatch: only_upstream={only_up} only_gpu0={only_gpu0}"
		)
	for src in gpu0_list:
		if not os.path.isfile(src):
			errors.append(f"{label} missing file on disk: {src}")
	counts[label] = len(gpu0_list)

# Check libGL specifically excludes userland/desktop/libglesv2/es31.c while
# libGLESv2 includes it.
libgl_set = set(expand_var(shared_vars, "GPU0_LINUX_LIBGL_SOURCES", shared_mk, True))
libglesv2_set = set(
	expand_var(shared_vars, "GPU0_LINUX_LIBGLESV2_SOURCES", shared_mk, True)
)
if "userland/desktop/libglesv2/es31.c" in libgl_set:
	errors.append("libGL must exclude userland/desktop/libglesv2/es31.c")
if "userland/desktop/libglesv2/es31.c" not in libglesv2_set:
	errors.append("libGLESv2 must include userland/desktop/libglesv2/es31.c")

# Check wildcard-based libvulkan and libwayland match upstream Makefiles.
for label, pattern, up_path, up_var in [
	("libvulkan", "userland/desktop/libvulkan/*.c", libvulkan_mk, "LIBVULKAN_SOURCES"),
	("libwayland", "userland/desktop/libwayland/*.c", libwayland_mk, "LIBWAYLAND_SOURCES"),
]:
	disk_list = sorted(glob.glob(pattern))
	up_vars = parse_all_vars(up_path)
	up_list = expand_var(up_vars, up_var, up_path, disallow_wildcard=False)
	ensure_unique(f"{up_path}:{up_var}", up_list)
	if set(disk_list) != set(up_list):
		only_up = sorted(set(up_list) - set(disk_list))
		only_disk = sorted(set(disk_list) - set(up_list))
		errors.append(
			f"{label} mismatch: only_upstream={only_up} only_disk={only_disk}"
		)
	counts[label] = len(disk_list)

if errors:
	for err in errors:
		print(f"FAIL: {err}")
	sys.exit(1)

summary = ", ".join(f"{k}={v}" for k, v in counts.items())
print(f"OK: {summary}")
PY
}

# Run the real check against the repository files.
run_check \
	apps/gpu0-linux/shared.mk \
	userland/desktop/libGL/Makefile \
	userland/desktop/libglesv2/Makefile \
	userland/desktop/libegl/Makefile \
	userland/desktop/libwayland-egl/Makefile \
	userland/desktop/libvulkan/Makefile \
	userland/desktop/libwayland/Makefile \
	userland/tests/egltest/Makefile \
	userland/tests/glescompute/Makefile

if [ "$mode" = "check" ]; then
	echo "PASS"
	exit 0
fi

# Mutation 1: add es31.c into a temporary copy of GPU0_LINUX_LIBGL_SOURCES.
/usr/bin/python3 -I - apps/gpu0-linux/shared.mk "$out/shared-libgl-es31.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
	text = fh.read()
marker = "\tuserland/desktop/libglesv2/compute.c \\\n\t$(GPU0_LINUX_LIBGLESV2_GLSL_SOURCES)\n"
if marker not in text:
	raise SystemExit("mutation 1 setup failed")
repl = (
	"\tuserland/desktop/libglesv2/compute.c \\\n"
	"\tuserland/desktop/libglesv2/es31.c \\\n"
	"\t$(GPU0_LINUX_LIBGLESV2_GLSL_SOURCES)\n"
)
with open(dst, "w", encoding="utf-8") as fh:
	fh.write(text.replace(marker, repl, 1))
PY

if run_check \
	"$out/shared-libgl-es31.mk" \
	userland/desktop/libGL/Makefile \
	userland/desktop/libglesv2/Makefile \
	userland/desktop/libegl/Makefile \
	userland/desktop/libwayland-egl/Makefile \
	userland/desktop/libvulkan/Makefile \
	userland/desktop/libwayland/Makefile \
	userland/tests/egltest/Makefile \
	userland/tests/glescompute/Makefile >"$out/mut1.log" 2>&1; then
	echo "FAIL: mutation 1 (es31.c added to libGL) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: es31.c in libGL detected"

# Mutation 2: drop a source from a temporary copy of GPU0_LINUX_LIBGLESV2_SOURCES.
/usr/bin/python3 -I - apps/gpu0-linux/shared.mk "$out/shared-libglesv2-drop.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
	text = fh.read()
marker = "\tuserland/desktop/libglesv2/es31.c \\\n"
if marker not in text:
	raise SystemExit("mutation 2 setup failed")
with open(dst, "w", encoding="utf-8") as fh:
	fh.write(text.replace(marker, "", 1))
PY

if run_check \
	"$out/shared-libglesv2-drop.mk" \
	userland/desktop/libGL/Makefile \
	userland/desktop/libglesv2/Makefile \
	userland/desktop/libegl/Makefile \
	userland/desktop/libwayland-egl/Makefile \
	userland/desktop/libvulkan/Makefile \
	userland/desktop/libwayland/Makefile \
	userland/tests/egltest/Makefile \
	userland/tests/glescompute/Makefile >"$out/mut2.log" 2>&1; then
	echo "FAIL: mutation 2 (missing libglesv2 source) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: missing libGLESv2 source detected"

# Mutation 3: replace GPU0_LINUX_LIBGL_SOURCES with $(wildcard ...).
/usr/bin/python3 -I - apps/gpu0-linux/shared.mk "$out/shared-libgl-wildcard.mk" <<'PY'
import re, sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
	text = fh.read()
new_text, n = re.subn(
	r"GPU0_LINUX_LIBGL_SOURCES :=.*?\$\(GPU0_LINUX_LIBGLESV2_GLSL_SOURCES\)",
	"GPU0_LINUX_LIBGL_SOURCES := $(wildcard userland/desktop/libGL/*.c)",
	text,
	count=1,
	flags=re.S,
)
if n != 1:
	raise SystemExit("mutation 3 setup failed")
with open(dst, "w", encoding="utf-8") as fh:
	fh.write(new_text)
PY

if run_check \
	"$out/shared-libgl-wildcard.mk" \
	userland/desktop/libGL/Makefile \
	userland/desktop/libglesv2/Makefile \
	userland/desktop/libegl/Makefile \
	userland/desktop/libwayland-egl/Makefile \
	userland/desktop/libvulkan/Makefile \
	userland/desktop/libwayland/Makefile \
	userland/tests/egltest/Makefile \
	userland/tests/glescompute/Makefile >"$out/mut3.log" 2>&1; then
	echo "FAIL: mutation 3 (wildcard in libGL) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: wildcard in libGL detected"

# Mutation 4: add an extra file to a temporary copy of userland/desktop/libGL/Makefile.
/usr/bin/python3 -I - userland/desktop/libGL/Makefile "$out/upstream-libgl-extra.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
	text = fh.read()
marker = "\tuserland/desktop/libGL/debug.c \\\n"
if marker not in text:
	raise SystemExit("mutation 4 setup failed")
repl = "\tuserland/desktop/libGL/debug.c \\\n\tuserland/desktop/libGL/extra.c \\\n"
with open(dst, "w", encoding="utf-8") as fh:
	fh.write(text.replace(marker, repl, 1))
PY

if run_check \
	apps/gpu0-linux/shared.mk \
	"$out/upstream-libgl-extra.mk" \
	userland/desktop/libglesv2/Makefile \
	userland/desktop/libegl/Makefile \
	userland/desktop/libwayland-egl/Makefile \
	userland/desktop/libvulkan/Makefile \
	userland/desktop/libwayland/Makefile \
	userland/tests/egltest/Makefile \
	userland/tests/glescompute/Makefile >"$out/mut4.log" 2>&1; then
	echo "FAIL: mutation 4 (extra upstream libGL source) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: extra upstream libGL source detected"

# Mutation 5: add an extra file to a temporary copy of userland/tests/egltest/Makefile.
/usr/bin/python3 -I - userland/tests/egltest/Makefile "$out/upstream-egltest-extra.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
	text = fh.read()
marker = "userland/tests/egltest/etc2.c\n"
if marker not in text:
	raise SystemExit("mutation 5 setup failed")
repl = "userland/tests/egltest/etc2.c userland/tests/egltest/extra.c\n"
with open(dst, "w", encoding="utf-8") as fh:
	fh.write(text.replace(marker, repl, 1))
PY

if run_check \
	apps/gpu0-linux/shared.mk \
	userland/desktop/libGL/Makefile \
	userland/desktop/libglesv2/Makefile \
	userland/desktop/libegl/Makefile \
	userland/desktop/libwayland-egl/Makefile \
	userland/desktop/libvulkan/Makefile \
	userland/desktop/libwayland/Makefile \
	"$out/upstream-egltest-extra.mk" \
	userland/tests/glescompute/Makefile >"$out/mut5.log" 2>&1; then
	echo "FAIL: mutation 5 (extra upstream egltest source) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: extra upstream egltest source detected"

echo "PASS"
