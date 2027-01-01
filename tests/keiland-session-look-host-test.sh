#!/bin/sh
#
# Checks the scripts that start the desktop: none of them names the look
# (--glass), so the user's setting and an added --simple decide it; the
# session script keeps the start of the line that runs the compositor; the
# shell scripts parse; and moved-configs names every earlier version of the
# session script, so that an upgrade replaces an unedited one.
#
#   sh tests/keiland-session-look-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: keiland-session-look-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
path=userland/desktop/sessiond/session.sh
script=$root/$path
desktop=$root/userland/desktop/wayland/keiland-desktop.in
moved=$root/userland/base/sysinst/moved-configs

failed=0
fail() {
	echo "FAIL: $1"
	failed=$((failed + 1))
}

# The files that start the desktop leave the look to the compositor.
for file in "$path" \
	userland/desktop/wayland/keiland-desktop.in \
	userland/desktop/wayland/data/keiland.desktop \
	userland/desktop/rdpd/session.c; do
	if [ ! -f "$root/$file" ]; then
		fail "$file is missing"
	elif grep -n -e '--glass' "$root/$file" > "$out/glass"; then
		fail "$file names --glass: $(cat "$out/glass")"
	fi
done

# Tools and users add options to this line, so its start stays as it is.
lines=$(grep -c '^exec /usr/bin/wayland --session ' "$script" || true)
[ "$lines" = 1 ] || fail "$path has $lines lines starting \"exec /usr/bin/wayland --session \", not 1"

# The two shell scripts parse.
sh -n "$script" || fail "$path does not parse"
sh -n "$desktop" || fail "userland/desktop/wayland/keiland-desktop.in does not parse"

# Every version the script has had, but the present one, is in moved-configs.
present=$(sha256sum < "$script" | cut -d ' ' -f 1)
git -C "$root" log --full-history --diff-filter=AMR --format=%H -- "$path" > "$out/commits"
versions=0
while read -r commit; do
	digest=$(git -C "$root" show "$commit:$path" | sha256sum | cut -d ' ' -f 1)
	[ "$digest" = "$present" ] && continue
	versions=$((versions + 1))
	grep -q -x "/etc/keiland/session $digest" "$moved" ||
		fail "moved-configs has no line for the version of $commit ($digest)"
done < "$out/commits"
[ $versions -gt 0 ] || fail "no earlier version of $path was found"

if [ $failed -ne 0 ]; then
	echo "keiland-session-look: FAIL ($failed)"
	exit 1
fi
echo "keiland-session-look: PASS"
