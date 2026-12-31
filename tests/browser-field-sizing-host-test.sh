#!/bin/sh
# Checks field-sizing: content: text fields, text areas and selects as large as
# what they show, following what is typed and set, and the property itself.
# Last line: browser-field-sizing-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-field-sizing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-field-sizing}
name=browser-field-sizing-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; font: 16px/20px sans-serif; }
input, textarea, select { font: inherit; margin: 0; padding: 0; border: 0; outline: 0; }
.c { field-sizing: content; }
#ruler { position: absolute; white-space: pre; }
</style>
<body><div id="place"></div><span id="ruler"></span>
<script>
const near = (left, right) => Math.abs(left - right) <= 1.1;
const wide = (text, style = "") => { ruler.style.cssText = style; ruler.textContent = text; return ruler.getBoundingClientRect().width; };
const make = (html) => { place.innerHTML = html; const box = place.querySelector("input, textarea, select").getBoundingClientRect(); return [box.width, box.height]; };
const check = (what, width, height) => {
  const [w, h] = make(what);
  if (width !== null && !near(w, width)) console.log("WRONG width", what, w, width);
  if (height !== undefined && !near(h, height)) console.log("WRONG height", what, h, height);
};

// The property.
const say = (what, got, want) => { if (got !== want) console.log("WRONG", what, got, want); };
make("<div style='field-sizing:content'><input value=a></div>");
say("supports", [CSS.supports("field-sizing", "content"), CSS.supports("field-sizing", "fixed"), CSS.supports("field-sizing", "auto")].join(), "true,true,false");
say("inherits", getComputedStyle(place.querySelector("input")).fieldSizing, "fixed");
say("computed", getComputedStyle(place.firstChild).fieldSizing, "content");

// Fields of one line: as wide as their text, or the placeholder of an empty one, whatever size, min and max say.
const word = wide("abcdef");
check("<input class=c value=abcdef>", word, 20);
check("<input class=c value=abcdef size=2>", word);
check("<input class=c value=a size=30>", wide("a"));
check("<input class=c value='a   '>", wide("a   "));
check("<input class=c>", 1, 20);
check("<input class=c placeholder=abcdef>", word);
check("<input class=c placeholder=abcdef value=a>", wide("a"));
check("<input class=c type=email value=abcdef>", word);
check("<input class=c type=password value=abc>", wide("\u2022\u2022\u2022"));
check("<input class=c type=number value=12>", wide("12") + 15);
check("<input class=c type=number min=0 max=100000 value=1>", wide("1") + 15);
check("<input class=c type=search value=abc>", wide("abc") + 15);
check("<input class=c value=abc style='text-transform:uppercase'>", wide("ABC"));
check("<input class=c value=abc style='letter-spacing:4px'>", wide("abc", "letter-spacing:4px"));
check("<input class=c value=abc style='text-indent:10px'>", wide("abc") + 10);
check("<input class=c value=abc style='padding:3px;border:2px solid;box-sizing:border-box'>", wide("abc") + 10, 30);
check("<input class=c value=abcdef style='min-width:200px'>", 200);
check("<input class=c value=abcdef style='max-width:20px'>", 20);
check("<input class=c value=abcdef style='writing-mode:vertical-rl'>", 20, word);

// Those that hold no typed text keep their sizes.
for (const type of ["date", "checkbox", "range", "color", "button value=ab"]) {
  const plain = make(`<input type=${type}>`);
  check(`<input class=c type=${type}>`, plain[0], plain[1]);
}

// Text areas: the widest line by the number of lines, whatever rows and cols say.
check("<textarea class=c></textarea>", 1, 20);
check("<textarea class=c rows=5 cols=50>a</textarea>", wide("a"), 20);
check("<textarea class=c>a\nabcdef</textarea>", word, 40);
check("<textarea class=c>a\n</textarea>", wide("a"), 40);
check("<textarea class=c placeholder='ab\nabcdef\nc'></textarea>", word, 60);
check("<textarea class=c placeholder='ab\nabcdef\nc'>a</textarea>", wide("a"), 20);

