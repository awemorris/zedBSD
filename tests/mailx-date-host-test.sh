#!/bin/sh
# Checks that mailx writes the date of a From line in UTC and shows it in the
# local time.
#   sh tests/mailx-date-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname "$0")/.." || exit 1
work=${TMPDIR:-$PWD/build/tmp}/mailx-date.$$
mkdir -p "$work" || exit 1
cat >"$work/test.c" <<'C'
#include "userland/base/mailx/mailx.h"
#include <stdio.h>
int
main(int argc, char **argv)
{
	char text[32];
	char shown[17];

	mx_date_ctime((time_t)1797330600, text);
	puts(text);
	puts(mx_date_local(text, shown) == 0 ? shown : "none");
	puts(mx_date_local("Tue Foo 15 10:30:00 2026", shown) == 0 ? shown : "none");
	puts(mx_date_local("Tue Dec 15 10:30", shown) == 0 ? shown : "none");
	return argc < 0 || argv == NULL;
}
C
# Only the date functions are called; the rest of the unit is left out by the linker.
${CC:-cc} -std=gnu99 -D_GNU_SOURCE -Wall -Wextra -Werror -ffunction-sections -Wl,--gc-sections \
	-I. "$work/test.c" userland/base/mailx/header.c userland/base/mailx/util.c \
	-o "$work/test" || { echo "FAIL (build)"; exit 1; }
TZ=JST-9 "$work/test" >"$work/got"
cat >"$work/want" <<'W'
Tue Dec 15 10:30:00 2026
Tue Dec 15 19:30
none
none
W
diff "$work/want" "$work/got" || { echo "mailx-date-host-test: FAIL"; exit 1; }
echo "mailx-date-host-test: PASS"
