#!/bin/sh
# Checks that the elements a custom element definition concerns are found in
# deeply nested shadow trees without a stack that grows with their depth, and
# that they come in shadow-including tree order: a host's shadow tree, a closed
# one too, before the host's children.
# Last line: browser-custom-element-deep-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-element-deep-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-custom-element-deep-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1

# The order, in a small tree, and then an element at the bottom of 6,000 nested shadow trees that are in no document.
cat > "$work/page.html" <<'HTML'
<!doctype html><script>
const order = [];
customElements.define('x-deep', class extends HTMLElement { constructor() { super(); } });
const made = document.implementation.createHTMLDocument('').createElement('div');
made.innerHTML = '<x-one id=a></x-one><p id=host><x-one id=c></x-one></p><x-one id=d></x-one>';
document.adoptNode(made);
const shadow = made.querySelector('#host').attachShadow({ mode: 'closed' });
shadow.innerHTML = '<p id=inner><x-one id=b2></x-one></p>';
shadow.firstChild.attachShadow({ mode: 'open' }).innerHTML = '<x-one id=b1></x-one>';
customElements.define('x-one', class extends HTMLElement { constructor() { super(); order.push(this.id); } });
customElements.upgrade(made);
console.log('ORDER ' + order.join());
let outer = document.createElement('x-two');
for (let depth = 0; depth < 6000; depth++) {
	const host = document.createElement('div');
	host.attachShadow({ mode: 'open' }).appendChild(outer);
	outer = host;
}
let upgraded = 0;
customElements.define('x-two', class extends HTMLElement { constructor() { super(); upgraded++; } });
customElements.upgrade(outer);
console.log('DEEP ' + upgraded);
</script>
HTML

# The page is run on the browser's first thread, with a stack a walk that calls itself for each shadow tree runs out of.
(ulimit -s 384 && exec timeout 120 "$browser" --run --settle-ms=100 "$work/page.html") > "$work/out.txt" 2>&1
status=$?
[ "$status" -eq 0 ] || { tail -n 3 "$work/out.txt"; echo "$name: FAIL (exit $status)"; exit 1; }
order=$(sed -n 's/^ORDER //p' "$work/out.txt")
deep=$(sed -n 's/^DEEP //p' "$work/out.txt")
[ "$order" = "a,b1,b2,c,d" ] || { cat "$work/out.txt"; echo "$name: FAIL (order: $order)"; exit 1; }
[ "$deep" = "1" ] || { cat "$work/out.txt"; echo "$name: FAIL (deep: $deep)"; exit 1; }
echo "$name: PASS"
