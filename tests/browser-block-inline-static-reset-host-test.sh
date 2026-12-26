#!/bin/sh
# Checks that laying out an inline-content block resets direct out-of-flow
# children's static position fields before layout_inline, so button centering
# and table-cell vertical shifting do not accumulate static_y across repeated
# layouts under BROWSER_LAYOUT_MEMO_VERIFY=1.
# Last line: browser-block-inline-static-reset-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-block-inline-static-reset-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-block-inline-static-reset-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-block-inline-static-reset.XXXXXX") || exit 1
fi

# 1. Flex-nested button with inline content and an absolute child.
cat > "$work/button.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>button-static-reset</title>
<style>
.outer { display: flex; flex-direction: column; width: 200px; }
.inner { display: flex; flex-direction: row; width: 200px; }
button { display: block; position: relative; width: 100px; height: 32px; padding: 0; border: 0; }
.abs { position: absolute; }
</style>
<div class="outer"><div class="inner"><button><span class="abs"></span></button></div></div>
PAGE

# 2. Flex-nested table cell with vertical-align: middle, inline content, and an absolute child.
cat > "$work/table-cell.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>table-cell-static-reset</title>
<style>
.outer { display: flex; flex-direction: column; width: 200px; }
.inner { display: flex; flex-direction: row; width: 200px; }
.tbl { display: table; width: 120px; height: 60px; }
.cell { display: table-cell; vertical-align: middle; position: relative; }
.abs { position: absolute; width: 10px; height: 10px; }
</style>
<div class="outer"><div class="inner"><div class="tbl"><div class="cell">hi<span class="abs"></span></div></div></div></div>
PAGE

# 3. Vertical-writing-mode button with zero lines and an absolute child.
cat > "$work/vertical-button.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>vertical-button-static-reset</title>
<style>
.outer { display: flex; flex-direction: column; width: 200px; }
.inner { display: flex; flex-direction: row; width: 200px; }
button { display: block; writing-mode: vertical-rl; position: relative; width: 40px; height: 80px; padding: 0; border: 0; }
.abs { position: absolute; width: 10px; height: 10px; }
</style>
<div class="outer"><div class="inner"><button><span class="abs"></span></button></div></div>
PAGE

# 4. Fill-mode absolute button (second layout_center_button pass) with an absolute child.
cat > "$work/fill-button.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>fill-button-static-reset</title>
<style>
.cb { position: relative; width: 120px; height: 100px; }
button { display: block; position: absolute; top: 0; bottom: 0; left: 0; right: 0; padding: 0; border: 0; }
.abs { position: absolute; width: 10px; height: 10px; }
</style>
<div class="cb"><button><span class="abs"></span></button></div>
PAGE

for page in button table-cell vertical-button fill-button; do
	BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --settle-ms=200 --width=400 --height=400 "$work/$page.html" > "$work/$page.out" 2>&1
	rc=$?
	if [ "$rc" -ne 0 ]; then
		echo "browser-block-inline-static-reset-host-test: FAIL ($page verify exit $rc)"
		tail -n 20 "$work/$page.out"
		exit 1
	fi
	if grep -q "layout memo:" "$work/$page.out"; then
		echo "browser-block-inline-static-reset-host-test: FAIL ($page memo mismatch)"
		grep "layout memo:" "$work/$page.out"
		exit 1
	fi
done

# Verify vertical-rl lineless button places the absolute child centered inside the 40x80 button at (8,8).
timeout 60 "$browser" --dump=layout --settle-ms=200 --width=400 --height=400 "$work/vertical-button.html" > "$work/vertical.dump" 2>&1
rc=$?
if [ "$rc" -ne 0 ]; then
	echo "browser-block-inline-static-reset-host-test: FAIL (vertical dump exit $rc)"
	exit 1
fi
if ! grep -q "block <span> 18.00 8.00 10.00 10.00" "$work/vertical.dump"; then
	echo "browser-block-inline-static-reset-host-test: FAIL (vertical button position)"
	cat "$work/vertical.dump"
	exit 1
fi

echo "browser-block-inline-static-reset-host-test: PASS"
exit 0
