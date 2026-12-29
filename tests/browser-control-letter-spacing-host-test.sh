#!/bin/sh
# Checks on the Linux host that form controls apply CSS letter-spacing when measuring, wrapping,
# painting, positioning the caret and selection highlight, and hit-testing clicks: <input> (text,
# password, button, placeholder), <textarea> (value, placeholder, wrapping, scrollWidth), <select>,
# and list box (including rows with their own font size or weight).  Also checks that UA rules keep
# controls from inheriting a parent's letter-spacing, that size and cols intrinsic widths stay
# unchanged, that combining marks share one spacing per grapheme cluster, that negative values and
# right-to-left runs work consistently, and that normal (0px) controls match no-spacing output.
# Last line: browser-control-letter-spacing-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-letter-spacing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-letter-spacing}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-letter-spacing-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

def near(a, b, eps=0.5):
    return abs(a - b) <= eps

def run(html, *args, width=600, height=400):
    path = os.path.join(work, "page.html")
    with open(path, "w", encoding="utf-8") as out:
        out.write(html)
    result = subprocess.run(
        [browser] + list(args) + ["--width=%d" % width, "--height=%d" % height, "page.html"],
        cwd=work, capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout, result.stderr

def render_ppm(html, name, width=320, height=80):
    html_path = os.path.join(work, name + ".html")
    ppm_path = os.path.join(work, name + ".ppm")
    with open(html_path, "w", encoding="utf-8") as out:
        out.write(html)
    result = subprocess.run(
        [browser, "--render", "--output=" + ppm_path, "--width=%d" % width, "--height=%d" % height, name + ".html"],
        cwd=work, capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0 or not os.path.exists(ppm_path):
        print("render failed for %s (%d): %s" % (name, result.returncode, result.stderr[-400:]))
        return b""
    with open(ppm_path, "rb") as data:
        return data.read().split(b"\n", 3)[3]

def inked(pixels, width):
    return {
        ((at // 3) % width, (at // 3) // width): pixels[at:at + 3]
        for at in range(0, len(pixels), 3)
        if pixels[at:at + 3] != b"\xff\xff\xff"
    }

def same_columns_shifted(a_pixels, b_pixels, width):
    a = inked(a_pixels, width)
    b = inked(b_pixels, width)
    if len(a) < 20 or len(b) < 20:
        return False
    return any(
        a == {(col, row + dy): color for (col, row), color in b.items()}
        for dy in range(-25, 26)
    )

def ink_span_x(pixels, width):
    cols = [col for col, _ in inked(pixels, width)]
    return (min(cols), max(cols)) if cols else (-1, -1)

# 1. Intrinsic widths (button, select, list box, <button>), UA non-inheritance, and unchanged size/cols.
html1 = """<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; }
.ls { letter-spacing: 10px; }
.neg { letter-spacing: -3px; }
.par { letter-spacing: 10px; }
input, textarea, select, button { font-family: monospace; font-size: 16px; }
</style>
<input id="b0" type="button" value="abcdef">
<input id="b1" class="ls" type="button" value="abcdef">
<input id="bn" class="neg" type="button" value="abcdef">
<input id="bx" style="letter-spacing:-20px" type="button" value="abcdef">
<button id="el0">abcdef</button>
<button id="el1" class="ls">abcdef</button>
<select id="s0"><option>abcdef</option></select>
<select id="s1" class="ls"><option>abcdef</option></select>
<select id="sn" class="neg"><option>abcdef</option></select>
<select id="l0" size="3"><option>abcdef</option></select>
<select id="l1" class="ls" size="3"><option>abcdef</option></select>
<select id="ln" class="neg" size="3"><option>abcdef</option></select>
<select id="lw0" size="3"><option style="font-size:20px;font-weight:bold">abcdef</option></select>
<select id="lw1" class="ls" size="3"><option style="font-size:20px;font-weight:bold">abcdef</option></select>
<div class="par"><input id="bi" type="button" value="abcdef"></div>
<input id="sz0" size="10" value="a">
<input id="sz1" class="ls" size="10" value="a">
<textarea id="tc0" cols="10" rows="2">a</textarea>
<textarea id="tc1" class="ls" cols="10" rows="2">a</textarea>
<textarea id="ta0" style="width:100px;height:40px;padding:0;border:0">abc def ghi</textarea>
<textarea id="ta1" class="ls" style="width:100px;height:40px;padding:0;border:0">abc def ghi</textarea>
<textarea id="tw0" wrap="off" style="width:100px;height:40px;padding:0;border:0">abcdefghij</textarea>
<textarea id="tw1" class="ls" wrap="off" style="width:100px;height:40px;padding:0;border:0">abcdefghij</textarea>
<script>
var ids = ["b0","b1","bn","bx","el0","el1","s0","s1","sn","l0","l1","ln","lw0","lw1","bi","sz0","sz1","tc0","tc1","ta0","ta1","tw0","tw1"];
ids.forEach(function(id) {
  var e = document.getElementById(id);
  var r = e.getBoundingClientRect();
  console.log("M " + id + " " + r.width.toFixed(2) + " " + e.scrollWidth + " " + e.scrollHeight);
});
</script>"""
out, err = run(html1, "--run", width=800, height=800)
metrics = {}
for m in re.finditer(r"^M (\S+) ([\d.-]+) (\d+) (\d+)$", out + "\n" + err, re.M):
    metrics[m.group(1)] = (float(m.group(2)), int(m.group(3)), int(m.group(4)))

check(len(metrics) == 23, "measured all 23 controls (%d)" % len(metrics))
if len(metrics) == 23:
    check(near(metrics["b1"][0] - metrics["b0"][0], 60.0), "input button widens by 6*10px (%.2f -> %.2f)" % (metrics["b0"][0], metrics["b1"][0]))
    check(near(metrics["b0"][0] - metrics["bn"][0], 18.0), "input button shrinks with -3px (%.2f -> %.2f)" % (metrics["b0"][0], metrics["bn"][0]))
    check(metrics["bx"][0] >= 0.0, "input button with -20px stays non-negative (%.2f)" % metrics["bx"][0])
    check(near(metrics["el1"][0] - metrics["el0"][0], 60.0), "<button> widens by 6*10px (%.2f -> %.2f)" % (metrics["el0"][0], metrics["el1"][0]))
    check(near(metrics["s1"][0] - metrics["s0"][0], 60.0), "select widens by 6*10px (%.2f -> %.2f)" % (metrics["s0"][0], metrics["s1"][0]))
    check(near(metrics["s0"][0] - metrics["sn"][0], 18.0), "select shrinks with -3px (%.2f -> %.2f)" % (metrics["s0"][0], metrics["sn"][0]))
    check(near(metrics["l1"][0] - metrics["l0"][0], 60.0), "list box widens by 6*10px (%.2f -> %.2f)" % (metrics["l0"][0], metrics["l1"][0]))
    check(near(metrics["l0"][0] - metrics["ln"][0], 18.0), "list box shrinks with -3px (%.2f -> %.2f)" % (metrics["l0"][0], metrics["ln"][0]))
    check(near(metrics["lw1"][0] - metrics["lw0"][0], 60.0), "list box row with distinct font size/weight widens by 6*10px (%.2f -> %.2f)" % (metrics["lw0"][0], metrics["lw1"][0]))
    check(near(metrics["bi"][0], metrics["b0"][0]), "UA resets letter-spacing so parent's does not inherit (%.2f vs %.2f)" % (metrics["bi"][0], metrics["b0"][0]))
    check(near(metrics["sz1"][0], metrics["sz0"][0]), "input size=10 intrinsic width unchanged (%.2f vs %.2f)" % (metrics["sz0"][0], metrics["sz1"][0]))
    check(near(metrics["tc1"][0], metrics["tc0"][0]), "textarea cols=10 intrinsic width unchanged (%.2f vs %.2f)" % (metrics["tc0"][0], metrics["tc1"][0]))
    check(metrics["ta1"][2] > metrics["ta0"][2], "textarea wraps into more lines with 10px letter-spacing (sh %d -> %d)" % (metrics["ta0"][2], metrics["ta1"][2]))
    check(metrics["tw1"][1] >= metrics["tw0"][1] + 90, "textarea wrap=off scrollWidth grows by ~100px for 10 chars (%d -> %d)" % (metrics["tw0"][1], metrics["tw1"][1]))

# 2. Textarea wrapping line count in --dump=paint ("abc def ghi" -> 3 lines with 10px letter-spacing).
ta_html = ('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}'
           'textarea{width:100px;height:120px;border:0;padding:0;font-family:monospace;font-size:16px;%s}</style>'
           '<textarea>abc def ghi</textarea>')
ta0_out, _ = run(ta_html % "", "--dump=paint")
ta1_out, _ = run(ta_html % "letter-spacing:10px", "--dump=paint")
ta0_lines = re.findall(r'^text .*"(.*)"$', ta0_out, re.M)
ta1_lines = re.findall(r'^text .*"(.*)"$', ta1_out, re.M)
check(len(ta0_lines) == 2 and len(ta1_lines) == 3,
      "textarea wraps 'abc def ghi' from 2 to 3 lines (%s -> %s)" % (ta0_lines, ta1_lines))

# 3. 100px input with 10 chars scrolls horizontally when caret is at the end with 10px letter-spacing.
inp_scroll_html = ('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}'
                   'input{width:100px;border:0;padding:0;font-family:monospace;font-size:16px;%s}</style>'
                   '<input value="abcdefghij"><script>'
                   'var e=document.querySelector("input");e.focus();e.setSelectionRange(10,10);</script>')
s0_out, _ = run(inp_scroll_html % "", "--dump=paint")
s1_out, _ = run(inp_scroll_html % "letter-spacing:10px", "--dump=paint")
sx0 = float(re.search(r'^text (-?[\d.]+) ', s0_out, re.M).group(1))
sx1 = float(re.search(r'^text (-?[\d.]+) ', s1_out, re.M).group(1))
check(near(sx0, 0.0) and sx1 < -85.0,
      "100px input scrolls left by ~96px with 10px letter-spacing (text x %.2f -> %.2f)" % (sx0, sx1))

# 4. Caret, selection highlight, and click hit-testing in <input> (positive and negative letter-spacing).
def control_page(tag, css, script=""):
    return ('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}'
            'input,textarea{display:block;border:0;padding:0;margin:0;font-family:monospace;font-size:20px;%s}</style>'
            '%s<script>var e=document.querySelector("input,textarea");%s</script>' % (css, tag, script))

def caret_pos(tag, css, place):
    out, _ = run(control_page(tag, css, "e.focus();e.setSelectionRange(%d,%d);" % (place, place)), "--dump=paint")
    rects = re.findall(r"^rect (-?[\d.]+) (-?[\d.]+) 1\.00 [\d.]+ ", out, re.M)
    return (float(rects[-1][0]), float(rects[-1][1])) if rects else (-1000.0, -1000.0)

def selection_rect(tag, css, start, end):
    out, _ = run(control_page(tag, css, "e.focus();e.setSelectionRange(%d,%d);" % (start, end)), "--dump=paint")
    rects = re.findall(r"^rect (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) [\d.]+ #59338fff", out, re.M)
    return [(float(x), float(x) + float(w), float(y)) for x, y, w in rects]

def click_pos(tag, css, x, y):
    out, err = run(control_page(tag, css, 'document.addEventListener("click",function(){console.log("P "+e.selectionStart)})'),
                   "--run", "--click=%d,%d" % (x, y))
    m = re.search(r"P (\d+)", out + "\n" + err)
    return int(m.group(1)) if m else None

field_tag = '<input style="width:460px" value="abcdef">'
base_carets = [caret_pos(field_tag, "", k)[0] for k in range(7)]
for label, ls in (("10px", 10.0), ("-3px", -3.0)):
    css = "letter-spacing:%s" % label
    spaced = [caret_pos(field_tag, css, k)[0] for k in range(7)]
    diffs = [spaced[k] - base_carets[k] for k in range(7)]
    ok_caret = all(near(diffs[k], k * ls) for k in range(7))
    check(ok_caret, "input caret x shifts by k*%s (%s)" % (label, [round(d, 2) for d in diffs]))

    sel = selection_rect(field_tag, css, 2, 5)
    check(len(sel) == 1 and near(sel[0][0], spaced[2]) and near(sel[0][1], spaced[5]),
          "input selection [2,5] matches caret boundaries for %s (%s vs %.2f..%.2f)" % (label, sel, spaced[2], spaced[5]))

    bad_clicks = []
    for k in range(1, 6):
        picked = click_pos(field_tag, css, int(round(spaced[k])), 10)
        if picked != k:
            bad_clicks.append((k, picked))
    check(not bad_clicks, "input clicks at boundary k pick k for %s (wrong: %s)" % (label, bad_clicks))

# 5. Click and caret on a wrapped <textarea> second line with letter-spacing: 10px.
area_tag = '<textarea style="width:120px;height:160px">abc def ghi</textarea>'
ta_c4 = caret_pos(area_tag, "letter-spacing:10px", 4)
ta_c5 = caret_pos(area_tag, "letter-spacing:10px", 5)
ta_c6 = caret_pos(area_tag, "letter-spacing:10px", 6)
check(ta_c4[1] > 10.0 and near(ta_c5[0] - ta_c4[0], ta_c6[0] - ta_c5[0]) and (ta_c5[0] - ta_c4[0]) > 20.0,
      "textarea wrapped 2nd line caret steps by glyph+10px (c4=%s c5=%s c6=%s)" % (ta_c4, ta_c5, ta_c6))
picked_ta = [click_pos(area_tag, "letter-spacing:10px", int(round(x)), int(round(ta_c4[1] + 10))) for x in (ta_c4[0], ta_c5[0], ta_c6[0])]
check(picked_ta == [4, 5, 6], "textarea wrapped 2nd line clicks pick 4, 5, 6 (%s)" % picked_ta)

# 6. Centering, right-alignment, placeholder (inherited & ::placeholder), password, combining marks, negative spacing.
def text_x(tag, css):
    out, _ = run(control_page(tag, css), "--dump=paint")
    m = re.search(r'^text (-?[\d.]+) ', out, re.M)
    return float(m.group(1)) if m else -1000.0

# Center & right-align include trailing spacing after last char: 4 chars * 10px = 40px wider -> center moves left 20px, right moves left 40px.
for align, shift in (("center", -20.0), ("right", -40.0)):
    x0 = text_x('<input style="width:300px;text-align:%s" value="abcd">' % align, "")
    x1 = text_x('<input style="width:300px;text-align:%s" value="abcd">' % align, "letter-spacing:10px")
    check(near(x1 - x0, shift), "input text-align:%s shifts by %.1fpx including trailing letter-spacing (%.2f -> %.2f)" % (align, shift, x0, x1))

# Placeholder: inherits from input and can be overridden by ::placeholder.
ph0 = text_x('<input style="width:300px;text-align:right" placeholder="abcd">', "")
ph1 = text_x('<input style="width:300px;text-align:right" placeholder="abcd">', "letter-spacing:10px")
ph2 = text_x('<input style="width:300px;text-align:right" placeholder="abcd">', "letter-spacing:10px}input::placeholder{letter-spacing:20px")
check(near(ph1 - ph0, -40.0), "input placeholder inherits input letter-spacing (%.2f -> %.2f)" % (ph0, ph1))
check(near(ph2 - ph0, -80.0), "input ::placeholder uses its own letter-spacing (%.2f -> %.2f)" % (ph0, ph2))

tph0_out, _ = run(control_page('<textarea style="width:120px;height:120px" placeholder="abc def ghi"></textarea>', ""), "--dump=paint")
tph1_out, _ = run(control_page('<textarea style="width:120px;height:120px" placeholder="abc def ghi"></textarea>',
                               "}textarea::placeholder{letter-spacing:10px"), "--dump=paint")
check(len(re.findall(r'^text ', tph1_out, re.M)) > len(re.findall(r'^text ', tph0_out, re.M)),
      "textarea ::placeholder letter-spacing wraps earlier (%d -> %d lines)"
      % (len(re.findall(r'^text ', tph0_out, re.M)), len(re.findall(r'^text ', tph1_out, re.M))))

# Password bullets.
pw0 = text_x('<input type="password" style="width:300px;text-align:right" value="abcd">', "")
pw1 = text_x('<input type="password" style="width:300px;text-align:right" value="abcd">', "letter-spacing:10px")
check(near(pw1 - pw0, -40.0), "password bullets apply letter-spacing (%.2f -> %.2f)" % (pw0, pw1))
pw_c0 = caret_pos('<input type="password" style="width:300px" value="abcd">', "", 3)[0]
pw_c1 = caret_pos('<input type="password" style="width:300px" value="abcd">', "letter-spacing:10px", 3)[0]
check(near(pw_c1 - pw_c0, 30.0), "password caret shifts by 3*10px (%.2f -> %.2f)" % (pw_c0, pw_c1))

# Combining mark: "e\u0301a" is 2 grapheme clusters, not 3.
comb_tag = '<input style="width:300px;text-align:right" value="e&#x0301;a">'
cm0 = text_x(comb_tag, "")
cm1 = text_x(comb_tag, "letter-spacing:10px")
check(near(cm1 - cm0, -20.0), "combining mark cluster adds 2*10px (not 3*10px) to right-aligned x (%.2f -> %.2f)" % (cm0, cm1))
cm_tag_l = '<input style="width:300px" value="e&#x0301;a">'
cmc0_2 = caret_pos(cm_tag_l, "", 2)[0]
cmc1_2 = caret_pos(cm_tag_l, "letter-spacing:10px", 2)[0]
cmc0_3 = caret_pos(cm_tag_l, "", 3)[0]
cmc1_3 = caret_pos(cm_tag_l, "letter-spacing:10px", 3)[0]
check(near(cmc1_2 - cmc0_2, 10.0) and near(cmc1_3 - cmc0_3, 20.0),
      "combining mark carets shift by 10px at cluster 1 end and 20px at end (%.2f, %.2f)"
      % (cmc1_2 - cmc0_2, cmc1_3 - cmc0_3))

# 7. Rendered pixels of <input> match <div> with the same letter-spacing (positive, negative, password, combining mark).
def compare_with_div(name, input_html, div_html, extra_css):
    style = ('body{margin:0;padding-top:10px;background:#fff}'
             'input,div{width:300px;height:50px;border:0;padding:0;margin:0;display:block;'
             'font-family:monospace;font-size:20px;line-height:normal;background:#fff;color:#000;%s}' % extra_css)
    p_in = render_ppm('<!DOCTYPE html><meta charset="utf-8"><style>%s</style>%s' % (style, input_html), name + "-in")
    p_dv = render_ppm('<!DOCTYPE html><meta charset="utf-8"><style>%s</style>%s' % (style, div_html), name + "-div")
    check(same_columns_shifted(p_in, p_dv, 320),
          "rendered pixels match <div> for %s (input %s, div %s)" % (name, ink_span_x(p_in, 320), ink_span_x(p_dv, 320)))

compare_with_div("pos-ltr", '<input value="abcd">', '<div>abcd</div>', "letter-spacing:10px")
compare_with_div("neg-ltr", '<input value="abcd">', '<div>abcd</div>', "letter-spacing:-3px")
compare_with_div("center", '<input value="abcd">', '<div>abcd</div>', "letter-spacing:10px;text-align:center")
compare_with_div("password", '<input type="password" value="abcd">', '<div>&#x2022;&#x2022;&#x2022;&#x2022;</div>', "letter-spacing:10px")
compare_with_div("combining", '<input value="e&#x0301;a">', '<div>e&#x0301;a</div>', "letter-spacing:10px")

# 8. Right-to-left (Hebrew) run with letter-spacing: caret, selection, click, and ink width.
rtl_tag = '<input dir="rtl" style="width:300px" value="&#x05d0;&#x05d1;&#x05d2;&#x05d3;">'
rtl_base = [caret_pos(rtl_tag, "", k)[0] for k in range(5)]
rtl_ls = [caret_pos(rtl_tag, "letter-spacing:10px", k)[0] for k in range(5)]
# Caret 0 stays at the right edge (~299); each subsequent boundary moves further left by k*10px.
rtl_shifts = [rtl_base[k] - rtl_ls[k] for k in range(5)]
check(near(rtl_shifts[0], 0.0, 1.5) and all(near(rtl_shifts[k], k * 10.0, 1.5) for k in range(1, 5)),
      "RTL input carets move left by k*10px (%s)" % [round(s, 2) for s in rtl_shifts])
rtl_sel = selection_rect(rtl_tag, "letter-spacing:10px", 1, 3)
check(len(rtl_sel) == 1 and near(rtl_sel[0][0], rtl_ls[3]) and near(rtl_sel[0][1], rtl_ls[1]),
      "RTL selection [1,3] matches caret boundaries (%s vs %.2f..%.2f)" % (rtl_sel, rtl_ls[3], rtl_ls[1]))
rtl_clicks = [click_pos(rtl_tag, "letter-spacing:10px", int(round(rtl_ls[k])), 10) for k in (1, 2, 3)]
check(rtl_clicks == [1, 2, 3], "RTL clicks at drawn boundaries pick 1, 2, 3 (%s)" % rtl_clicks)
# Rendered ink of RTL run widens by ~30px (from 1st to 4th glyph span).
rtl_style = ('body{margin:0;padding-top:10px;background:#fff}'
             'input{width:300px;height:50px;border:0;padding:0;margin:0;display:block;'
             'font-family:sans-serif;font-size:20px;background:#fff;color:#000;%s}')
rtl_p0 = render_ppm('<!DOCTYPE html><meta charset="utf-8"><style>%s</style>%s' % (rtl_style % "", rtl_tag), "rtl0")
rtl_p1 = render_ppm('<!DOCTYPE html><meta charset="utf-8"><style>%s</style>%s' % (rtl_style % "letter-spacing:10px", rtl_tag), "rtl1")
s0_span, s1_span = ink_span_x(rtl_p0, 320), ink_span_x(rtl_p1, 320)
check(near(s0_span[1], s1_span[1], 1.5) and near((s0_span[0] - s1_span[0]), 30.0, 2.0),
      "RTL ink stays flush right and widens left by 3*10px (normal %s, spaced %s)" % (s0_span, s1_span))

# 9. Dynamic letter-spacing update on a list box inheriting from its parent.
dyn_html = """<!DOCTYPE html><meta charset="utf-8"><style>
select { font-family: monospace; font-size: 16px; letter-spacing: inherit; }
</style><div id="p"><select id="s" size="3"><option>abcdef</option></select></div><script>
var p = document.getElementById("p"), s = document.getElementById("s");
var w0 = s.getBoundingClientRect().width;
p.style.letterSpacing = "10px";
var w1 = s.getBoundingClientRect().width;
console.log("D " + w0.toFixed(2) + " " + w1.toFixed(2));
</script>"""
dyn_out, dyn_err = run(dyn_html, "--run")
dm = re.search(r"D ([\d.]+) ([\d.]+)", dyn_out + "\n" + dyn_err)
check(dm is not None and near(float(dm.group(2)) - float(dm.group(1)), 60.0),
      "list box widens on dynamic inherited letter-spacing change (%s)" % (str(dm.groups()) if dm else "none"))

# 9b. Arabic lam-alef ligature with letter-spacing: caret between lam and alef stays at glyph midpoint,
# and trailing letter-spacing follows the cluster rather than entering the intra-glyph share.
lam_tag = '<input style="width:300px" value="&#x0628;&#x0644;&#x0627;&#x0628;">'
lam_base = [caret_pos(lam_tag, "", k)[0] for k in range(5)]
lam_ls = [caret_pos(lam_tag, "letter-spacing:10px", k)[0] for k in range(5)]
# In an LTR input containing one RTL run of 3 clusters (BEH, LAM-ALEF, BEH), caret 0 stands at the left edge (0)
# and caret 4 stands at the right edge (width, +30px).  Inside the RTL run: k=1 shifts +20px, k=2 (midpoint of
# LAM-ALEF) stays at the same distance from k=1 (so k=2 shifts +20px, NOT +15px), and k=3 shifts +10px.
lam_diffs = [lam_ls[k] - lam_base[k] for k in range(5)]
lam_half_same = near((lam_ls[1] - lam_ls[2]), (lam_base[1] - lam_base[2]), 0.5)
check(lam_half_same and near(lam_diffs[0], 0.0, 1.5) and near(lam_diffs[1], 20.0, 1.5)
      and near(lam_diffs[2], 20.0, 1.5) and near(lam_diffs[3], 10.0, 1.5) and near(lam_diffs[4], 30.0, 1.5),
      "Arabic lam-alef caret midpoint excludes letter-spacing (%s)" % [round(d, 2) for d in lam_diffs])

# 10. Controls without letter-spacing produce identical paint dump to explicit letter-spacing: normal / 0px.
normal_body = ('<input value="hello"><input placeholder="hint"><input type="password" value="pw">'
               '<input type="button" value="ok"><select><option>opt</option></select>'
               '<select size="3"><option>one</option><option>two</option></select>'
               '<textarea style="width:100px;height:60px">abc def ghi</textarea>')
dump_none, _ = run('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>' + normal_body, "--dump=paint")
dump_zero, _ = run('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}input,textarea,select{letter-spacing:0px}</style>' + normal_body, "--dump=paint")
check(dump_none == dump_zero and len(dump_none) > 100, "no letter-spacing and 0px produce byte-identical paint dumps")

# 11. Large negative letter-spacing whose total text advance is negative aligns as zero width.
def dump_text_x(html):
    out, _ = run(html, "--dump=paint")
    m = re.search(r'^text (-?[\d.]+) ', out, re.M)
    return float(m.group(1)) if m else -1000.0

neg_base = '<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}*{font:16px monospace;margin:0;padding:0;border:0;box-sizing:content-box}</style>'
neg_cases = [
    ("input button (width 0, center)", '<input type="button" value="abcdef" style="letter-spacing:-20px">', 0.0),
    ("input button (width 100, center)", '<input type="button" value="abcdef" style="width:100px;text-align:center;letter-spacing:-20px">', 50.0),
    ("input button (width 100, right)", '<input type="button" value="abcdef" style="width:100px;text-align:right;letter-spacing:-20px">', 100.0),
    ("<button> (width 0, center)", '<button style="letter-spacing:-20px">abcdef</button>', 0.0),
    ("<button> (width 100, center)", '<button style="width:100px;text-align:center;letter-spacing:-20px">abcdef</button>', 50.0),
    ("right-aligned input", '<input value="abcdef" style="width:100px;text-align:right;letter-spacing:-20px">', 100.0),
    ("center-aligned input", '<input value="abcdef" style="width:100px;text-align:center;letter-spacing:-20px">', 50.0),
    ("right-aligned textarea", '<textarea style="width:100px;height:40px;text-align:right;letter-spacing:-20px">abcdef</textarea>', 100.0),
    ("right-aligned placeholder", '<input placeholder="abcdef" style="width:100px;text-align:right;letter-spacing:-20px">', 100.0),
    ("right-aligned div/span", '<div style="width:100px;text-align:right;letter-spacing:-20px"><span>abcdef</span></div>', 100.0),
    ("center-aligned div with text-indent", '<div style="width:100px;text-align:center;text-indent:20px;letter-spacing:-20px">abcdef</div>', 60.0),
    ("left-aligned div with text-indent", '<div style="width:100px;text-align:left;text-indent:20px;letter-spacing:-20px">abcdef</div>', 20.0),
]
for label, body_html, want_x in neg_cases:
    got_x = dump_text_x(neg_base + body_html)
    check(near(got_x, want_x), "large negative letter-spacing %s paint x=%.2f (want %.2f)" % (label, got_x, want_x))

span_out, span_err = run(
    neg_base + '<div style="width:100px;text-align:right;letter-spacing:-20px"><span id="ks">abcdef</span></div>'
    '<script>var r=document.getElementById("ks").getBoundingClientRect();console.log("KS "+r.x.toFixed(1));</script>',
    "--run")
sm = re.search(r"KS (-?[\d.]+)", span_out + "\n" + span_err)
check(sm is not None and near(float(sm.group(1)), 100.0),
      "right-aligned div span getBoundingClientRect().x is 100.0 (%s)" % (sm.group(1) if sm else "none"))

# Ordinary positive/small-negative values keep their exact alignment in a block container.
ord_x0 = dump_text_x(neg_base + '<div style="width:200px;text-align:right">abcd</div>')
ord_x1 = dump_text_x(neg_base + '<div style="width:200px;text-align:right;letter-spacing:-3px">abcd</div>')
check(near(ord_x1 - ord_x0, 12.0), "ordinary -3px letter-spacing right-aligned div shifts right by 4*3px (%.2f -> %.2f)" % (ord_x0, ord_x1))

if failures == 0:
    print("browser-control-letter-spacing-host-test: PASS")
else:
    print("browser-control-letter-spacing-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
