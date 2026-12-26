#!/bin/sh
# Verifies that background-attachment: local preserves its computed value in
# single and multi-layer declarations and paints relative to the scrollable
# overflow area of a scroll container, while fixed, scroll, and non-scrolling
# boxes remain unchanged (CSS Backgrounds and Borders 3 section 2.5).
# Last line: browser-background-attachment-local-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-background-attachment-local-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-background-attachment-local-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-background-attachment-local.XXXXXX") || exit 1
fi

cat > "$work/computed.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
#one { background-image: linear-gradient(red, blue); background-attachment: local; }
#multi { background-image: linear-gradient(red, red), linear-gradient(blue, blue), linear-gradient(green, green); background-attachment: fixed, local, scroll; }
#scr { background-image: linear-gradient(red, blue); background-attachment: scroll; }
#fix { background-image: linear-gradient(red, blue); background-attachment: fixed; }
</style>
<body>
<div id="one"></div>
<div id="multi"></div>
<div id="scr"></div>
<div id="fix"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
check('computed-single-local', getComputedStyle(document.getElementById('one')).backgroundAttachment, 'local');
check('computed-multi-layer', getComputedStyle(document.getElementById('multi')).backgroundAttachment, 'fixed, local, scroll');
check('computed-scroll', getComputedStyle(document.getElementById('scr')).backgroundAttachment, 'scroll');
check('computed-fixed', getComputedStyle(document.getElementById('fix')).backgroundAttachment, 'fixed');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

make_scroll_page() {
	out_html=$1
	scroll_y=$2
	cat > "$out_html" <<HTML
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  overflow: hidden;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: local;
  background-repeat: no-repeat;
}
#inner { height: 200px; }
</style>
<body>
<div id="box"><div id="inner"></div></div>
<script>document.getElementById('box').scrollTop = $scroll_y;</script>
</body>
HTML
}

make_scroll_page "$work/scroll0.html" 0
make_scroll_page "$work/scroll60.html" 60
make_scroll_page "$work/scroll100.html" 100

cat > "$work/nonscroll_local.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: local;
  background-repeat: no-repeat;
}
</style>
<body><div id="box"></div></body>
HTML

cat > "$work/nonscroll_scroll.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: scroll;
  background-repeat: no-repeat;
}
</style>
<body><div id="box"></div></body>
HTML

cat > "$work/overflow_clip.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  overflow: clip;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: local;
  background-repeat: no-repeat;
}
#inner { height: 200px; }
</style>
<body><div id="box"><div id="inner"></div></div></body>
HTML

cat > "$work/border_local.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  border: 30px solid transparent;
  overflow: hidden;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: local;
  background-repeat: repeat;
}
#inner { height: 200px; }
</style>
<body><div id="box"><div id="inner"></div></div></body>
HTML

cat > "$work/border_scroll.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  border: 30px solid transparent;
  overflow: hidden;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: scroll;
  background-repeat: repeat;
}
#inner { height: 200px; }
</style>
<body><div id="box"><div id="inner"></div></div></body>
HTML

cat > "$work/rtl_local.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  width: 100px;
  height: 100px;
  direction: rtl;
  overflow: hidden;
  background-image: linear-gradient(to right, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: local;
  background-repeat: no-repeat;
}
#inner { width: 200px; height: 100px; }
</style>
<body><div id="box"><div id="inner"></div></div></body>
HTML

cat > "$work/colrev_local.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
#box {
  display: flex;
  flex-direction: column-reverse;
  width: 100px;
  height: 100px;
  overflow: hidden;
  background-image: linear-gradient(to bottom, #ff0000 0%, #ff0000 50%, #0000ff 50%, #0000ff 100%);
  background-attachment: local;
  background-repeat: no-repeat;
}
#inner { flex: none; width: 100px; height: 200px; }
</style>
<body><div id="box"><div id="inner"></div></div></body>
HTML

failed=0
for mode in single threads; do
	tflag=""
	[ "$mode" = "threads" ] && tflag="--threads"
	if [ -n "$tflag" ]; then
		timeout 60 "$browser" "$tflag" --run --settle-ms=300 --width=200 --height=200 "$work/computed.html" > "$work/${mode}_computed.out" 2>&1
		for p in scroll0 scroll60 scroll100 nonscroll_local nonscroll_scroll overflow_clip rtl_local colrev_local; do
			timeout 60 "$browser" "$tflag" --render --settle-ms=300 --width=120 --height=120 --output="$work/${mode}_${p}.ppm" "$work/${p}.html" >/dev/null 2>&1
		done
		for p in rtl_local colrev_local; do
			timeout 60 "$browser" "$tflag" --render-gpu --settle-ms=300 --width=120 --height=120 --output="$work/${mode}_gpu_${p}.ppm" "$work/${p}.html" >/dev/null 2>&1
		done
		for p in border_local border_scroll; do
			timeout 60 "$browser" "$tflag" --render --settle-ms=300 --width=160 --height=160 --output="$work/${mode}_${p}.ppm" "$work/${p}.html" >/dev/null 2>&1
		done
	else
		timeout 60 "$browser" --run --settle-ms=300 --width=200 --height=200 "$work/computed.html" > "$work/${mode}_computed.out" 2>&1
		for p in scroll0 scroll60 scroll100 nonscroll_local nonscroll_scroll overflow_clip rtl_local colrev_local; do
			timeout 60 "$browser" --render --settle-ms=300 --width=120 --height=120 --output="$work/${mode}_${p}.ppm" "$work/${p}.html" >/dev/null 2>&1
		done
		for p in rtl_local colrev_local; do
			timeout 60 "$browser" --render-gpu --settle-ms=300 --width=120 --height=120 --output="$work/${mode}_gpu_${p}.ppm" "$work/${p}.html" >/dev/null 2>&1
		done
		for p in border_local border_scroll; do
			timeout 60 "$browser" --render --settle-ms=300 --width=160 --height=160 --output="$work/${mode}_${p}.ppm" "$work/${p}.html" >/dev/null 2>&1
		done
	fi

	grep -E '^(PASS|FAIL|DONE) ' "$work/${mode}_computed.out" | sed "s/^/[$mode] /"
	if ! grep -q '^DONE PASS$' "$work/${mode}_computed.out"; then
		failed=1
	fi

	if ! /usr/bin/python3 - "$work" "$mode" <<'PY'; then
