#!/bin/sh
# Builds and runs tests/mailer-to-draft-host-test.c: moving a message of the
# Outbox of Mail back into Drafts (the draft made of the message as it would be
# sent, and the move itself in the window, with the resident played by its
# queue and the rules of sending), under ASan and UBSan.  The feed's times are
# made short.
#
#   sh tests/mailer-to-draft-host-test.sh [OUTDIR]
#
# Pictures of the window go to OUTDIR/pictures.
#
# The last line is `mailer-to-draft: PASS` or `mailer-to-draft: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/mailer-to-draft}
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
TIMES="-DML_FEED_RECHECK_MS=600 -DML_FEED_FRONT_MS=700 -DML_FEED_ABSENT_MS=800 -DML_FEED_BROKEN_MS=1500 -DML_FEED_ASK_MS=1500"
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
compile ml "$STRICT" "$U/mailsync/draft.c" "$U/mailsync/send.c"
compile ml "$STRICT" "$U/mailer/compose.c"
# What the removal of an account counts and keeps (keep.c); what it needs no more of is left out by the link.
compile keep "$STRICT -Wno-format-truncation -ffunction-sections" "$U/mailsync/keep.c"
compile ol "$TEST_FLAGS -include tests/accountd-peer-host.h" \
	"$U/libonline/db.c" "$U/libonline/json.c" "$U/libonline/sync-core.c" "$U/libonline/sync.c" \
	"$U/libonline/queue.c" "$U/libonline/queue-run.c" "$U/libonline/pending.c" "$U/libonline/words.c" "$U/libonline/stall.c" \
	"$U/libonline/detail.c" "$U/libonline/control.c" "$U/libonline/keep.c" "$U/mediastorage/json.c" src/libc/openbsd-sha2.c
# The Outbox's test is taken in whole; its functions that this test does not use are let be.
compile test "$TEST_FLAGS -Wno-unused-function" tests/mailer-to-draft-host-test.c
compile ml "$STRICT -Wno-format-truncation -Dmain=mailer_main -DML_CHECK_MS=2000" "$U/mailer/main.c"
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

timeout 120 "$CC" $SAN -Wl,--wrap=main -Wl,--gc-sections -Wl,--wrap=mb_draft_store -Wl,--wrap=ol_watch_send -Wl,--wrap=ol_watch_answer -Wl,--wrap=ol_queue_discard -Wl,--wrap=kl_text_draw -Wl,--wrap=kl_text_draw_fit -Wl,--wrap=kl_text_open \
	-Wl,--wrap=ol_incoming_put -Wl,--wrap=ol_incoming_each \
	-Wl,--wrap=ol_control_server_take -Wl,--wrap=ol_control_server_reply \
	-o "$OUT/mailer-to-draft-host-test" $OBJECTS -pthread -lm || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
cd "$RUN" || exit 2
F=$ROOT/$U/fonts
exec timeout 600 "$OUT/mailer-to-draft-host-test" \
	"$F/mahora/Mahora-Regular.ttf" \
	"$F/droid-sans-fallback/DroidSansFallbackFull.ttf" \
	"$OUT/pictures" 2> log
