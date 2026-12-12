#!/bin/sh
# Package and upload the local x86_64 Chromium build cache to R2 under a versioned name.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

set -eu

ARCH="x86_64"
TAG="${ZEDBSD_CHROMIUM_CACHE_TAG:-rev-0}"
REPO="${ZEDBSD_GITHUB_REPO:-awemorris/zedBSD}"

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(CDPATH= cd -- "$SCRIPT_DIR/../../.." && pwd)"
MAKEFILE="$SCRIPT_DIR/Makefile"

VERSION="$(sed -n 's/^EXT_chromium_VERSION := //p' "$MAKEFILE" | head -n 1)"
PATCH_LEVEL="$(sed -n 's/^EXT_chromium_PATCH_LEVEL := //p' "$MAKEFILE" | head -n 1)"
if [ -z "$VERSION" ] || [ -z "$PATCH_LEVEL" ]; then
	echo "error: failed to read Chromium version/patch level from $MAKEFILE" >&2
	exit 1
fi

# The cache name carries a revision; an object is never written twice under
# one name, so a changed archive needs a higher EXT_chromium_CACHE_REV.
CACHE_REV="$(sed -n 's/^EXT_chromium_CACHE_REV := //p' "$MAKEFILE" | head -n 1)"
if [ -z "$CACHE_REV" ]; then
	echo "error: failed to read EXT_chromium_CACHE_REV from $MAKEFILE" >&2
	exit 1
fi
ASSET="zedbsd-chromium-${VERSION}-${PATCH_LEVEL}-${ARCH}-r${CACHE_REV}.tar.gz"
PUBLIC_URL="${R2_PUBLIC_URL:-https://pub-963f6fc4b65f454bbbe43eb2389d3a1b.r2.dev}"
if curl -sfI "$PUBLIC_URL/cache/$ASSET" >/dev/null; then
	echo "error: cache/$ASSET already exists; raise EXT_chromium_CACHE_REV" >&2
	exit 1
fi

CHROMIUM_WORK="$REPO_ROOT/build/packages-$ARCH/chromium"
STAGE_DIR="$CHROMIUM_WORK/stage"
STAGE_LIB="$STAGE_DIR/usr/lib/chromium"
STAGE_STAMP="$STAGE_DIR/.zedbsd-staged"
BUILD_DIR="$CHROMIUM_WORK/build"
LICENSE_FILE="$CHROMIUM_WORK/src/LICENSE"
LLVM_STRIP="$REPO_ROOT/build/llvm/bin/llvm-strip"

if [ ! -f "$STAGE_STAMP" ] || [ ! -x "$STAGE_LIB/chrome" ]; then
	if [ ! -x "$BUILD_DIR/chrome" ]; then
		echo "error: neither staged Chromium ($STAGE_STAMP) nor built binary ($BUILD_DIR/chrome) found for $ARCH" >&2
		exit 1
	fi
	echo "Staging Chromium from $BUILD_DIR..."
	rm -rf "$STAGE_DIR"
	mkdir -p "$STAGE_LIB/locales" "$STAGE_LIB/resources"
	cp -p "$BUILD_DIR/chrome" "$STAGE_LIB/chrome"
	if [ -x "$LLVM_STRIP" ]; then
		"$LLVM_STRIP" --strip-unneeded "$STAGE_LIB/chrome"
	fi
	for f in chrome_100_percent.pak chrome_200_percent.pak icudtl.dat resources.pak snapshot_blob.bin; do
		cp -p "$BUILD_DIR/$f" "$STAGE_LIB/$f"
	done
	for p in "$BUILD_DIR"/locales/*.pak; do
		case "$p" in *_FEMININE.pak|*_MASCULINE.pak|*_NEUTER.pak) continue ;; esac
		cp -p "$p" "$STAGE_LIB/locales/"
	done
	cp -a "$BUILD_DIR/resources/." "$STAGE_LIB/resources/"
	touch "$STAGE_STAMP"
fi

if [ ! -f "$LICENSE_FILE" ]; then
	echo "error: missing Chromium LICENSE at $LICENSE_FILE" >&2
	exit 1
fi

OUT_DIR="$REPO_ROOT/build/releases"
ARCHIVE="$OUT_DIR/$ASSET"
mkdir -p "$OUT_DIR"

echo "Creating $ARCHIVE..."
tar -czf "$ARCHIVE.tmp" -C "$CHROMIUM_WORK" stage src/LICENSE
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
