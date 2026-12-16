#!/bin/sh
# Builds and runs tests/fatal-lock-try-host-test.c against fatal_lock_try()
# cut out of each driver that has it.  Usage: tests/fatal-lock-try-host-test.sh [workdir]
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-${TMPDIR:-/tmp}/fatal-lock-try-host-test}
mkdir -p "$work"
for src in src/drivers/generic/fb-text.c src/drivers/platform/pcat/graphics/text.c \
    src/drivers/platform/pc98/graphics/text.c; do
	name=$(echo "$src" | tr '/.' '__')
	body="$work/$name.inc"
	# The function's text, from its "static void" line to the closing brace.
	awk '
		/^static void$/ { held = $0; next }
		held != "" && /^fatal_lock_try\($/ { print held; held = ""; on = 1 }
		held != "" { held = "" }
		on { print }
		on && /^}$/ { exit }
	' "$root/$src" > "$body"
	test -s "$body"
	cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -DFATAL_LOCK_TRY_BODY="\"$body\"" \
	    "$root/tests/fatal-lock-try-host-test.c" -o "$work/$name.bin"
	"$work/$name.bin"
done
