#!/bin/sh
#
# Pages that show shared images (userland/desktop/libbrowser/paint/
# shared-image.h) on the host: the engine's objects of the Linux build
# (apps/browser/linux/Makefile) linked with tests/browser-shared-image-host-test.c,
# drawn on lavapipe with the Khronos validation layer where it is installed.
# Then three pages of text, images and canvas 2D are drawn with --render-gpu
# by this build and, when BASELINE names another build's browser (with its
# libraries in BASELINE_LIB), must give the same pixels.
#
#   sh tests/browser-shared-image-host-test.sh
#   BASELINE=path/to/browser BASELINE_LIB=path/to/lib sh tests/browser-shared-image-host-test.sh
#
# With SHARED_SANITIZE=1 the engine and the test are built with AddressSanitizer
# and UndefinedBehaviorSanitizer (CC=gcc is used), and the pages are not drawn.
# The last line is "browser-shared-image-host-test: PASS" or "... FAIL".
#
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
set -u

cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
name=browser-shared-image-host-test
out=build/tmp/$name
mkdir -p "$out"
icd=/usr/share/vulkan/icd.d/lvp_icd.json
[ -f "$icd" ] || { echo "$name: FAIL (lavapipe is missing: $icd)"; exit 1; }

if [ "${SHARED_SANITIZE:-0}" = 1 ]; then
	compiler=gcc
	build=build/browser-linux-asan-gcc
	sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
	set -- CC=gcc MIKUSCAPE_LINUX_SANITIZE=address,undefined MIKUSCAPE_LINUX_BUILD=$build
else
	compiler=${CC:-cc}
	build=build/browser-linux
	sanitize=""
	set -- CC="$compiler"
fi

make -f apps/browser/linux/Makefile -j4 "$@" browser >"$out/make.log" 2>&1 ||
	{ echo "$name: FAIL (build, see $out/make.log)"; exit 1; }
objects=$(make -s -f apps/browser/linux/Makefile "$@" --eval='print-objects: ; @echo $(MIKUSCAPE_LINUX_ENGINE_OBJECTS)' print-objects) ||
	{ echo "$name: FAIL (the engine's objects)"; exit 1; }
lib=$build/lib

# The sanitizers refuse the deep binding with which the layer's libvulkan loads the system's, so
# they run with the system's loader and a directory of the engine's other libraries.
if [ "${SHARED_SANITIZE:-0}" = 1 ]; then
	mkdir -p "$out/asan-lib"
	for library in libtruetype.so libjpeg.so libpng.so libz.so libgif.so; do
		ln -sf "$root/$lib/$library" "$out/asan-lib/$library"
	done
	lib=$out/asan-lib
fi

# The engine's objects and the words of the flags are split on purpose.
# shellcheck disable=SC2086
$compiler -std=gnu11 -D_GNU_SOURCE -DVM_HEAP_NEW=1 -O1 -g -Wall -Wextra -Werror $sanitize \
    -I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
    tests/$name.c userland/tests/browser-threads/threads-posix.c userland/desktop/libbrowser/bind/webgl-none.c userland/desktop/libbrowser/bind/webgpu-none.c $objects \
    -L"$lib" -l:libtruetype.so -l:libjpeg.so -l:libpng.so -l:libz.so -l:libgif.so -l:libvulkan.so.1 -lm -ldl -lpthread \
    -Wl,-rpath,"$root/$lib" -o "$out/test" >"$out/link.log" 2>&1 ||
	{ cat "$out/link.log"; echo "$name: FAIL (link)"; exit 1; }

