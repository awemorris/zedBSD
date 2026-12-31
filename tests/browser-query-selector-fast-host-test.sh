#!/bin/sh
# Differential host test for querySelector/querySelectorAll/matches/closest
# fast paths (last-compound pre-filter, standalone #id/.class/tag, and
# per-window 64-entry selector parse cache) against the general matcher via
# :is(...) on randomized trees mixing HTML, SVG, MathML, <template>, shadow
# roots, quirks mode, XML documents, escapes, :scope, selector lists, cache
# eviction, and invalid selectors.
# Last line: browser-query-selector-fast-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-query-selector-fast-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-query-selector-fast-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-query-selector-fast.XXXXXX") || exit 1
fi
python=${PYTHON:-/usr/bin/python3}

"$python" -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1], sys.argv[2], sys.argv[3]

SHARED_JS = r"""
function makeRng(seed) {
  var s = seed >>> 0;
  return function() {
    s = (Math.imul(1664525, s) + 1013904223) >>> 0;
    return s / 4294967296;
  };
}

function pick(rng, arr) {
  return arr[Math.floor(rng() * arr.length)];
}

var HTML_TAGS = ['div', 'span', 'p', 'li', 'ul', 'section', 'article', 'button', 'label'];
var SVG_TAGS = ['svg', 'g', 'rect', 'circle', 'linearGradient', 'clipPath', 'feGaussianBlur'];
var MATH_TAGS = ['math', 'mrow', 'mi', 'mn', 'mfrac'];
var CLASSES = ['alpha', 'beta', 'Gamma', 'delta', 'item', 'active', 'a:b', 'foo.bar', '123num', 'x-y'];
var IDS = ['id0', 'id1', 'id2', 'IdUpper', 'id:colon', 'k9', 'main', 'leaf'];

function cssEscapeIdent(s) {
  var out = '';
  for (var i = 0; i < s.length; i++) {
    var c = s.charCodeAt(i);
    if (i === 0 && c >= 48 && c <= 57) {
      out += '\\3' + s[i] + ' ';
    } else if (s[i] === ':' || s[i] === '.') {
      out += '\\' + s[i];
    } else {
      out += s[i];
    }
  }
  return out;
}

function buildRandomTree(doc, rng, container, budget) {
  var nodes = [];
  var stack = [container];
  var counter = 0;
  while (counter < budget && stack.length > 0) {
    var parent = stack[Math.floor(rng() * stack.length)];
    var r = rng();
    var el;
    if (r < 0.62) {
      el = doc.createElement(pick(rng, HTML_TAGS));
    } else if (r < 0.80) {
      el = doc.createElementNS('http://www.w3.org/2000/svg', pick(rng, SVG_TAGS));
    } else if (r < 0.92) {
      el = doc.createElementNS('http://www.w3.org/1998/Math/MathML', pick(rng, MATH_TAGS));
    } else {
      el = doc.createElement('template');
    }
    el.setAttribute('data-n', String(counter));
    if (rng() < 0.45) {
      el.setAttribute('id', pick(rng, IDS));
    }
    if (rng() < 0.65) {
      var ncls = 1 + Math.floor(rng() * 3);
      var cls = [];
      for (var c = 0; c < ncls; c++) cls.push(pick(rng, CLASSES));
      el.setAttribute('class', cls.join(rng() < 0.2 ? '  \t ' : ' '));
    }
    if (rng() < 0.35) {
      el.setAttribute('data-k', pick(rng, ['v1', 'v2', 'V1']));
    }
    parent.appendChild(el);
    nodes.push(el);
    counter++;
    if (el.localName === 'template' && el.content) {
      var subCount = 1 + Math.floor(rng() * 4);
      for (var t = 0; t < subCount; t++) {
        var tel = doc.createElement(pick(rng, HTML_TAGS));
        tel.setAttribute('data-n', 't' + counter + '_' + t);
        tel.setAttribute('class', pick(rng, CLASSES));
        if (rng() < 0.5) tel.setAttribute('id', pick(rng, IDS));
        el.content.appendChild(tel);
      }
    } else if (stack.length < 18 && rng() < 0.55) {
      stack.push(el);
    }
  }
  return nodes;
}

function makeSimple(rng) {
  var kind = Math.floor(rng() * 5);
  if (kind === 0) return '#' + cssEscapeIdent(pick(rng, IDS));
  if (kind === 1) return '.' + cssEscapeIdent(pick(rng, CLASSES));
  if (kind === 2) {
    var tag = pick(rng, HTML_TAGS.concat(SVG_TAGS).concat(MATH_TAGS));
    if (rng() < 0.35) tag = tag.toUpperCase();
    else if (rng() < 0.35) tag = tag.toLowerCase();
    return tag;
  }
  if (kind === 3) return '[data-k="v1"]';
  return '*';
}

function makeCompound(rng) {
  var parts = [];
  if (rng() < 0.45) {
    var tag = pick(rng, HTML_TAGS.concat(SVG_TAGS).concat(MATH_TAGS));
    if (rng() < 0.3) tag = tag.toUpperCase();
    parts.push(tag);
  }
  var extras = 1 + Math.floor(rng() * 2);
  if (parts.length > 0 && rng() < 0.4) extras = 0;
  for (var i = 0; i < extras; i++) {
    var k = Math.floor(rng() * 4);
    if (k === 0) parts.push('#' + cssEscapeIdent(pick(rng, IDS)));
    else if (k === 1) parts.push('.' + cssEscapeIdent(pick(rng, CLASSES)));
    else if (k === 2) parts.push('[data-k="v1"]');
    else parts.push(':not(.' + cssEscapeIdent(pick(rng, CLASSES)) + ')');
  }
  if (parts.length === 0) parts.push(makeSimple(rng));
  return parts.join('');
}

function makeSelector(rng, allowScope) {
  var r = rng();
  if (r < 0.38) {
    /* Standalone #id, .class, or tag to exercise the standalone fast path. */
    var k = Math.floor(rng() * 3);
    if (k === 0) return '#' + cssEscapeIdent(pick(rng, IDS));
    if (k === 1) return '.' + cssEscapeIdent(pick(rng, CLASSES));
    var tag = pick(rng, HTML_TAGS.concat(SVG_TAGS).concat(MATH_TAGS));
    if (rng() < 0.35) tag = tag.toUpperCase();
    return tag;
  }
  if (r < 0.65) {
    return makeCompound(rng);
  }
  if (r < 0.85) {
    var comb = pick(rng, [' ', ' > ', ' + ', ' ~ ']);
    var left = (allowScope && rng() < 0.25) ? ':scope' : makeCompound(rng);
    return left + comb + makeCompound(rng);
  }
  return makeCompound(rng) + ', ' + makeCompound(rng);
}

function nodeKey(n) {
  if (!n) return 'null';
  return (n.localName || '') + ':' + (n.getAttribute ? (n.getAttribute('data-n') || '') : '');
}

function listKeys(nl) {
  var out = [];
  for (var i = 0; i < nl.length; i++) out.push(nodeKey(nl[i]));
  return out.join('|');
}

function runDiff(label, root, sampleNodes, rng, count, allowScope) {
  var errs = 0;
  for (var i = 0; i < count; i++) {
    var sel = makeSelector(rng, allowScope);
    var refSel = ':is(' + sel + ')';
    var a1 = listKeys(root.querySelectorAll(sel));
    var a2 = listKeys(root.querySelectorAll(refSel));
    if (a1 !== a2) {
      console.log('DIFF ' + label + ' qsa sel=' + sel + ' fast=' + a1 + ' gen=' + a2);
      errs++;
      if (errs > 5) return errs;
    }
    var q1 = nodeKey(root.querySelector(sel));
    var q2 = nodeKey(root.querySelector(refSel));
    if (q1 !== q2) {
      console.log('DIFF ' + label + ' qs sel=' + sel + ' fast=' + q1 + ' gen=' + q2);
      errs++;
      if (errs > 5) return errs;
    }
    /* Repeat immediately to exercise cache hits. */
    var a3 = listKeys(root.querySelectorAll(sel));
    if (a3 !== a1) {
      console.log('DIFF ' + label + ' cache-hit sel=' + sel + ' first=' + a1 + ' second=' + a3);
      errs++;
      if (errs > 5) return errs;
    }
    if (sampleNodes.length > 0 && i % 4 === 0) {
      var el = pick(rng, sampleNodes);
      if (el.matches) {
        var m1 = el.matches(sel);
        var m2 = el.matches(refSel);
        if (m1 !== m2) {
          console.log('DIFF ' + label + ' matches sel=' + sel + ' fast=' + m1 + ' gen=' + m2);
          errs++;
        }
        var c1 = nodeKey(el.closest(sel));
        var c2 = nodeKey(el.closest(refSel));
        if (c1 !== c2) {
          console.log('DIFF ' + label + ' closest sel=' + sel + ' fast=' + c1 + ' gen=' + c2);
          errs++;
        }
      }
    }
  }
  return errs;
}

function checkInvalidSelectors(root) {
  var bad = ['', '   ', '[', 'div >', '..foo', 'ns|div', ':not(', '#123'];
  var methods = ['querySelector', 'querySelectorAll'];
  var errs = 0;
  for (var pass = 0; pass < 2; pass++) {
    for (var i = 0; i < bad.length; i++) {
      for (var m = 0; m < methods.length; m++) {
        var threw = false;
        try {
          root[methods[m]](bad[i]);
        } catch (e) {
          threw = true;
          var want = "Failed to execute '" + methods[m] + "' on '" + (root.nodeType === 9 ? "Document" : root.nodeType === 11 ? "DocumentFragment" : "Element") + "': " + (bad[i] === "" ? "The provided selector is empty." : "'" + bad[i] + "' is not a valid selector.");
          if (e.name !== 'SyntaxError' || e.message !== want) {
            console.log('BADERR ' + methods[m] + ' ' + bad[i] + ' got=' + e.name + ':' + e.message);
            errs++;
          }
        }
        if (!threw) {
          console.log('NOTHROW ' + methods[m] + ' ' + bad[i]);
          errs++;
        }
      }
    }
  }
  return errs;
}

function checkCacheEviction(root) {
  var errs = 0;
  for (var i = 0; i < 90; i++) {
    var sel = '.alpha[data-n="' + i + '"]';
    var a1 = listKeys(root.querySelectorAll(sel));
    var a2 = listKeys(root.querySelectorAll(':is(' + sel + ')'));
    if (a1 !== a2) {
      console.log('EVICT ' + sel + ' fast=' + a1 + ' gen=' + a2);
      errs++;
    }
  }
  /* Re-query early entries that were evicted from the 64-entry cache. */
  for (var j = 0; j < 10; j++) {
    var sel2 = '.alpha[data-n="' + j + '"]';
    if (listKeys(root.querySelectorAll(sel2)) !== listKeys(root.querySelectorAll(':is(' + sel2 + ')'))) {
      console.log('REEVICT ' + sel2);
      errs++;
    }
  }
  return errs;
}
"""

