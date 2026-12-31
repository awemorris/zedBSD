#!/bin/sh
#
# Builds and runs the host test of the form of Remote Files' window with
# libkeiland's drawing, text and widgets, and a fake client of the daemon.
# The pictures are left in OUTDIR as PPM files, and as PNG files when python3
# has PIL.
#
#   sh tests/remotefiles-form-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: remotefiles-form-host-test.sh OUTDIR}
mkdir -p "$out"
out=$(cd "$out" && pwd)
. "$root/tests/remotefiles-view-build.sh"

files=$desktop/remotefiles

# The fields each protocol takes, as the form and the two backends name them.
for name in sftp smb; do
	form_fields=$(grep -E "^	\{ \"$name\"," "$files/form.c" | grep -oE 'RF_FIELD_[A-Z_]+' | sort | tr '\n' ' ')
	backend_fields=$(grep -E '^	RF_FIELD_USER' "$files/$name.c" | grep -oE 'RF_FIELD_[A-Z_]+' | sort | tr '\n' ' ')
	if [ -z "$form_fields" ] || [ "$form_fields" != "$backend_fields" ]; then
		echo "remotefiles-form: FAIL (1): the fields of $name: form '$form_fields' backend '$backend_fields'"
		exit 1
	fi
done

# The form's source is read into the test, so it is not built apart.
# shellcheck disable=SC2086
"$cc" $flags -o "$out/remotefiles-form-host-test" \
	"$root/tests/remotefiles-form-host-test.c" "$files/view.c" "$files/view-list.c" "$files/view-detail.c" \
	"$files/view-text.c" "$files/ask.c" $sources -lpthread -lm

status=0
# shellcheck disable=SC2086
timeout 300 "$out/remotefiles-form-host-test" "$out" $fonts > "$out/form.log" 2>&1 || status=$?
grep -v '^note:' "$out/form.log" || true
remotefiles_pictures "$out"

if [ $status -ne 0 ] && ! grep -q '^remotefiles-form: FAIL' "$out/form.log"; then
	echo "remotefiles-form: FAIL (1): status $status"
	exit 1
fi
exit $status
