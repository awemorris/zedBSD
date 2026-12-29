#!/bin/sh
# Builds libbrowser for the Linux host (apps/browser/linux/Makefile), writes
# pages whose ::highlight() ranges change after the page was drawn, and runs
# tests/browser-highlight-live-host-test.c against them, from the top of the
# tree.  Last line: PASS or FAIL.
#   sh tests/browser-highlight-live-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/browser-highlight-live}
mkdir -p "$out"
lib=build/browser-linux/lib
make -f apps/browser/linux/Makefile -j2 CC="${CC:-cc}" browser >"$out/make.log" 2>&1 ||
	{ echo "FAIL (libbrowser build, see $out/make.log)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-highlight-live-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$PWD/$lib" -Wl,-rpath-link,"$lib" -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }

# The pages and the colour of the pixel at (40,40) after the change.  The text
# starts three characters to the left, so that the pixel is in its fifth one.
/usr/bin/python3 -I - "$out" <<'PY' || { echo "FAIL (pages)"; exit 1; }
import html
import sys

out = sys.argv[1]
cases = []

STYLE = ('<!DOCTYPE html><meta charset=utf-8><style>html,body{margin:0;padding:0;background:#fff;color:#000}'
         'p{margin:0 0 0 -3ch;font:40px/60px monospace}'
         '::highlight(a){background-color:#ff0}::highlight(b){background-color:#00f}</style>')
SCRIPT = ('function t(id){return document.getElementById(id).firstChild}'
          'function R(a,i,b,j){var r=new Range();r.setStart(a,i);r.setEnd(b,j);return r}'
          'function H(n){var h=new Highlight();for(var k=1;k<arguments.length;k++)h.add(arguments[k]);'
          'CSS.highlights.set(n,h);return h}')
BODY = '<p id=t>..........</p>'


def document(script):
    return STYLE + BODY + '<script>' + SCRIPT + script + '</script>'


def page(name, text, colour):
    with open('%s/%s.html' % (out, name), 'w', encoding='utf-8') as file:
        file.write(text)
    cases.append('color %s %s' % (name, colour))


# A range's end moves, and nothing else changes.
moved = "var r=R(t('t'),1,t('t'),2);H('a',r);setTimeout(function(){r.setEnd(t('t'),6)},800)"
page('end-moved', document(moved), 'ffff00')
page('end-moved-iframe', STYLE + '<iframe style="display:block;border:0;width:100px;height:100px" srcdoc="%s">'
     '</iframe>' % html.escape(document(moved), quote=True), 'ffff00')

# The other changes of a highlight that was drawn.
two = "var r=R(t('t'),3,t('t'),6),a=H('a',r),b=H('b',R(t('t'),3,t('t'),6));"
page('priority', document(two + "setTimeout(function(){a.priority=1},800)"), 'ffff00')
one = "var r=R(t('t'),3,t('t'),6),a=H('a',r);"
page('deleted', document(one + "setTimeout(function(){a.delete(r)},800)"), 'ffffff')
page('cleared', document(one + "setTimeout(function(){CSS.highlights.clear()},800)"), 'ffffff')

with open(out + '/cases.txt', 'w') as file:
    file.write('\n'.join(cases) + '\n')
PY

timeout 300 "$out/test" "$out"
