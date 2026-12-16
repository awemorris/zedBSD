#!/bin/sh
# Builds and runs tests/text-putc-fatal-host-test.c against text_putc_fatal()
# cut out of the PC-98 text driver, and checks that the driver's operations
# table and the console it publishes are the ones a panic report needs.
# Usage: tests/text-putc-fatal-host-test.sh [workdir]
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
work=${1:-${TMPDIR:-$root/build/tmp}/text-putc-fatal-host-test}
mkdir -p "$work"
src=src/drivers/platform/pc98/graphics/text.c
body="$work/text_putc_fatal.inc"

# The tree the wiring is read from; a mutation check points it at a changed copy.
tree=${TEXT_PUTC_FATAL_TREE:-$root}

# The function's text, from its "static void" line to the closing brace.
awk '
	/^static void$/ { held = $0; next }
	held != "" && /^text_putc_fatal\($/ { print held; held = ""; on = 1 }
	held != "" { held = "" }
	on { print }
	on && /^}$/ { exit }
' "$tree/$src" > "$body"
test -s "$body"
cc -std=gnu11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -DTEXT_PUTC_FATAL_BODY="\"$body\"" \
    "$root/tests/text-putc-fatal-host-test.c" -o "$work/text-putc-fatal.bin"
"$work/text-putc-fatal.bin"

# The operations table has the fatal and the try forms.
grep -q '^	\.putc_fatal = text_putc_fatal,$' "$tree/$src"
grep -q '^	\.putc_try = text_putc_try,$' "$tree/$src"

# The kernel's console is the text layer's, so a panic report goes to putc_fatal; the driver's
# own writer, which takes the lock, is not published.
for f in $src src/drivers/platform/pc98/graphics/backend.c; do
	grep -q 'kern_log_console_publish(kern_text_kernel_putc, kern_text_kernel_putc_try)' "$tree/$f"
	if grep -q 'kern_log_console_publish(drv_pc98_text_putc' "$tree/$f"; then
		echo "$f publishes the locking writer" >&2
		exit 1
	fi
done
echo "text-putc-fatal-host-test: wiring ok"
