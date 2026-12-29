#!/bin/sh
# Verifies that the source and package lists of apps/keiland/linux-ikvf match
# the upstream Linux and libvulkan Makefiles with only the expected IKVF
# substitutions.  With --mutate, also checks that adding one extra file to
# temporary copies of the upstream Makefiles causes the check to fail.
#   sh tests/keiland-linux-ikvf-lists.sh [--check-only] [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
cd "$(dirname -- "$0")/.."

mode="full"
if [ "${1:-}" = "--check-only" ]; then
	mode="check"
	shift
fi

out=${1:-build/tmp/keiland-linux-ikvf-lists}
mkdir -p "$out"

export ZEDBSD_DIRECT_PYTHON=1
export TMPDIR="$out"

run_check() {
	/usr/bin/python3 - "$@" <<'PY'
import re
import sys

linux_mk, ikvf_mk, linux_be, ikvf_be, vk_mk, ikvf_vk = sys.argv[1:7]

def parse_var(path, var_name):
    with open(path, "r", encoding="utf-8") as fh:
        lines = fh.readlines()
    pattern = re.compile(r"^\s*" + re.escape(var_name) + r"\s*(?:\?=|:=|=)\s*(.*)$")
    values = []
    found = False
    i = 0
    while i < len(lines):
        m = pattern.match(lines[i])
        if m:
            found = True
            chunk = m.group(1).strip()
            while chunk.endswith("\\"):
                chunk = chunk[:-1].strip()
                if chunk:
                    values.extend(chunk.split())
                i += 1
                if i >= len(lines):
                    break
                chunk = lines[i].strip()
            if chunk:
                values.extend(chunk.split())
            break
        i += 1
    if not found:
        raise SystemExit(f"FAIL: variable {var_name} not found in {path}")
    return values

def ensure_unique(name, items):
    seen = set()
    dups = []
    for item in items:
        if item in seen:
            dups.append(item)
        seen.add(item)
    if dups:
        raise SystemExit(f"FAIL: duplicate entries in {name}: {dups}")

errors = []

# 1. Check backend.mk vs apps/keiland/linux/backend/Makefile.linux.
linux_be_list = parse_var(linux_be, "KEILAND_LINUX_BACKEND_SOURCES")
ikvf_be_list = parse_var(ikvf_be, "KEILAND_LINUX_BACKEND_SOURCES")
ensure_unique(linux_be, linux_be_list)
ensure_unique(ikvf_be, ikvf_be_list)

expected_removed = {
    "apps/keiland/linux/backend/drm/display-drm.c",
    "apps/keiland/linux/backend/dmabuf/gpu-dmabuf.c",
    "apps/keiland/linux/backend/sync-linux.c",
    "apps/keiland/linux/backend/unsupported/overlay-unsupported.c",
    "apps/keiland/linux/backend/seat-direct-linux.c",
    "apps/keiland/linux/backend/seat-logind-linux.c",
}
expected_added = {
    "userland/desktop/wayland/backend/zedbsd/display-zedbsd.c",
    "userland/desktop/wayland/backend/zedbsd/gpu-zedbsd.c",
    "userland/desktop/wayland/backend/zedbsd/gpu-buffer-zedbsd.c",
    "userland/desktop/wayland/backend/zedbsd/overlay-zedbsd.c",
    "apps/keiland/linux-ikvf/seat-ikvf.c",
}

actual_removed = set(linux_be_list) - set(ikvf_be_list)
actual_added = set(ikvf_be_list) - set(linux_be_list)

if actual_removed != expected_removed:
    errors.append(
        f"backend removed mismatch: expected={sorted(expected_removed)} actual={sorted(actual_removed)}"
    )
if actual_added != expected_added:
    errors.append(
        f"backend added mismatch: expected={sorted(expected_added)} actual={sorted(actual_added)}"
    )

# 2. Check KEILAND_IKVF_PACKAGES vs apps/keiland/linux/Makefile KEILAND_LINUX_PACKAGES.
linux_pkgs = parse_var(linux_mk, "KEILAND_LINUX_PACKAGES")
ikvf_pkgs = parse_var(ikvf_mk, "KEILAND_IKVF_PACKAGES")
ensure_unique(linux_mk, linux_pkgs)
ensure_unique(ikvf_mk, ikvf_pkgs)

expected_pkg_map = {
    "apps/libvulkan/Makefile.linux": "apps/keiland/linux-ikvf/libvulkan.mk",
    "apps/keiland/linux/backend/Makefile.linux": "apps/keiland/linux-ikvf/backend.mk",
}

mapped_linux_pkgs = [expected_pkg_map.get(p, p) for p in linux_pkgs]
if ikvf_pkgs != mapped_linux_pkgs:
    errors.append(
        f"packages mismatch: expected={mapped_linux_pkgs} actual={ikvf_pkgs}"
    )

with open(ikvf_mk, "r", encoding="utf-8") as fh:
    ikvf_mk_text = fh.read()
if "KEILAND_LINUX_PACKAGES='$(KEILAND_IKVF_PACKAGES)'" not in ikvf_mk_text:
    errors.append("apps/keiland/linux-ikvf/Makefile does not forward KEILAND_LINUX_PACKAGES")

# 3. Check libvulkan.mk vs userland/desktop/libvulkan/Makefile.
vk_sources = parse_var(vk_mk, "LIBVULKAN_SOURCES")
ikvf_vk_sources = parse_var(ikvf_vk, "LIBVULKAN_IKVF_SOURCES")
ensure_unique(vk_mk, vk_sources)
ensure_unique(ikvf_vk, ikvf_vk_sources)

if set(vk_sources) != set(ikvf_vk_sources):
    only_vk = sorted(set(vk_sources) - set(ikvf_vk_sources))
    only_ikvf = sorted(set(ikvf_vk_sources) - set(vk_sources))
    errors.append(f"libvulkan sources mismatch: only_upstream={only_vk} only_ikvf={only_ikvf}")

if errors:
    for err in errors:
        print(f"FAIL: {err}")
    sys.exit(1)

print(
    f"OK: backend={len(ikvf_be_list)} (removed={len(actual_removed)}, added={len(actual_added)}), "
    f"packages={len(ikvf_pkgs)} (replaced=2), libvulkan={len(ikvf_vk_sources)}"
)
PY
}