def run_page(tag, doctype, extra_js):
    path = os.path.join(work, tag + ".html")
    html = (doctype + '<html lang="en"><head><meta charset="utf-8"></head><body>'
            '<div id="stage"></div><div id="host"></div>'
            '<script>\n' + SHARED_JS + '\n' + extra_js + '\n</script></body></html>')
    with open(path, "w", encoding="utf-8") as f:
        f.write(html)
    res = subprocess.run([browser, "--run", "--settle-ms=200", path],
                         capture_output=True, text=True, errors="replace", timeout=60)
    out = res.stdout + "\n" + res.stderr
    if res.returncode != 0:
        print("FAIL %s exit=%d\n%s" % (tag, res.returncode, out[-800:]))
        return False
    lines = [ln.strip() for ln in res.stdout.splitlines() if ln.strip()]
    if lines != ["OK " + tag]:
        print("FAIL %s output=%r\nstderr=%s" % (tag, lines[:10], res.stderr[-400:]))
        return False
    print("ok: %s" % tag)
    return True

MAIN_TEST = r"""
var rng = makeRng(20261227);
var stage = document.getElementById('stage');
var nodes = buildRandomTree(document, rng, stage, 120);
var totalErrs = 0;

totalErrs += runDiff('doc', document, nodes, rng, 180, false);
totalErrs += runDiff('elem', stage, nodes, rng, 120, true);

/* Shadow DOM: same selectors inside and outside shadow root. */
var host = document.getElementById('host');
var sr = host.attachShadow({mode: 'open'});
var sWrap = document.createElement('div');
sr.appendChild(sWrap);
var sNodes = buildRandomTree(document, rng, sWrap, 60);
totalErrs += runDiff('shadow', sr, sNodes, rng, 120, false);
totalErrs += runDiff('shadow-elem', sWrap, sNodes, rng, 80, true);

/* Template contents: inert document fragment queried directly. */
var tmpls = document.querySelectorAll('template');
for (var ti = 0; ti < tmpls.length && ti < 3; ti++) {
  if (tmpls[ti].content) {
    totalErrs += runDiff('tmpl' + ti, tmpls[ti].content, [], rng, 40, false);
  }
}

/* XML document: case-sensitive tag names. */
var xdoc = document.implementation.createDocument('http://www.w3.org/1999/xhtml', 'root', null);
var xNodes = buildRandomTree(xdoc, rng, xdoc.documentElement, 50);
totalErrs += runDiff('xml', xdoc, xNodes, rng, 100, false);

totalErrs += checkInvalidSelectors(document);
totalErrs += checkInvalidSelectors(sr);
totalErrs += checkCacheEviction(document);

if (totalErrs === 0) console.log('OK ' + TAG);
else console.log('ERR ' + TAG + ' count=' + totalErrs);
"""

ok = True
ok &= run_page("standards", "<!DOCTYPE html>", "var TAG='standards';\n" + MAIN_TEST)
ok &= run_page("quirks", "", "var TAG='quirks';\n" + MAIN_TEST)

print("%s: %s" % (name, "PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
PY
