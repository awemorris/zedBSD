#!/bin/sh
# Builds and runs tests/files-extract-host-test.c against Files' extraction,
# file operations and open-with table under ASan and UBSan.  Processes are
# started through the test's stand-in; "unzip" is a script that runs the
# archive (a script) with the folder, and tar is the system's.
#
#   sh tests/files-extract-host-test.sh [OUTDIR]
#
# The last line is `files-extract-host-test: PASS` or `FAIL (N)`; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/files-extract-host-test}
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
OUT=$(cd "$OUT" && pwd -P) || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done

cd "$ROOT" || exit 2
U=userland/desktop
F=$U/files
K=$U/libkeiland/ui
L=$U/libkeiland
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -Wno-format-truncation -I$OUT/inc -I. -I$F -I$K -I$L -I$U/libtruetype -idirafter $ROOT/include/libc"

OBJECTS=""
for src in tests/files-extract-host-test.c \
	"$F/extract.c" "$F/apps.c" "$F/actions.c" "$F/undo.c" "$F/task.c" "$F/task-run.c" "$F/work.c" \
	"$F/trash.c" "$F/clip.c" "$F/select.c" "$F/dir.c" "$F/mime.c" \
	"$F/places.c" "$F/mounts.c" "$U/open-with/open-with.c" \
	"$L/translate.c"; do
	obj="$OUT/obj/$(basename "$src" .c).o"
	timeout 120 "$CC" $FLAGS $SAN -pthread -c "$src" -o "$obj" || exit 2
	OBJECTS="$OBJECTS $obj"
done
for src in "$K/input.c"; do
	obj="$OUT/obj/ui-$(basename "$src" .c).o"
	timeout 120 "$CC" $FLAGS $SAN -pthread -c "$src" -o "$obj" || exit 2
	OBJECTS="$OBJECTS $obj"
done
timeout 120 "$CC" $SAN -pthread -o "$OUT/files-extract-host-test" $OBJECTS -lm || exit 2

work_dir=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
mkdir "$work_dir/bin" || exit 2
# The stand-in: unzip -o -d FOLDER ARCHIVE runs ARCHIVE with FOLDER.
printf '#!/bin/sh\nexec /bin/sh "$4" "$3"\n' > "$work_dir/bin/unzip" || exit 2
chmod 755 "$work_dir/bin/unzip" || exit 2
cd "$work_dir" || exit 2
exec timeout 300 "$OUT/files-extract-host-test" "$work_dir" "$work_dir/bin:/usr/bin:/bin"
