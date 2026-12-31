#!/bin/sh
# Checks which popovers and dialogs stay when another is shown, hidden or
# asked to close: hints, a popover shown while another is being hidden, a
# dialog that is a popover, a dialog shown by its open attribute, and the
# nesting through slots.
# Last line: browser-popover-nesting-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-popover-nesting-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-popover-nesting}
name=browser-popover-nesting-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<body><button id="b">button</button>
<div id="a1" popover>a1<div id="a2" popover>a2</div><div id="h1" popover="hint">h1<div id="h2" popover="hint">h2</div><div id="a3" popover>a3</div></div></div>
<div id="x" popover>x</div>
<dialog id="d" popover><button id="d1">in</button></dialog>
<div id="host"><div id="inner" popover>inner</div></div>
<dialog id="shown" open closedby="any">shown</dialog>
<script>
const isOpen = (e) => e.matches(":popover-open");
const state = () => [a1, a2, h1, h2, a3].map((e) => +isOpen(e)).join("");
const check = (name, got, want) => { if (got !== want) console.log("WRONG", name, got, want); };
const thrown = (run) => { try { run(); } catch (e) { return e.name; } return "nothing"; };

// Hints: one is shown over the auto popovers, and hidden with the one it is in.
a1.showPopover(); a2.showPopover(); h1.showPopover(); check("hint over autos", state(), "11100");
h2.showPopover(); check("hint in a hint", state(), "11110");
h1.hidePopover(); check("outer hint hidden", state(), "11000");
h1.showPopover(); a1.hidePopover(); check("hint hidden with its popover", state(), "00000");
a1.showPopover(); h1.showPopover(); a3.showPopover(); check("auto in a hint", state(), "10101");
h1.hidePopover(); check("auto in a hint hidden with it", state(), "10000");
a1.hidePopover();

// A popover cannot be shown while another is being hidden, and one that changes on the way is refused.
let seen;
a1.showPopover();
a1.addEventListener("beforetoggle", () => { seen = thrown(() => x.showPopover()); }, { once: true });
a1.hidePopover(); check("shown while hiding", seen, "InvalidStateError"); check("not shown", isOpen(x), false);
a1.showPopover();
a1.addEventListener("beforetoggle", () => { x.popover = "manual"; }, { once: true });
check("changed kind", thrown(() => x.showPopover()), "InvalidStateError"); check("changed is not shown", isOpen(x), false);
x.popover = undefined; check("undefined", x.hasAttribute("popover"), false);
x.popover = "auto"; const out = x; out.remove(); check("toggled out", thrown(() => out.togglePopover(false)), "InvalidStateError"); document.body.append(out);

// A dialog that is a popover is drawn, and takes the focus as a dialog does.
b.focus(); d.showPopover(); check("dialog drawn", d.offsetWidth > 0, true); check("dialog focus", document.activeElement.id, "d1"); d.hidePopover();
d.showModal(); check("modal dialog", thrown(() => d.showPopover()), "InvalidStateError"); d.close();

// What is slotted in a popover is in it.
host.attachShadow({ mode: "open" }).innerHTML = "<div id=outer popover><slot></slot></div>";
const outer = host.shadowRoot.getElementById("outer");
outer.showPopover(); inner.showPopover(); check("slotted", isOpen(outer) && isOpen(inner), true); outer.hidePopover(); check("slotted hidden", isOpen(inner), false);
addEventListener("keydown", (event) => { if (event.key === "q") console.log("AT", shown.open); });
console.log("READY");
</script>
HTML

# The script's cases, then a dialog its attribute shows: closed by Escape and by a press outside it.
failed=0
for steps in "key:q|AT true" "key:Escape;key:q|AT false" "click:20,500;key:q|AT false"; do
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
