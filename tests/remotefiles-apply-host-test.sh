#!/bin/sh
#
# Builds and runs the host test of the form's Connect and Save and the cards of
# questions in Remote Files' window, with libkeiland's drawing, text and
# widgets and a fake client of the daemon.  The window's sources whose state is
# looked at are read into the test.
#
#   sh tests/remotefiles-apply-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: remotefiles-apply-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
. "$root/tests/remotefiles-view-build.sh"

files=$desktop/remotefiles
# shellcheck disable=SC2086
"$cc" $flags -o "$out/remotefiles-apply-host-test" \
	"$root/tests/remotefiles-apply-host-test.c" "$files/view-list.c" "$files/view-text.c" $sources -lpthread -lm

status=0
# shellcheck disable=SC2086
timeout 300 "$out/remotefiles-apply-host-test" $fonts > "$out/apply.log" 2>&1 || status=$?
grep -v '^note:' "$out/apply.log" || true

if [ $status -ne 0 ] && ! grep -q '^remotefiles-apply: FAIL' "$out/apply.log"; then
	echo "remotefiles-apply: FAIL (1): status $status"
	exit 1
fi
exit $status
