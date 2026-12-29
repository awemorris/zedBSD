#!/bin/sh
# Host unit, integration, and negative-guard tests for StratoHAL save path
# confinement and save directory selection.  Run from the repository root:
#
#   sh userland/desktop/libstrato/strato/tests/savepath-test.sh [OUT]

set -eu

out=${1:-build/tmp/savepath-test}
case "$out" in
/*) ;;
*) out="$PWD/$out" ;;
esac

src=userland/desktop/libstrato/strato/src
tests=userland/desktop/libstrato/strato/tests
flags="-std=gnu17 -g -O1 -Wall -Wextra -Werror -D_GNU_SOURCE -DHAL_TARGET_ZEDBSD -I. -Iapps/keiland/include -Iuserland/desktop/libstrato/strato/include -I$src -DHAL_USE_OWN_PNG -DHAL_USE_OWN_JPEG -DHAL_USE_OWN_WEBP -DHAL_USE_OWN_VORBIS -DHAL_USE_OWN_FONT"

mkdir -p "$out/work" "$out/mutants" "$out/tmp"
TMPDIR="$out/tmp"
export TMPDIR

echo "== savepath-test (ASan + UBSan)"
cc $flags -fsanitize=address,undefined "$tests/savepath-test.c" -lm -o "$out/savepath-test"
timeout 30 "$out/savepath-test" "$out/work"

# Verify that dropping each security guard causes the test suite to fail.
check_mutant() {
	name=$1
	file=$2
	sed_expr=$3
	mdir="$out/mutants/$name"

	mkdir -p "$mdir/work"
	cp "$src/klmain.c" "$src/stdfile.c" "$src/stdfile.h" "$tests/savepath-test.c" "$mdir/"
	sed -i "$sed_expr" "$mdir/$file"

	cc $flags -I"$mdir" "$mdir/savepath-test.c" -lm -o "$mdir/savepath-test"
	if timeout 5 "$mdir/savepath-test" "$mdir/work" >/dev/null 2>&1; then
		echo "FAIL: mutant $name unexpectedly passed!" >&2
		exit 1
	fi
	echo "PASS: mutant $name caught"
}

check_mutant "no-nofollow-write" "klmain.c" 's/O_WRONLY | O_CREAT | O_NOFOLLOW/O_WRONLY | O_CREAT/'
check_mutant "no-nlink-check" "klmain.c" 's/if (file_stat\.st_nlink > 1)/if (0 \&\& file_stat.st_nlink > 1)/'
check_mutant "no-nonblock-fifo" "klmain.c" 's/O_NOFOLLOW | O_NONBLOCK/O_NOFOLLOW/'
check_mutant "no-cloexec-write" "klmain.c" 's/O_NOCTTY | O_CLOEXEC/O_NOCTTY/'
check_mutant "no-dotdot-reject" "stdfile.c" 's/parsed\.has_dotdot/0/'
check_mutant "no-save-symlink-check" "klmain.c" 's/O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC/O_RDONLY | O_DIRECTORY | O_CLOEXEC/'

echo "ALL savepath-test checks passed."
