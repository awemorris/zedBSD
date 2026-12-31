#!/bin/sh
# Builds and runs tests/mailer-words-host-test.c against Mail's view, main,
# store, the shared panes component, and libkeiland's drawing, input,
# settings and translation code under ASan and UBSan with an isolated HOME
# inside OUTDIR.
#
#   sh tests/mailer-words-host-test.sh [OUTDIR]
#
# The last line is `mailer-words-host-test: PASS` or `FAIL (N)`; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mailer-words-host-test}
case "$OUT" in
	/*) ;;
	*) OUT="$PWD/$OUT" ;;
esac
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done

cd "$ROOT" || exit 2
U=userland/desktop
K=$U/libkeiland/ui
L=$U/libkeiland
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"

compile() {
	prefix=$1
	flags=$2
	shift 2
	for src in "$@"; do
		obj="$OUT/obj/$prefix-$(basename "$src" .c).o"
		timeout 120 "$CC" $flags $SAN -c "$src" -o "$obj" || exit 2
		OBJECTS="$OBJECTS $obj"
	done
}

OBJECTS=""
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I."
TEST_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation -Wno-maybe-uninitialized -I$OUT/inc -I. -I$L"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

compile ml "$STRICT" "$U/mailer/account.c" "$U/mailer/view.c" "$U/mailer/services.c" "$U/mailer/store.c" "$U/mailer/shown.c" "$U/mailer/outbox.c" "$U/libonline/words.c" "$U/panes/panes.c" "$U/panes/panes-keep.c" "$U/mailer/writing.c"
# What writing.c takes to read the receivers of a message to send.
compile ml "$STRICT" "$U/mailer/mime.c" "$U/mailer/jis.c" "$U/mailer/code.c"
# What writing.c takes from the drafts' part, and what that takes.
compile ol "$TEST_FLAGS -include tests/accountd-peer-host.h -idirafter include/libc" \
	"$U/mailsync/draft.c" "$U/mailsync/waiting.c" "$U/mailsync/mailbox.c" \
	"$U/libonline/db.c" "$U/libonline/json.c" "$U/libonline/sync-core.c" \
	"$U/libonline/queue.c" "$U/libonline/pending.c" "$U/libonline/stall.c" \
	"$U/libonline/detail.c" src/libc/openbsd-sha2.c
compile ms "$TEST_FLAGS -idirafter include/libc" "$U/mediastorage/json.c"
compile absent "$STRICT" tests/mailer-feed-absent.c
compile test "$TEST_FLAGS -Wno-unused-function -Wno-unused-const-variable" tests/mailer-words-host-test.c
compile ui "$UI_FLAGS" \
	"$K/canvas.c" "$K/drop-look.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c"
compile kl "$UI_FLAGS" \
	"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
	"$L/settings-cache.c" "$L/settings-app.c" "$U/settings-keys/settings-keys.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	"$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c

timeout 120 "$CC" $SAN -Wl,--wrap=kl_text_draw -Wl,--wrap=kl_text_draw_fit -Wl,--wrap=kl_button \
	-o "$OUT/mailer-words-host-test" $OBJECTS -pthread -lm || exit 2

home_dir=$(mktemp -d "$OUT/home.XXXXXX") || exit 2
F=$U/fonts
exec timeout 300 "$OUT/mailer-words-host-test" \
	"$F/mahora/Mahora-Regular.ttf" \
	"$F/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$home_dir"