layers=''
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	layers=VK_LAYER_KHRONOS_validation
fi
VK_DRIVER_FILES=$icd VK_INSTANCE_LAYERS=$layers ASAN_OPTIONS=detect_leaks=0 timeout 600 "$out/test" >"$out/run.log" 2>&1
status=$?
cat "$out/run.log"
errors=$(grep -c 'Validation Error' "$out/run.log")
echo "validation layer: ${layers:-not installed}, errors: $errors"
if [ "$status" -ne 0 ] || [ "$errors" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi

# The pages without shared images, the same as before.
if [ "${SHARED_SANITIZE:-0}" != 1 ]; then
	png='iVBORw0KGgoAAAANSUhEUgAAABAAAAAMCAYAAABr5z2BAAACMUlEQVR42g3QoY6sMAAF0Np1ZINbgxiBmQQ1qskgkcWiSEAiMCRV5DoMohbXYDGI2klQE9wgVyBY+xR/cB8/cMQRQgh44guB+EYkfhCLG5W4MxcP1uJJiARGpLAiwywKLKLiJhoeouUpOgrhf8HzvxH4P4j8G2L/TuU/mPtP1n5C+CmMn8H6BWa/wuI33PyWh9/x9M0FhN/wwh8E4Q1ReEccPqjCJ/MwYR2mRJjBhAVsWGEOGyxhyy3seISGZzhcgPyhJ28M5J2RfDCWTyiZIJcpapkBsqCRFa1sOMuWi+ywSYNDDjjlCCHUjZ66M1APRurJWCVQKkWuMtSqAFRFoxpa1XJWHRdlsKkBhxpxqukCyju98sGgfDIqE8ZlClVmyMsCdVkBZUNTtrRlx7k0XMoBWzniKCecpbsA/YCnnwh0gkiniHVGpQvmumKtG0K3MLqD1QazHrDokZueeGjHU7+ug/4Jr08Q9CmiPkPcF1R9xbxvWPct0XcwvYHtB8z9iKWfuPWOR//i2b8vwCbwbIrAZohsgdhWVLZhblvWtiOsgbEDrB0x2wmLddzsi4d987SfC3ApPZcxcAUjVzF2DZRrkbsOtTOAG2jcSOsmzs5xcS9s7o3DfXC63+tgzeitBYO1YrQ2jNcWau2Qrwb1OgDrSLNOtKvjvL64rG9s6wfH+otz/buAvaC3Vwz2htHeMt47qN0g3wfU+wjsE83uaPcX5/3NZf9g239x7H8493/4Dw4dk/A3ccckAAAAAElFTkSuQmCC'
	cat >"$out/text.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;width:400px;background:#fff;font:14px sans-serif">
<h1 style="color:#135">Heading of a page</h1>
<p>A paragraph of <b>bold</b>, <i>italic</i> and <span style="background:#fd8">marked</span> words, long enough to wrap onto a second line.</p>
<div style="opacity:.6;transform:rotate(3deg);background:#8cf;padding:6px;box-shadow:2px 2px 6px #000">A turned card with a shadow</div>
<div style="height:40px;background:linear-gradient(90deg,#f00,#00f);border-radius:12px;margin:8px"></div>
HTML
	cat >"$out/images.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;width:400px;background:#fff">
<img src="data:image/png;base64,$png" width="160" height="120"><img src="data:image/png;base64,$png" width="16" height="12">
<div style="width:120px;height:90px;overflow:hidden;border-radius:30px"><img src="data:image/png;base64,$png" width="200" height="150"></div>
<div style="width:100px;height:60px;background:url(data:image/png;base64,$png);transform:scale(1.5);transform-origin:0 0"></div>
<img src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40'><circle cx='20' cy='20' r='18' fill='%23a33'/></svg>" width="80" height="80">
HTML
	cat >"$out/canvas.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;width:400px;background:#fff">
<canvas id="c" width="300" height="200"></canvas><canvas id="d" width="100" height="100"></canvas>
<script>
var x = document.getElementById('c').getContext('2d');
x.fillStyle = '#c33'; x.fillRect(10, 10, 120, 80);
x.save(); x.shadowBlur = 6; x.shadowColor = '#000'; x.fillStyle = '#3c3'; x.fillRect(60, 60, 100, 60); x.restore();
x.beginPath(); x.arc(200, 100, 70, 0, 4); x.strokeStyle = '#33c'; x.lineWidth = 9; x.stroke();
x.fillStyle = '#000'; x.font = '18px sans-serif'; x.fillText('canvas text', 20, 180);
var y = document.getElementById('d').getContext('2d');
var p = y.createImageData(100, 100);
for (var i = 0; i < p.data.length; i++) p.data[i] = (i * 7) & 255;
y.putImageData(p, 0, 0); y.drawImage(document.getElementById('c'), 0, 0, 100, 60);
</script>
HTML
	failed=0
	for page in text images canvas; do
		VK_DRIVER_FILES=$icd timeout 200 "$build/bin/browser" --render-gpu --output="$out/$page.new.ppm" --width=400 --height=400 --settle-ms=2000 "$out/$page.html" >"$out/$page.new.log" 2>&1 ||
			{ echo "FAIL: $page is not drawn (see $out/$page.new.log)"; failed=1; continue; }
		if [ -n "${BASELINE:-}" ]; then
			LD_LIBRARY_PATH=${BASELINE_LIB:-} VK_DRIVER_FILES=$icd timeout 200 "$BASELINE" --render-gpu --output="$out/$page.base.ppm" --width=400 --height=400 --settle-ms=2000 "$out/$page.html" >"$out/$page.base.log" 2>&1 ||
				{ echo "FAIL: $page is not drawn by the baseline (see $out/$page.base.log)"; failed=1; continue; }
			if cmp -s "$out/$page.base.ppm" "$out/$page.new.ppm"; then
				echo "ok: the $page page's pixels are the baseline's"
			else
				echo "FAIL: the $page page's pixels differ from the baseline's"
				failed=1
			fi
		else
			echo "ok: the $page page is drawn (no BASELINE to compare with)"
		fi
	done
	if [ "$failed" -ne 0 ]; then
		echo "$name: FAIL"
		exit 1
	fi
fi
echo "$name: PASS"
