#!/bin/sh
# Checks where the focus goes when a popover is hidden: back to what had it
# when the first auto popover was shown, and only when it was in the popover.
# Last line: browser-popover-focus-return-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-popover-focus-return-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-popover-focus-return}
name=browser-popover-focus-return-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; } button { display: block; width: 200px; height: 20px; margin: 0; } [popover] { inset: auto; top: 100px; left: 300px; }</style>
<body><button id="a" popovertarget="p">open</button><button id="b">other</button>
<div id="p" popover><button id="p1" autofocus>in</button><button id="p2" onclick="p.hidePopover()">close</button><div id="n" popover><button id="n1" autofocus>nested</button></div></div>
<div id="m" popover="manual"><button id="m1" autofocus>manual</button></div>
<div id="h" popover="hint"><button id="h1" autofocus>hint</button></div>
<div id="q" popover>no autofocus</div>
<div id="s" popover></div>
<script>
const at = () => document.activeElement.id;
const check = (name, got, want) => { if (got !== want) console.log("WRONG", name, got, want); };
s.attachShadow({ mode: "open" }).innerHTML = "<button>in the shadow</button>";
b.focus(); p.showPopover(); check("shown", at(), "p1"); p.hidePopover(); check("hidden", at(), "b");
b.focus(); p.showPopover(); a.focus(); p.hidePopover(); check("focus outside", at(), "a");
b.focus(); p.showPopover(); p2.click(); check("closed inside", at(), "b");
b.focus(); p.showPopover(); n.showPopover(); check("nested shown", at(), "n1"); n.hidePopover(); check("nested hidden", at() === "b" || at() === "a", false);
b.focus(); p.showPopover(); n.showPopover(); p.hidePopover(); check("both hidden", at(), "b");
b.focus(); p.showPopover(); n.showPopover(); p1.focus(); p.hidePopover(); check("outer hidden", at(), "b");
b.focus(); m.showPopover(); check("manual shown", at(), "m1"); m.hidePopover(); check("manual hidden", at() === "b" || at() === "a", false);
b.focus(); h.showPopover(); h.hidePopover(); check("hint hidden", at(), "b");
b.focus(); q.showPopover(); check("no autofocus", at(), "b"); q.hidePopover(); check("no autofocus hidden", at(), "b");
b.focus(); s.showPopover(); s.shadowRoot.firstChild.focus(); s.hidePopover(); check("shadow hidden", at(), "b");
b.focus(); p.showPopover(); b.disabled = true; p.hidePopover(); check("disabled", at() === "b" || at() === "a", false); b.disabled = false;
b.focus(); p.showPopover(); q.showPopover(); check("another shown", at() === "b" || at() === "a", false); q.hidePopover();
document.activeElement.blur(); p.showPopover(); p.hidePopover(); check("nothing before", at() === "b" || at() === "a", false);
const log = [];
setTimeout(() => { b.focus(); p.showPopover(); }, 50);
setTimeout(() => { b.onfocus = () => log.push("focus " + p.matches(":popover-open")); p.ontoggle = () => log.push("toggle"); p.hidePopover(); }, 100);
setTimeout(() => { check("order", log.join(), "focus false,toggle"); document.activeElement.blur(); console.log("READY"); }, 150);
addEventListener("keydown", (event) => {
  if (event.key === "q")
    console.log("AT", at(), p.matches(":popover-open"));
});
</script>
HTML

# The script's cases, then Escape, a press on another button and one on nothing.
failed=0
for steps in "click:50,10;key:Escape;key:q|AT a false" "click:50,10;click:50,30;key:q|AT b false" "click:50,10;click:600,400;key:q|AT  false"; do
	timeout 60 "$browser" --run --width=800 --height=600 --settle-ms=300 "--steps=${steps%|*}" "$work/page.html" > "$work/out.txt" 2>&1
	grep -q "READY" "$work/out.txt" || failed=1
	grep "WRONG" "$work/out.txt" && failed=1
	grep -q "${steps#*|}\$" "$work/out.txt" || { echo "${steps%|*}: $(grep AT "$work/out.txt")"; failed=1; }
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
