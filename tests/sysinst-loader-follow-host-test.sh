#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Builds sysinst with the host's compiler and runs whole upgrades on scratch
# systems, to check that the boot loader in the ESP follows the kernel's
# release also when the kernel itself is not upgraded
# (tests/sysinst-loader-follow-host-test.py).  The release server is a
# stand-in for fetch, and the administrator is root of a user namespace.
# Each run works in a new directory under build/tmp.
#
#   sh tests/sysinst-loader-follow-host-test.sh
#
# The last line is `sysinst-loader-follow-host-test: PASS` or `FAIL (N)`.

tree=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$tree/build/tmp"
out=$(mktemp -d "$tree/build/tmp/sysinst-loader-follow.XXXXXX") || { echo "sysinst-loader-follow-host-test: FAIL (mktemp)"; exit 1; }
export TMPDIR="$out"

# sysinst takes its settings only from a file that nobody else may write.
umask 022
mkdir -p "$out/shim" "$out/server"
mkdir -m 700 "$out/helper"

# sysinst includes zlib as <zlib/zlib.h>; sync() of the whole host is left out.
ln -s "$tree/include/libc/zlib" "$out/shim/zlib"
printf '#include <unistd.h>\n#define sync() ((void)0)\n' > "$out/shim/nosync.h"

# The stand-in for fetch: "fetch -q -o FILE|- [-C CA] URL" gives the files of
# the server directory and adds the request to the file requests.  With a file
# named fail-assets there, only the description of the releases is given.
cat > "$out/fetch" <<'FETCH'
#!/bin/sh
PATH=/usr/bin:/bin
server=$(dirname "$0")/server
to=
url=
while [ $# -gt 0 ]; do
	case $1 in
	-q) ;;
	-o) to=$2; shift ;;
	-C) shift ;;
	*) url=$1 ;;
	esac
	shift
done
name=${url#https://test.invalid/}
echo "$name" >> "$server/requests"
[ "$name" = releases.json ] || [ ! -f "$server/fail-assets" ] || exit 1
[ -f "$server/$name" ] || exit 1
if [ "$to" = - ]; then
	cat "$server/$name"
else
	cp "$server/$name" "$to"
fi
FETCH
chmod 755 "$out/fetch"
printf 'api https://test.invalid/releases.json\nasset zedbsd-system-x86_64.tar\n' > "$out/release.conf"

# The new sysinst that an upgrade of the root file system starts is the same program.
cc -std=gnu99 -D_GNU_SOURCE -I"$tree" -I"$tree/userland/base/sysinst" -I"$out/shim" -include "$out/shim/nosync.h" \
	-DSYSINST_TEST_ENV -DRELEASE_CONFIG="\"$out/release.conf\"" -DPAYLOAD_DIRECTORY="\"$out/helper\"" \
	-DPAYLOAD_FETCH="\"$out/fetch\"" -DPAYLOAD_OWNER=0 -DSYSINST_PROGRAM="\"$out/sysinst\"" \
	"$tree"/userland/base/sysinst/*.c -o "$out/sysinst" || { echo "sysinst-loader-follow-host-test: FAIL (build)"; exit 1; }
timeout 300 /usr/bin/python3 -I "$tree/tests/sysinst-loader-follow-host-test.py" "$out"