import os, sys

work, mode = sys.argv[1], sys.argv[2]
def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    # Parse P6 header
    i = 0
    tokens = []
    while len(tokens) < 4:
        while i < len(data) and data[i] in b" \t\r\n":
            i += 1
        if data[i:i+1] == b"#":
            while i < len(data) and data[i:i+1] != b"\n":
                i += 1
            continue
        j = i
        while j < len(data) and data[j] not in b" \t\r\n":
            j += 1
        tokens.append(data[i:j])
        i = j
    i += 1
    w, h = int(tokens[1]), int(tokens[2])
    raw = data[i:]
    def px(x, y):
        off = (y * w + x) * 3
        return (raw[off], raw[off + 1], raw[off + 2])
    return raw, px

ok = True
def check_px(label, got, want):
    global ok
    if got == want:
        print(f"[{mode}] PASS {label}")
    else:
        print(f"[{mode}] FAIL {label}: got {got} want {want}")
        ok = False

_, p0 = read_ppm(os.path.join(work, f"{mode}_scroll0.ppm"))
check_px("scroll0-y10-red", p0(50, 10), (255, 0, 0))
check_px("scroll0-y90-red", p0(50, 90), (255, 0, 0))

_, p60 = read_ppm(os.path.join(work, f"{mode}_scroll60.ppm"))
check_px("scroll60-y10-red", p60(50, 10), (255, 0, 0))
check_px("scroll60-y45-blue", p60(50, 45), (0, 0, 255))

_, p100 = read_ppm(os.path.join(work, f"{mode}_scroll100.ppm"))
check_px("scroll100-y10-blue", p100(50, 10), (0, 0, 255))
check_px("scroll100-y90-blue", p100(50, 90), (0, 0, 255))

raw_loc, _ = read_ppm(os.path.join(work, f"{mode}_nonscroll_local.ppm"))
raw_scr, _ = read_ppm(os.path.join(work, f"{mode}_nonscroll_scroll.ppm"))
if raw_loc == raw_scr:
    print(f"[{mode}] PASS nonscroll-matches-scroll")
else:
    print(f"[{mode}] FAIL nonscroll-matches-scroll: pixel buffers differ")
    ok = False

_, pclip = read_ppm(os.path.join(work, f"{mode}_overflow_clip.ppm"))
check_px("overflow-clip-y10-red", pclip(50, 10), (255, 0, 0))
check_px("overflow-clip-y90-blue", pclip(50, 90), (0, 0, 255))

_, pbl = read_ppm(os.path.join(work, f"{mode}_border_local.ppm"))
check_px("border-local-top-white", pbl(70, 10), (255, 255, 255))
check_px("border-local-inside-red", pbl(70, 50), (255, 0, 0))
check_px("border-local-bottom-white", pbl(70, 145), (255, 255, 255))

_, pbs = read_ppm(os.path.join(work, f"{mode}_border_scroll.ppm"))
if pbs(70, 10) != (255, 255, 255):
    print(f"[{mode}] PASS border-scroll-paints-under-border")
else:
    print(f"[{mode}] FAIL border-scroll-paints-under-border: got {pbs(70, 10)}")
    ok = False

for backend, prefix in [("sw", ""), ("gpu", "gpu_")]:
    _, prtl = read_ppm(os.path.join(work, f"{mode}_{prefix}rtl_local.ppm"))
    check_px(f"rtl-local-{backend}-x10-blue", prtl(10, 50), (0, 0, 255))
    check_px(f"rtl-local-{backend}-x90-blue", prtl(90, 50), (0, 0, 255))

    _, pcol = read_ppm(os.path.join(work, f"{mode}_{prefix}colrev_local.ppm"))
    check_px(f"colrev-local-{backend}-y10-blue", pcol(50, 10), (0, 0, 255))
    check_px(f"colrev-local-{backend}-y90-blue", pcol(50, 90), (0, 0, 255))

sys.exit(0 if ok else 1)
PY
		failed=1
	fi
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
