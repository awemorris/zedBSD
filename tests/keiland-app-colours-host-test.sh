#!/bin/sh
# Checks the colours of their own that Calendar, Music, Phone and libkeiland's
# choosers have beside the theme's.
#
#   sh tests/keiland-app-colours-host-test.sh [WORKDIR]
#   TREE=/another/tree sh tests/keiland-app-colours-host-test.sh [WORKDIR]
#
# The colours are macros of the sources, which are cut out of them here and
# built with libkeiland's theme (ui/theme.c) into
# tests/keiland-app-colours-host-test.c.  TREE names another tree whose
# userland/desktop the macros are cut from.  The two choosers' warnings have
# the same names, so that one that is not the other's does not build.  The last
# line is "keiland-app-colours: PASS" or "keiland-app-colours: FAIL".
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
TREE=${TREE:-$ROOT}
WORK=${1:-$ROOT/build/tmp/keiland-app-colours}
CC=${CC:-cc}
D=$TREE/userland/desktop
mkdir -p "$WORK/inc/keiland" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2

# The macros of the sources.
cat "$D/calendar/view.c" "$D/calendar/editor.h" "$D/music/view.c" "$D/phone/view.c" \
    "$D/libkeiland/ui/chooser-view.c" "$D/libkeiland/ui/picker-view.c" |
	grep -E '^#define (CAL_COLOR|PH_COLOR|VIEW_COLOR|VIEW_WARNING)_' > "$WORK/inc/app-colours.h"

# A ground drawn without a name has to follow the desktop's too.
if grep -nE '(ground = |kl_canvas_round\(.*)kl_theme_choose\(' "$D"/calendar/*.c "$D"/music/*.c "$D"/phone/*.c; then
	echo "keiland-app-colours: FAIL (a ground that does not follow the desktop's)"
	exit 1
fi

cd "$ROOT" || exit 2
if ! $CC -std=gnu17 -D_GNU_SOURCE -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I"$WORK/inc" -I. tests/keiland-app-colours-host-test.c \
    userland/desktop/libkeiland/ui/theme.c -lm -o "$WORK/test"; then
	echo "keiland-app-colours: FAIL (did not build)"
	exit 1
fi

exec timeout 60 "$WORK/test"
