#!/bin/sh
#
# Checks App Home's default list (apps.conf): the places of Remote Desktop
# and System Monitor, that every platform's package list holds the programs
# of the first twelve entries (a missing one would move the later ones up),
# and that moved-configs names every earlier version of the file, so that an
# upgrade replaces an unedited one.
#
#   sh tests/apps-conf-order-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: apps-conf-order-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
path=userland/desktop/wayland/apps.conf
list=$root/$path
moved=$root/userland/base/sysinst/moved-configs

failed=0
fail() {
	echo "FAIL: $1"
	failed=$((failed + 1))
}

# The entries in order: "name|command|...", without comments and empty lines.
grep -v -e '^#' -e '^$' "$list" > "$out/entries"
name() {
	sed -n "${1}p" "$out/entries" | cut -d '|' -f 1
}
place() {
	got=$(name "$1")
	[ "$got" = "$2" ] || fail "entry $1 is \"$got\", not \"$2\""
}
place 9 "Text Editor"
place 10 "Remote Desktop"
place 11 "Terminal"
place 12 "Settings"
installer=$(cut -d '|' -f 1 "$out/entries" | grep -n -x 'Installer' | cut -d : -f 1)
if [ -z "$installer" ]; then
	fail "no Installer entry"
else
	place $((installer + 1)) "System Monitor"
	place $((installer + 2)) "X terminal"
fi

# Each platform installs the packages of the first twelve entries' programs.
head -n 12 "$out/entries" | cut -d '|' -f 2 | sed 's/ .*//; s|.*/||' > "$out/packages"
for platform in x86_64 rpi4 rpi5 vf2; do
	while read -r package; do
		grep -q -E "^[[:space:]]+$package( \\\\)?\$" "$root/mk/platform-$platform/defaults.mk" ||
			fail "$platform does not list the package $package"
	done < "$out/packages"
done

# Every version the file has had, but the present one, is in moved-configs.
present=$(sha256sum < "$list" | cut -d ' ' -f 1)
git -C "$root" log --full-history --diff-filter=AMR --format=%H -- "$path" > "$out/commits"
versions=0
while read -r commit; do
	digest=$(git -C "$root" show "$commit:$path" | sha256sum | cut -d ' ' -f 1)
	[ "$digest" = "$present" ] && continue
	versions=$((versions + 1))
	grep -q -x "/etc/keiland/apps.conf $digest" "$moved" ||
		fail "moved-configs has no line for the version of $commit ($digest)"
done < "$out/commits"
[ $versions -gt 0 ] || fail "no earlier version of $path was found"

if [ $failed -ne 0 ]; then
	echo "apps-conf-order: FAIL ($failed)"
	exit 1
fi
echo "apps-conf-order: PASS"