# Run the real check against the repository files.
run_check \
	apps/keiland/linux/Makefile \
	apps/keiland/linux-ikvf/Makefile \
	apps/keiland/linux/backend/Makefile.linux \
	apps/keiland/linux-ikvf/backend.mk \
	userland/desktop/libvulkan/Makefile \
	apps/keiland/linux-ikvf/libvulkan.mk

if [ "$mode" = "check" ]; then
	echo "PASS"
	exit 0
fi

# Mutation 1: add one extra file to a temporary copy of backend/Makefile.linux.
/usr/bin/python3 - apps/keiland/linux/backend/Makefile.linux "$out/backend-extra.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
    text = fh.read()
marker = "\tapps/keiland/linux/backend/sync-linux.c\n"
if marker not in text:
    raise SystemExit("mutation setup failed for backend")
text = text.replace(marker, "\tapps/keiland/linux/backend/sync-linux.c \\\n\tapps/keiland/linux/backend/extra-file.c\n", 1)
with open(dst, "w", encoding="utf-8") as fh:
    fh.write(text)
PY

if run_check \
	apps/keiland/linux/Makefile \
	apps/keiland/linux-ikvf/Makefile \
	"$out/backend-extra.mk" \
	apps/keiland/linux-ikvf/backend.mk \
	userland/desktop/libvulkan/Makefile \
	apps/keiland/linux-ikvf/libvulkan.mk >"$out/mut-backend.log" 2>&1; then
	echo "FAIL: mutation (extra backend source) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: backend extra source detected"

# Mutation 2: add one extra package to a temporary copy of apps/keiland/linux/Makefile.
/usr/bin/python3 - apps/keiland/linux/Makefile "$out/linux-extra.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
    text = fh.read()
marker = "\tuserland/tests/wlshm/Makefile.linux\n"
if marker not in text:
    raise SystemExit("mutation setup failed for packages")
text = text.replace(marker, "\tuserland/tests/wlshm/Makefile.linux \\\n\tuserland/tests/extra/Makefile.linux\n", 1)
with open(dst, "w", encoding="utf-8") as fh:
    fh.write(text)
PY

if run_check \
	"$out/linux-extra.mk" \
	apps/keiland/linux-ikvf/Makefile \
	apps/keiland/linux/backend/Makefile.linux \
	apps/keiland/linux-ikvf/backend.mk \
	userland/desktop/libvulkan/Makefile \
	apps/keiland/linux-ikvf/libvulkan.mk >"$out/mut-packages.log" 2>&1; then
	echo "FAIL: mutation (extra package) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: packages extra entry detected"

# Mutation 3: add one extra source to a temporary copy of libvulkan/Makefile.
/usr/bin/python3 - userland/desktop/libvulkan/Makefile "$out/libvulkan-extra.mk" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
with open(src, "r", encoding="utf-8") as fh:
    text = fh.read()
marker = "\tuserland/desktop/libvulkan/wsi-display-control.c\n"
if marker not in text:
    raise SystemExit("mutation setup failed for libvulkan")
text = text.replace(marker, "\tuserland/desktop/libvulkan/wsi-display-control.c \\\n\tuserland/desktop/libvulkan/extra-file.c\n", 1)
with open(dst, "w", encoding="utf-8") as fh:
    fh.write(text)
PY

if run_check \
	apps/keiland/linux/Makefile \
	apps/keiland/linux-ikvf/Makefile \
	apps/keiland/linux/backend/Makefile.linux \
	apps/keiland/linux-ikvf/backend.mk \
	"$out/libvulkan-extra.mk" \
	apps/keiland/linux-ikvf/libvulkan.mk >"$out/mut-libvulkan.log" 2>&1; then
	echo "FAIL: mutation (extra libvulkan source) unexpectedly passed"
	exit 1
fi
echo "MUTATION_OK: libvulkan extra source detected"

echo "PASS"