// Lines that wrap in a narrow place make it taller; a word is not cut to fit there.
const pair = Math.ceil(wide("abcdef abcdef")) + 1, long = "abcdefabcdefabcdefabcdef";
check(`<div style="width:${pair}px"><textarea class=c>abcdef abcdef abcdef</textarea></div>`, pair, 40);
check(`<div style="width:${pair}px"><textarea class=c>${long}</textarea></div>`, wide(long), 20);
check(`<textarea class=c style="width:${pair}px">abcdef abcdef abcdef abcdef abcdef</textarea>`, pair, 60);
check(`<textarea class=c style="width:${pair}px;max-height:50px">abcdef abcdef abcdef abcdef abcdef</textarea>`, pair, 50);
check(`<textarea class=c style="width:${pair}px;min-height:90px">a</textarea>`, pair, 90);
check(`<textarea class=c style="width:${pair}px;height:30px">a\nb\nc\nd</textarea>`, pair, 30);
check(`<textarea class=c wrap=off style="width:${pair}px">abcdef abcdef abcdef abcdef</textarea>`, pair, 20);
check("<textarea class=c style='height:30px'>a\nb\nc</textarea>", wide("c"), 30);
check("<textarea class=c style='writing-mode:vertical-rl'>a\nabcdef</textarea>", 40, word);

// In a flex and a grid container; as blocks that fill their container.
check("<div style='display:flex;width:200px'><textarea class=c style='flex:1'>a\nb</textarea></div>", 200, 40);
check(`<div style="display:flex;width:${pair}px"><textarea class=c style="flex:1">abcdef abcdef abcdef</textarea></div>`, pair, 40);
check(`<div style="display:flex;flex-direction:column;width:${pair}px"><textarea class=c>abcdef abcdef abcdef</textarea></div>`, pair, 40);
check(`<div style="display:grid;width:${pair}px"><textarea class=c>abcdef abcdef abcdef</textarea></div>`, pair, 40);
check(`<textarea class=c style="display:block;width:100%;max-width:${pair}px">abcdef abcdef abcdef</textarea>`, pair, 40);

// A select is as wide as the option it shows, a list box as tall as all its rows.
const options = "<option>a<option>abcdef";
const most = make(`<select>${options}</select>`)[0];
check(`<select class=c>${options}</select>`, most - word + wide("a"));
check(`<select class=c>${options.replace("<option>abc", "<option selected>abc")}</select>`, most);
const rows = make(`<select size=2>${options}</select>`);
check(`<select class=c size=4>${options}</select>`, null, rows[1]);
check(`<select class=c size=2>${options}<option>b<option>c</select>`, null, rows[1] * 2);

// The size follows the value a script sets, and what is typed.
place.innerHTML = `<input class=c value=a><textarea class=c>a</textarea><select class=c>${options}</select>`;
const [field, area, choice] = place.children;
field.getBoundingClientRect();
field.value = "abcdef";
area.value = "a\nb\nc";
choice.selectedIndex = 1;
if (!near(field.getBoundingClientRect().width, word)) console.log("WRONG set field", field.getBoundingClientRect().width);
if (area.offsetHeight !== 60) console.log("WRONG set area", area.offsetHeight);
if (!near(choice.getBoundingClientRect().width, most)) console.log("WRONG set select", choice.getBoundingClientRect().width);
area.focus();
area.select();
document.execCommand("insertText", false, "abcdef\nabcdef");
if (area.offsetHeight !== 40 || !near(area.getBoundingClientRect().width, word)) console.log("WRONG typed", area.offsetWidth, area.offsetHeight);
console.log("DONE");
</script>
HTML

failed=0
for mode in "" "--threads"; do
	timeout 60 "$browser" --run $mode --width=800 --height=600 --settle-ms=500 "$work/page.html" > "$work/out.txt" 2>&1
	grep -q "DONE" "$work/out.txt" || { echo "no answer $mode"; failed=1; }
	grep "WRONG" "$work/out.txt" && failed=1
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
