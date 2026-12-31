#!/bin/sh
# Builds and runs tests/mailer-drafts-host-test.c: the drafts of the window for
# an account the resident keeps (kept, listed, opened, deleted, and what
# happens when they cannot be written or the account goes), in the feed and in
# the whole window, under ASan and UBSan.  The feed's times are made short, and
# the drafts' writes have test points.
#
#   sh tests/mailer-drafts-host-test.sh [OUTDIR]
#
# Pictures of the window go to OUTDIR/pictures.
#
# The last line is `mailer-drafts: PASS` or `mailer-drafts: FAIL (N)`; exits 2
# if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mailer-drafts}
case "$OUT" in
	/*) ;;
	*) OUT="$PWD/$OUT" ;;
esac
CC=${CC:-cc}

mkdir -p "$OUT/inc/truetype" "$OUT/inc/keiland" "$OUT/obj" "$OUT/pictures" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$OUT/inc/keiland/" || exit 2
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$OUT/inc/$name" || exit 2
done
export TMPDIR="$OUT"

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
		name=$(echo "${src%.c}" | tr / -)
		obj="$OUT/obj/$prefix-$name.o"
		timeout 120 "$CC" $flags $SAN -c "$src" -o "$obj" || exit 2
		OBJECTS="$OBJECTS $obj"
	done
}

OBJECTS=""
TIMES="-DML_FEED_RECHECK_MS=600 -DML_FEED_FRONT_MS=700 -DML_FEED_ABSENT_MS=800 -DML_FEED_BROKEN_MS=1500"
STRICT="-std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -Wdeclaration-after-statement -I$OUT/inc -I. -idirafter include/libc"
TEST_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-format-truncation -I$OUT/inc -I. -I$L -idirafter include/libc"
UI_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -Wno-maybe-uninitialized -I$OUT/inc -I. -I$K -I$L -I$U/libtruetype"
TT_FLAGS="-std=c11 -D_GNU_SOURCE -g -O1 -w -I$OUT/inc -I. -I$U/libtruetype"

# include/libc is searched last: only <sha2.h> is found there.
compile ml "$STRICT $TIMES" "$U/mailer/feed.c"
compile ml "$STRICT" "$U/mailer/account-read.c" "$U/mailer/shown.c" "$U/mailer/outbox.c" "$U/mailer/store.c" \
	"$U/mailer/mime.c" "$U/mailer/jis.c" "$U/mailer/code.c" \
	"$U/mailsync/mailbox.c" "$U/mailsync/waiting.c" "$U/mailsync/local.c" "$U/mailsync/stage.c" \
	"$U/mailer/writing.c" "$U/mailer/restore.c" "$U/mailer/parts.c"
compile ml "$STRICT -DMB_DRAFT_TEST_HOOKS" "$U/mailsync/draft.c"
# compose.c for the drafts; the test keeps its own ml_compose_with.
compile ml "$STRICT -Dml_compose_with=ml_compose_with_linked" "$U/mailer/compose.c"
compile ol "$TEST_FLAGS -include tests/accountd-peer-host.h" \
	"$U/libonline/db.c" "$U/libonline/json.c" "$U/libonline/sync-core.c" "$U/libonline/sync.c" \
	"$U/libonline/queue.c" "$U/libonline/pending.c" "$U/libonline/words.c" "$U/libonline/stall.c" \
	"$U/libonline/detail.c" "$U/libonline/control.c" "$U/mediastorage/json.c" src/libc/openbsd-sha2.c
compile test "$TEST_FLAGS" tests/mailer-drafts-host-test.c
compile ml "$STRICT -Wno-format-truncation -Dmain=mailer_main" "$U/mailer/main.c"
compile ml "$STRICT" "$U/mailer/view.c" "$U/mailer/services.c" "$U/mailer/offers.c" "$U/panes/panes.c" "$U/panes/panes-keep.c"
compile ui "$UI_FLAGS" \
	"$K/canvas.c" "$K/drop-look.c" "$K/text.c" "$K/icons.c" "$K/icons-line.c" "$K/theme.c" \
	"$K/input.c" "$K/scroll.c" "$K/scroll-bar.c" "$K/text-touch.c" \
	"$K/text-bar.c" "$K/text-select.c" "$K/ui.c" "$K/widgets.c" \
	"$K/field.c" "$K/text-area.c" "$K/list.c" "$K/cards.c"
compile kl "$UI_FLAGS" \
	"$L/gesture.c" "$L/motion.c" "$L/scroll.c" "$L/scroll-pad.c" "$L/translate.c" \
	"$U/picture/color-glyph.c" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	"$U/libpng/read.c"
compile tt "$TT_FLAGS" "$U"/libtruetype/*.c

timeout 120 "$CC" $SAN -Wl,--wrap=kl_text_draw -Wl,--wrap=kl_text_draw_fit -Wl,--wrap=kl_text_open \
	-Wl,--wrap=mb_draft_store -Wl,--wrap=ml_shown_make \
	-o "$OUT/mailer-drafts-host-test" $OBJECTS -pthread -lm || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
cd "$RUN" || exit 2
F=$ROOT/$U/fonts
exec timeout 300 "$OUT/mailer-drafts-host-test" \
	"$F/mahora/Mahora-Regular.ttf" \
	"$F/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$OUT/pictures" 2> log
