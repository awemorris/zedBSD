#!/bin/sh
# Package and upload the local Clang build cache to R2 under a versioned name.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

set -eu

if [ $# -ne 1 ]; then
	echo "usage: $0 <x86_64|arm64|riscv64>" >&2
	exit 1
fi

ARCH="$1"
case "$ARCH" in
	x86_64|arm64|riscv64) ;;
	*)
		echo "error: unsupported clang cache architecture: $ARCH" >&2
		exit 1
		;;
esac

TAG="${ZEDBSD_CLANG_CACHE_TAG:-rev-0}"
REPO="${ZEDBSD_GITHUB_REPO:-awemorris/zedBSD}"

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(CDPATH= cd -- "$SCRIPT_DIR/../../.." && pwd)"
MAKEFILE="$SCRIPT_DIR/Makefile"
VERSION_MK="$REPO_ROOT/mk/toolchain-llvm/version.mk"

VERSION="$(sed -n -E 's/^(override )?ZEDBSD_LLVM_VERSION := //p' "$VERSION_MK" | head -n 1)"
LLVM_PATCH_LEVEL="$(sed -n -E 's/^(override )?ZEDBSD_LLVM_PATCH_LEVEL := //p' "$VERSION_MK" | head -n 1)"
CLANG_PATCH_LEVEL="$(sed -n -E 's/^(override )?CLANG_PATCH_LEVEL := //p' "$MAKEFILE" | head -n 1)"
# The cache name carries a revision; an object is never written twice under
# one name, so a changed archive needs a higher CLANG_CACHE_REV.
CACHE_REV="$(sed -n 's/^CLANG_CACHE_REV := //p' "$MAKEFILE" | head -n 1)"
if [ -z "$VERSION" ] || [ -z "$LLVM_PATCH_LEVEL" ] || [ -z "$CLANG_PATCH_LEVEL" ] || [ -z "$CACHE_REV" ]; then
	echo "error: failed to read Clang/LLVM version, patch level or CLANG_CACHE_REV" >&2
	exit 1
fi

CLANG_WORK="$REPO_ROOT/build/packages-$ARCH/clang"
STAGE_DIR="$CLANG_WORK/stage"
STAGE_STAMP="$STAGE_DIR/.zedbsd-staged"
LICENSE_FILE="$CLANG_WORK/src/llvm/LICENSE.TXT"

if [ ! -f "$STAGE_STAMP" ] || [ ! -f "$STAGE_DIR/usr/bin/clang-23" ]; then
	echo "error: staged Clang ($STAGE_STAMP) not found for $ARCH" >&2
	exit 1
fi

if [ ! -f "$LICENSE_FILE" ]; then
	echo "error: missing LLVM/Clang LICENSE.TXT at $LICENSE_FILE" >&2
	exit 1
fi

ASSET="zedbsd-clang-${VERSION}-${LLVM_PATCH_LEVEL}-${CLANG_PATCH_LEVEL}-${ARCH}-r${CACHE_REV}.tar.gz"
PUBLIC_URL="${R2_PUBLIC_URL:-https://pub-963f6fc4b65f454bbbe43eb2389d3a1b.r2.dev}"
if curl -sfI "$PUBLIC_URL/cache/$ASSET" >/dev/null; then
	echo "error: cache/$ASSET already exists; raise CLANG_CACHE_REV" >&2
	exit 1
fi
OUT_DIR="$REPO_ROOT/build/releases"
ARCHIVE="$OUT_DIR/$ASSET"
mkdir -p "$OUT_DIR"

echo "Creating $ARCHIVE..."
tar -czf "$ARCHIVE.tmp" -C "$CLANG_WORK" stage src/llvm/LICENSE.TXT
mv -f "$ARCHIVE.tmp" "$ARCHIVE"

SIZE="$(wc -c < "$ARCHIVE" | tr -d ' ')"
SHA256="$(sha256sum "$ARCHIVE" | cut -d ' ' -f 1)"
echo "size:   $SIZE"
echo "sha256: $SHA256"
printf '%s  %s\n' "$SHA256" "$ASSET" > "$ARCHIVE.sha256"

echo "Uploading $ASSET to R2 cache..."
python3 "$REPO_ROOT/mk/tools/release/r2.py" upload "$ARCHIVE" "cache/$ASSET"
python3 "$REPO_ROOT/mk/tools/release/r2.py" upload "$ARCHIVE.sha256" "cache/$ASSET.sha256"
echo "Done: $ASSET"
echo "distinfo lines for the port:"
echo "SHA256 ($ASSET) = $SHA256"
echo "SIZE ($ASSET) = $SIZE"
