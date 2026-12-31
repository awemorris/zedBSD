#!/bin/sh
# Verifies that Content-Security-Policy style-src and style-src-elem govern
# HTML and SVG <style> elements across parsing, dynamic DOM insertion and text
# updates, frames, innerHTML, templates, cloning, shadow trees, XHTML,
# report-only policies, meta policies, and documents without policies.
# Last line: browser-csp-style-element-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-csp-style-element-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-csp-style-element-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-csp-style-element.XXXXXX") || exit 1
fi

cat > "$work/driver.py" <<'PY'
import base64
import hashlib
import http.server
import json
import os
import subprocess
import sys
import threading
import time
import urllib.parse

browser, work = sys.argv[1], sys.argv[2]

def sha256_b64(text):
    return base64.b64encode(hashlib.sha256(text.encode('utf-8')).digest()).decode('ascii')

HASH_CSS_PARSE = '#hp{color:rgb(10,20,30)}'
HASH_CSS_DYN = '#hd{color:rgb(11,21,31)}'
HASH_CSS_DATA = '#hdata{color:rgb(12,22,32)}'
HASH_CSS_SVG = '#hsvg{color:rgb(13,23,33)}'

POLICY_CORE = (
    "style-src 'nonce-n' "
    "'sha256-" + sha256_b64(HASH_CSS_PARSE) + "' "
    "'sha256-" + sha256_b64(HASH_CSS_DYN) + "' "
    "'sha256-" + sha256_b64(HASH_CSS_DATA) + "' "
    "'sha256-" + sha256_b64(HASH_CSS_SVG) + "'"
)

hits = {'refused_import': 0, 'unclosed_bg': 0, 'allowed_bg': 0}

COMMON_JS = r'''
var LOGS = [];
var SPVS = [];
function L(k, v) { console.log('CHK ' + k + '=' + v); }
function C(id, prop) { return getComputedStyle(document.getElementById(id))[prop || 'color']; }
addEventListener('securitypolicyviolation', function(e) {
  var id = (e.target && e.target.id) ? e.target.id : (e.target && e.target.nodeName ? e.target.nodeName : 'win');
  SPVS.push(e.effectiveDirective + '|' + e.blockedURI + '|' + id + '|' + e.disposition);
  LOGS.push('SPV:' + id);
});
'''

PAGES = {}

# 1. Core table: nonce, hash, missing (parse, script, SVG, @import), nonce-only mutation,
#    textContent retry, bad nonce + child append, insertRule, adoptedStyleSheets, el.style.color,
#    CharacterData update, removeChild, document.styleSheets, event order (SPV before error).
PAGES['/core'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', POLICY_CORE)],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''
var EV = {};
function watch(el, name) {
  el.addEventListener('load', function() { EV[name] = (EV[name] || '') + 'L'; LOGS.push('EV:' + name + ':load'); });
  el.addEventListener('error', function() { EV[name] = (EV[name] || '') + 'E'; LOGS.push('EV:' + name + ':error'); });
}
</script>
<style id=s_nonce nonce=n>#sn{color:rgb(1,2,3)}</style>
<style id=s_hash>''' + HASH_CSS_PARSE + r'''</style>
<style id=s_bad>@import "/refused-import.css"; #sb{color:rgb(1,2,3)}</style>
<svg><style id=s_svg_bad>#ssb{color:rgb(1,2,3)}</style><style id=s_svg_ok nonce=n>#sso{color:rgb(2,3,4)}</style><style id=s_svg_hash>''' + HASH_CSS_SVG + r'''</style></svg>
<p id=sn>sn</p><p id=hp>hp</p><p id=sb>sb</p><p id=ssb>ssb</p><p id=sso>sso</p><p id=hsvg>hsvg</p>
<p id=hd>hd</p><p id=hdata>hdata</p><p id=sd>sd</p><p id=ins>ins</p><p id=adp>adp</p><p id=inl>inl</p><p id=rm>rm</p>
<script nonce=n>
window.addEventListener('load', function() {
  // Check parsed elements immediately on load.
  L('parse_nonce_color', C('sn'));
  L('parse_nonce_sheet', !!document.getElementById('s_nonce').sheet);
  L('parse_hash_color', C('hp'));
  L('parse_hash_sheet', !!document.getElementById('s_hash').sheet);
  L('parse_bad_color', C('sb'));
  L('parse_bad_sheet', !!document.getElementById('s_bad').sheet);
  L('parse_svg_bad_color', C('ssb'));
  L('parse_svg_bad_sheet', !!document.getElementById('s_svg_bad').sheet);
  L('parse_svg_ok_color', C('sso'));
  L('parse_svg_ok_sheet', !!document.getElementById('s_svg_ok').sheet);
  L('parse_svg_hash_color', C('hsvg'));
  L('parse_svg_hash_sheet', !!document.getElementById('s_svg_hash').sheet);

  // document.styleSheets must only include the 4 admitted elements (s_nonce, s_hash, s_svg_ok, s_svg_hash).
  var sheetIds = [];
  for (var i = 0; i < document.styleSheets.length; i++) {
    sheetIds.push(document.styleSheets[i].ownerNode ? document.styleSheets[i].ownerNode.id : 'none');
  }
  L('parse_doc_sheets', sheetIds.join(','));
  L('parse_spv_count', SPVS.length);
  L('parse_spvs', SPVS.slice().sort().join(';'));

  // Dynamic <style> without nonce/hash -> refused.
  var dynBad = document.createElement('style');
  dynBad.id = 'dyn_bad';
  watch(dynBad, 'dyn_bad');
  dynBad.textContent = '#sd{color:rgb(4,5,6)}';
  var spvBeforeDynBad = SPVS.length;
  LOGS = [];
  document.head.appendChild(dynBad);
  L('dyn_bad_sheet', !!dynBad.sheet);
  L('dyn_bad_color', C('sd'));

  // Adding nonce alone to a refused element does not change it.
  dynBad.nonce = 'n';
  L('nonce_only_sheet', !!dynBad.sheet);
  L('nonce_only_color', C('sd'));

  // Dynamic <style> with matching hash -> admitted.
  var dynHash = document.createElement('style');
  dynHash.id = 'dyn_hash';
  watch(dynHash, 'dyn_hash');
  dynHash.textContent = ''' + json.dumps(HASH_CSS_DYN) + r''';
  document.head.appendChild(dynHash);
  L('dyn_hash_sheet', !!dynHash.sheet);
  L('dyn_hash_color', C('hd'));

  // Dynamic SVG <style> without nonce/hash -> refused.
  var svgEl = document.querySelector('svg');
  var dynSvgBad = document.createElementNS('http://www.w3.org/2000/svg', 'style');
  dynSvgBad.id = 'dyn_svg_bad';
  watch(dynSvgBad, 'dyn_svg_bad');
  dynSvgBad.textContent = '#sd{background-color:rgb(7,8,9)}';
  svgEl.appendChild(dynSvgBad);
  L('dyn_svg_bad_sheet', !!dynSvgBad.sheet);

  // sheet.insertRule, adoptedStyleSheets, el.style.color are not gated by style-src-elem.
  document.getElementById('s_nonce').sheet.insertRule('#ins{color:rgb(21,22,23)}', 1);
  L('insertRule_color', C('ins'));
  var cs = new CSSStyleSheet();
  cs.replaceSync('#adp{color:rgb(31,32,33)}');
  document.adoptedStyleSheets = [cs];
  L('adopted_color', C('adp'));
  document.getElementById('inl').style.color = 'rgb(41,42,43)';
  L('el_style_color', C('inl'));

  setTimeout(function() {
    // Check SPV happened before error for dyn_bad.
    var spvIdx = LOGS.indexOf('SPV:dyn_bad');
    var errIdx = LOGS.indexOf('EV:dyn_bad:error');
    L('dyn_bad_order', (spvIdx >= 0 && errIdx > spvIdx) ? 'spv_before_err' : LOGS.join(','));
    L('dyn_bad_ev', EV['dyn_bad'] || 'none');
    L('dyn_hash_ev', EV['dyn_hash'] || 'none');
    L('dyn_svg_bad_ev', EV['dyn_svg_bad'] || 'none');
    L('spv_after_dyn', SPVS.length - spvBeforeDynBad);

    // Now re-setting textContent on dynBad (which already got nonce='n') re-evaluates and admits it.
    var spvBeforeRetry = SPVS.length;
    EV['dyn_bad'] = '';
    dynBad.textContent = '#sd{color:rgb(4,5,6)}';
    L('retry_sheet', !!dynBad.sheet);
    L('retry_color', C('sd'));

    // Setting wrong nonce on an admitted style and appending a child re-evaluates and refuses it.
    var sNonce = document.getElementById('s_nonce');
    watch(sNonce, 's_nonce');
    EV['s_nonce'] = '';
    LOGS = [];
    sNonce.nonce = 'wrong';
    sNonce.append('#sn{background-color:rgb(9,9,9)}');
    L('revoke_sheet', !!sNonce.sheet);
    L('revoke_color', C('sn'));

    // Replacing textContent on a refused element without valid nonce/hash triggers exactly 1 violation.
    var sBad = document.getElementById('s_bad');
    watch(sBad, 's_bad');
    EV['s_bad'] = '';
    var spvBeforeText = SPVS.length;
    sBad.textContent = '#sb{color:rgb(8,8,8)}';
    L('re_refuse_sheet', !!sBad.sheet);

    // CharacterData change on a text node child of <style> to matching hash admits it.
    var sData = document.createElement('style');
    sData.id = 's_data';
    sData.appendChild(document.createTextNode('#hdata{color:rgb(99,99,99)}'));
    document.head.appendChild(sData);
    L('data_before_sheet', !!sData.sheet);
    sData.firstChild.data = ''' + json.dumps(HASH_CSS_DATA) + r''';
    L('data_after_sheet', !!sData.sheet);
    L('data_after_color', C('hdata'));

    // removeChild on an admitted hashed style so remaining text no longer matches -> refused.
    var sRm = document.createElement('style');
    sRm.id = 's_rm';
    sRm.nonce = 'n';
    var t1 = document.createTextNode('#rm{color:rgb(55,66,77)}');
    var t2 = document.createTextNode(' ');
    sRm.appendChild(t1);
    sRm.appendChild(t2);
    document.head.appendChild(sRm);
    L('rm_before_sheet', !!sRm.sheet);
    sRm.nonce = 'bad';
    sRm.removeChild(t2);
    L('rm_after_sheet', !!sRm.sheet);
    L('rm_after_color', C('rm'));

    setTimeout(function() {
      L('retry_ev', EV['dyn_bad'] || 'none');
      L('revoke_ev', EV['s_nonce'] || 'none');
      var rSpv = LOGS.indexOf('SPV:s_nonce');
      var rErr = LOGS.indexOf('EV:s_nonce:error');
      L('revoke_order', (rSpv >= 0 && rErr > rSpv) ? 'spv_before_err' : LOGS.join(','));
      L('re_refuse_ev', EV['s_bad'] || 'none');
      // Expected new SPVs since spvBeforeText: s_nonce (1) + s_bad (1) + s_data initial (1) + s_rm after removeChild (1) = 4.
      L('re_refuse_spv_delta', SPVS.length - spvBeforeText);
      L('re_refuse_spv_list', SPVS.slice(spvBeforeText).sort().join(';'));
      // s_nonce was revoked -> no longer in document.styleSheets.
      var finalIds = [];
      for (var i = 0; i < document.styleSheets.length; i++) {
        finalIds.push(document.styleSheets[i].ownerNode ? document.styleSheets[i].ownerNode.id : 'none');
      }
      L('final_doc_sheets', finalIds.join(','));
      console.log('DONE');
    }, 300);
  }, 300);
});
</script>'''
)

# 2. Chunked parsing: a large <style> split across multiple network chunks must be judged only once on close.
CHUNK_CSS = '#ck{color:rgb(1,2,3)} ' + ('/* ' + 'a' * 100 + ' */\n') * 80
CHUNK_POLICY = "style-src 'sha256-" + sha256_b64(CHUNK_CSS) + "' 'nonce-n'"

# 3. innerHTML, template, cloneNode, shadow DOM, meta policy ordering.
PAGES['/dom-paths'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "style-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''
</script>
<template id=tpl><style id=tpl_s>#ptpl{color:rgb(10,11,12)}</style></template>
<div id=host></div>
<div id=ih_box></div>
<p id=ptpl>t</p><p id=pih>i</p><p id=pih_ok>io</p><p id=pcl>c</p>
<script nonce=n>
window.addEventListener('load', function() {
  setTimeout(function() {
    // Template contents must not have triggered any violation during parse.
    L('tpl_parse_spv', SPVS.length);

    // Inserting cloned template style triggers exactly 1 violation and is refused.
    var frag = document.getElementById('tpl').content.cloneNode(true);
    document.head.appendChild(frag);
    L('tpl_ins_sheet', !!document.getElementById('tpl_s').sheet);
    L('tpl_ins_color', C('ptpl'));

    // Cloning a refused style does not carry the refused flag: setting nonce before insert admits it.
    var cloned = document.getElementById('tpl_s').cloneNode(true);
    cloned.id = 'cl_ok';
    cloned.nonce = 'n';
    cloned.textContent = '#pcl{color:rgb(20,21,22)}';
    document.head.appendChild(cloned);
    L('clone_ok_sheet', !!cloned.sheet);
    L('clone_ok_color', C('pcl'));

    // innerHTML: refused style (1 violation), admitted style (0 violations).
    document.getElementById('ih_box').innerHTML =
      '<style id=ih_bad>#pih{color:rgb(30,31,32)}</style>' +
      '<style id=ih_ok nonce=n>#pih_ok{color:rgb(33,34,35)}</style>';
    L('ih_bad_sheet', !!document.getElementById('ih_bad').sheet);
    L('ih_bad_color', C('pih'));
    L('ih_ok_sheet', !!document.getElementById('ih_ok').sheet);
    L('ih_ok_color', C('pih_ok'));

    // Shadow DOM: refused style must not apply and must not appear in shadowRoot.styleSheets.
    var sr = document.getElementById('host').attachShadow({mode: 'open'});
    var srSpvs = [];
    sr.addEventListener('securitypolicyviolation', function(e) { srSpvs.push(e.target ? e.target.id : ''); });
    sr.innerHTML = '<style id=sh_bad>b{color:rgb(40,41,42)}</style><style id=sh_ok nonce=n>i{color:rgb(43,44,45)}</style><b id=sb>b</b><i id=si>i</i>';
    L('sh_bad_sheet', !!sr.getElementById('sh_bad').sheet);
    L('sh_ok_sheet', !!sr.getElementById('sh_ok').sheet);
    L('sh_bad_color', getComputedStyle(sr.getElementById('sb')).color);
    L('sh_ok_color', getComputedStyle(sr.getElementById('si')).color);
    L('sh_sheets_len', sr.styleSheets.length);

    setTimeout(function() {
      // Total SPVs: tpl_s (1) + ih_bad (1) + sh_bad retargeted to host (1) = 3.
      L('sh_inner_spv', srSpvs.join(','));
      L('total_spv', SPVS.length);
      L('spvs', SPVS.slice().sort().join(';'));
      console.log('DONE');
    }, 300);
  }, 150);
});
</script>'''
)

# 4. Meta policy ordering: <style> before <meta> keeps working, <style> after <meta> is refused.
PAGES['/meta-order'] = (
    'text/html; charset=utf-8',
    [],
    '<!doctype html><meta charset=utf-8><head>'
    '<script>' + COMMON_JS + '</script>'
    '<style id=before>#p1{color:rgb(1,2,3)}</style>'
    '<meta http-equiv="Content-Security-Policy" content="style-src \'nonce-n\'">'
    '<style id=after>#p2{color:rgb(4,5,6)}</style>'
    '<style id=after_ok nonce=n>#p3{color:rgb(7,8,9)}</style>'
    '</head><body><p id=p1>1</p><p id=p2>2</p><p id=p3>3</p>'
    '<script nonce=n>window.addEventListener("load", function() {'
    'L("before_color", C("p1")); L("before_sheet", !!document.getElementById("before").sheet);'
    'L("after_color", C("p2")); L("after_sheet", !!document.getElementById("after").sheet);'
    'L("after_ok_color", C("p3")); L("after_ok_sheet", !!document.getElementById("after_ok").sheet);'
    'setTimeout(function() { L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE"); }, 250);'
    '});</script></body>'
)

# 5. Frame isolation + srcdoc inheritance + frame with own CSP.
PAGES['/frame-child-csp'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "style-src 'nonce-fn'")],
    '<!doctype html><meta charset=utf-8><script nonce=fn>' + COMMON_JS + '</script>'
    '<style id=fbad>#fp1{color:rgb(1,2,3)}</style>'
    '<style id=fok nonce=fn>#fp2{color:rgb(4,5,6)}</style>'
    '<p id=fp1>1</p><p id=fp2>2</p>'
    '<script nonce=fn>window.addEventListener("load", function() {'
    'var d = document.createElement("style"); d.id = "fdyn"; d.textContent = "#fp1{background-color:rgb(9,9,9)}"; document.head.appendChild(d);'
    'setTimeout(function() {'
    'parent.postMessage({from:"csp", c1:C("fp1"), c2:C("fp2"), sbad:!!document.getElementById("fbad").sheet, sok:!!document.getElementById("fok").sheet, sdyn:!!d.sheet, spv:SPVS.length}, "*");'
    '}, 250);'
    '});</script>'
)
PAGES['/frame-child-free'] = (
    'text/html; charset=utf-8',
    [],
    '<!doctype html><meta charset=utf-8>'
    '<style id=ff>#fp{color:rgb(7,8,9)}</style><p id=fp>1</p>'
    '<script>window.addEventListener("load", function() {'
    'parent.postMessage({from:"free", c:getComputedStyle(document.getElementById("fp")).color, s:!!document.getElementById("ff").sheet}, "*");'
    '});</script>'
)
PAGES['/frames'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "style-src 'nonce-p'")],
    '<!doctype html><meta charset=utf-8><script nonce=p>'
    'var R = {};'
    'addEventListener("message", function(e) {'
    '  R[e.data.from] = e.data;'
    '  if (R.csp && R.free && R.srcdoc) {'
    '    console.log("CHK fcsp=" + R.csp.c1 + "|" + R.csp.c2 + "|" + R.csp.sbad + "|" + R.csp.sok + "|" + R.csp.sdyn + "|" + R.csp.spv);'
    '    console.log("CHK ffree=" + R.free.c + "|" + R.free.s);'
    '    console.log("CHK fsrcdoc=" + R.srcdoc.c + "|" + R.srcdoc.s + "|" + R.srcdoc.spv);'
    '    console.log("DONE");'
    '  }'
    '});'
    '</script>'
    '<iframe src="/frame-child-csp"></iframe>'
    '<iframe src="/frame-child-free"></iframe>'
    '<iframe srcdoc="<script nonce=p>var n=0;addEventListener(\'securitypolicyviolation\',function(){n++});</script>'
    '<style id=sd>#sp{color:rgb(1,2,3)}</style><p id=sp>x</p>'
    '<script nonce=p>window.addEventListener(\'load\',function(){setTimeout(function(){parent.postMessage({from:\'srcdoc\',c:getComputedStyle(document.getElementById(\'sp\')).color,s:!!document.getElementById(\'sd\').sheet,spv:n},\'*\')},250)});</script>"></iframe>'
)

# 6. Report-Only policy: style applies, sheet is non-null, load fires, 1 violation with disposition=report.
PAGES['/report-only'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy-Report-Only', "style-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<style id=ro_s>#pro{color:rgb(15,25,35)}</style><p id=pro>ro</p>'
    '<script>window.addEventListener("load", function() {'
    'var d = document.createElement("style"); d.id = "ro_d"; var ev = "";'
    'd.onload = function() { ev += "L"; }; d.onerror = function() { ev += "E"; };'
    'd.textContent = "#pro{background-color:rgb(16,26,36)}"; document.head.appendChild(d);'
    'setTimeout(function() {'
    'L("ro_color", C("pro")); L("ro_bg", C("pro", "backgroundColor"));'
    'L("ro_sheet", !!document.getElementById("ro_s").sheet); L("ro_dyn_sheet", !!d.sheet);'
    'L("ro_dyn_ev", ev); L("ro_spv_count", SPVS.length); L("ro_spvs", SPVS.slice().sort().join(";"));'
    'console.log("DONE"); }, 300);'
    '});</script>'
)

# 7. No-policy document: everything works as before, 0 violations.
PAGES['/no-policy'] = (
    'text/html; charset=utf-8',
    [],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<style id=np>#pnp{color:rgb(50,60,70)}</style>'
    '<svg><style id=npsvg>#pnp2{color:rgb(51,61,71)}</style></svg>'
    '<p id=pnp>1</p><p id=pnp2>2</p>'
    '<script>window.addEventListener("load", function() {'
    'var d = document.createElement("style"); var ev = "";'
    'd.onload = function() { ev += "L"; }; d.onerror = function() { ev += "E"; };'
    'd.textContent = "#pnp{background-color:rgb(52,62,72)}"; document.head.appendChild(d);'
    'setTimeout(function() {'
    'L("np_c1", C("pnp")); L("np_bg", C("pnp", "backgroundColor")); L("np_c2", C("pnp2"));'
    'L("np_sheets", document.styleSheets.length); L("np_ev", ev); L("np_spv", SPVS.length);'
    'console.log("DONE"); }, 250);'
    '});</script>'
)

# 8. Directive fallback & allow-side: default-src 'none' blocks, style-src 'unsafe-inline' allows,
#    style-src-elem overrides style-src.
PAGES['/directives-allow'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "default-src 'none'; script-src 'unsafe-inline'; img-src 'self'; style-src 'none'; style-src-elem 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<style id=da>#pda{color:rgb(70,80,90)}</style><p id=pda>ok</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() { L("da_color", C("pda")); L("da_sheet", !!document.getElementById("da").sheet); L("da_spv", SPVS.length); console.log("DONE"); }, 200);'
    '});</script>'
)
PAGES['/directives-block'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "default-src 'none'; script-src 'unsafe-inline'; img-src 'self'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<style id=db>#pdb{color:rgb(70,80,90)}</style><p id=pdb>no</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() { L("db_color", C("pdb")); L("db_sheet", !!document.getElementById("db").sheet); L("db_spv", SPVS.length); L("db_spvs", SPVS.join(";")); console.log("DONE"); }, 200);'
    '});</script>'
)

# A violation of an image waits for its own turn: the load event of an admitted <style> before it does not bring it
# forward, so a listener that a later inline script adds still hears of it.
PAGES['/image-turn'] = (
    'text/html; charset=utf-8',
    [],
    '<!DOCTYPE html><meta charset=utf-8>'
    '<meta http-equiv="Content-Security-Policy" content="img-src \'none\'">'
    '<style>#x{color:rgb(1,2,3)}</style><img src="data:image/png;base64,AAAA"><p id=x>x</p>'
    '<script>' + COMMON_JS + r'''
var imgs = 0;
addEventListener('securitypolicyviolation', function(e) { if (e.effectiveDirective === 'img-src' && e.blockedURI === 'data') imgs++; });
onload = function() { setTimeout(function() {
  L('it_color', C('x'));
  L('it_img_spv', imgs);
  console.log('DONE');
}, 100); };
''' + '</script>')

# 9. XHTML document with meta CSP ordering.
PAGES['/xhtml'] = (
    'application/xhtml+xml; charset=utf-8',
    [],
    '<?xml version="1.0" encoding="utf-8"?>'
    '<html xmlns="http://www.w3.org/1999/xhtml"><head>'
    '<script><![CDATA[' + COMMON_JS + ']]></script>'
    '<style id="xb">#px1{color:rgb(1,2,3)}</style>'
    '<meta http-equiv="Content-Security-Policy" content="style-src \'nonce-x\'"/>'
    '<style id="xa">#px2{color:rgb(4,5,6)}</style>'
    '<style id="xok" nonce="x">#px3{color:rgb(7,8,9)}</style>'
    '</head><body><p id="px1">1</p><p id="px2">2</p><p id="px3">3</p>'
    '<script nonce="x"><![CDATA[window.addEventListener("load", function() {'
    'L("xb_c", C("px1")); L("xb_s", !!document.getElementById("xb").sheet);'
    'L("xa_c", C("px2")); L("xa_s", !!document.getElementById("xa").sheet);'
    'L("xok_c", C("px3")); L("xok_s", !!document.getElementById("xok").sheet);'
    'setTimeout(function() { L("x_spv", SPVS.length); console.log("DONE"); }, 250);'
    '});]]></script></body></html>'
)

# 10. Unclosed SVG <style> under CSP: stays inactive while open and after EOF when unauthorized,
#     and applies on close when authorized by nonce.
PAGES['/unclosed-svg-blocked'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "script-src 'self' 'unsafe-inline'; style-src 'nonce-n'; img-src *")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<p id=p>x</p>'
    '<svg><style id=us_bad>#p{color:rgb(3,3,3);background-image:url(/unclosed-bg.png)}'
    '<foreignObject><div>body</div>'
    '<script>L("during", C("p"));</script>'
    '<script src="/slow-layout.js"></script>'
    '<script>L("after_slow", C("p")); setTimeout(function() {'
    'L("end", C("p")); L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE");'
    '}, 300);</script>'
)

PAGES['/unclosed-svg-allowed'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "script-src 'self' 'unsafe-inline'; style-src 'nonce-n'; img-src *")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<p id=p>x</p><div id=bg>b</div>'
    '<svg><style id=us_ok nonce=n>#p{color:rgb(5,6,7)} #bg{width:16px;height:16px;background-image:url(/allowed-bg.png)}'
    '<foreignObject><script>L("during", C("p"));</script></foreignObject></style></svg>'
    '<script>L("after", C("p")); setTimeout(function() {'
    'L("end", C("p")); L("sheet", !!document.getElementById("us_ok").sheet);'
    'L("spv_count", SPVS.length); console.log("DONE");'
    '}, 300);</script>'
)

PAGES['/unclosed-svg-nopolicy'] = (
    'text/html; charset=utf-8',
    [],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<p id=p>x</p>'
    '<svg><style id=us_np>#p{color:rgb(8,9,10)}'
    '<foreignObject><script>L("during", C("p"));</script></foreignObject></style></svg>'
    '<script>L("after", C("p")); setTimeout(function() {'
    'L("spv_count", SPVS.length); console.log("DONE");'
    '}, 200);</script>'
)

# 11. document.write <style> under CSP (unauthorized and nonce-authorized) and without CSP.
PAGES['/docwrite-csp'] = (
    'text/html; charset=utf-8',
    [('Content-Security-Policy', "script-src 'unsafe-inline'; style-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<p id=p1>1</p><p id=p2>2</p>'
    '<script>'
    'document.write("<style id=dw_bad>#p1{color:rgb(3,3,3)}");'
    'L("bad_open", C("p1"));'
    'document.write("</style>");'
    'L("bad_closed", C("p1"));'
    'document.write("<style id=dw_ok nonce=n>#p2{color:rgb(11,12,13)}");'
    'L("ok_open", C("p2"));'
    'document.write("</style>");'
    'L("ok_closed", C("p2"));'
    'setTimeout(function() {'
    'L("bad_later", C("p1")); L("ok_later", C("p2"));'
    'L("bad_sheet", !!document.getElementById("dw_bad").sheet);'
    'L("ok_sheet", !!document.getElementById("dw_ok").sheet);'
    'L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE");'
    '}, 300);'
    '</script>'
)

PAGES['/docwrite-nopolicy'] = (
    'text/html; charset=utf-8',
    [],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<p id=p1>1</p>'
    '<script>'
    'document.write("<style id=dw_np>#p1{color:rgb(14,15,16)}");'
    'L("open", C("p1"));'
    'document.write("</style>");'
    'L("closed", C("p1"));'
    'setTimeout(function() { L("spv_count", SPVS.length); console.log("DONE"); }, 200);'
    '</script>'
)


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        path = urllib.parse.urlsplit(self.path).path
        if path == '/refused-import.css':
            hits['refused_import'] += 1
            body = b'#sb{background-color:rgb(255,0,0)}'
            self.send_response(200)
            self.send_header('Content-Type', 'text/css')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if path in ('/unclosed-bg.png', '/allowed-bg.png'):
            key = 'unclosed_bg' if path == '/unclosed-bg.png' else 'allowed_bg'
            hits[key] += 1
            body = (
                b'\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x00\x00\x00\x01\x00\x00\x00\x01'
                b'\x08\x02\x00\x00\x00\x90wS\xde\x00\x00\x00\x0cIDATx\x9cc\xf8\xcf\xc0'
                b'\x00\x00\x03\x01\x01\x00\x18\xdd\x8d\xb0\x00\x00\x00\x00IEND\xaeB`\x82'
            )
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if path == '/slow-layout.js':
            time.sleep(0.35)
            body = b'document.getElementById("p").offsetTop;'
            self.send_response(200)
            self.send_header('Content-Type', 'text/javascript')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if path == '/chunked':
            head = (
                '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + '</script><style id=ck_s>'
            ).encode('utf-8')
            mid1 = CHUNK_CSS[:len(CHUNK_CSS) // 2].encode('utf-8')
            mid2 = CHUNK_CSS[len(CHUNK_CSS) // 2:].encode('utf-8')
            tail = (
                '</style><p id=ck>ck</p><script nonce=n>window.addEventListener("load",function(){'
                'setTimeout(function(){L("ck_color",C("ck"));L("ck_sheet",!!document.getElementById("ck_s").sheet);'
                'L("ck_spv",SPVS.length);console.log("DONE")},200)});</script>'
            ).encode('utf-8')
            total = len(head) + len(mid1) + len(mid2) + len(tail)
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Security-Policy', CHUNK_POLICY)
            self.send_header('Content-Length', str(total))
            self.end_headers()
            self.wfile.write(head)
            self.wfile.flush()
            time.sleep(0.05)
            self.wfile.write(mid1)
            self.wfile.flush()
            time.sleep(0.05)
            self.wfile.write(mid2)
            self.wfile.flush()
            time.sleep(0.05)
            self.wfile.write(tail)
            self.wfile.flush()
            return
        if path in PAGES:
            ctype, hdrs, text = PAGES[path]
            body = text.encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', ctype)
            for k, v in hdrs:
                self.send_header(k, v)
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(404)
        self.end_headers()


srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
srv.daemon_threads = True
port = srv.server_address[1]
threading.Thread(target=srv.serve_forever, daemon=True).start()

failures = []
passed = 0

def run_page(path, expect, async_mode=True, render_output=None):
    global passed
    if render_output is not None:
        cmd = [browser, '--render', '--output=' + render_output]
    else:
        cmd = [browser, '--run']
    if async_mode:
        cmd.append('--async')
    cmd.extend(['--settle-ms=2500', 'http://127.0.0.1:%d%s' % (port, path)])
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    out = res.stdout.decode('utf-8', 'replace')
    tag = path.lstrip('/') + ('-render' if render_output else ('-async' if async_mode else '-sync'))
    with open(os.path.join(work, tag + '.out'), 'w', encoding='utf-8') as fh:
        fh.write(out)
    got = {}
    done = False
    for line in out.splitlines():
        if line.startswith('console: '):
            line = line[9:]
        if line == 'DONE':
            done = True
        elif line.startswith('CHK '):
            rest = line[4:]
            if '=' in rest:
                k, v = rest.split('=', 1)
                got[k] = v
    if res.returncode != 0 or not done:
        failures.append('%s: exit=%d done=%s' % (tag, res.returncode, done))
        return
    for k, want in expect.items():
        actual = got.get(k)
        if actual == want:
            passed += 1
        else:
            failures.append('%s %s: got=%r want=%r' % (tag, k, actual, want))

run_page('/core', {
    'parse_nonce_color': 'rgb(1, 2, 3)',
    'parse_nonce_sheet': 'true',
    'parse_hash_color': 'rgb(10, 20, 30)',
    'parse_hash_sheet': 'true',
    'parse_bad_color': 'rgb(0, 0, 0)',
    'parse_bad_sheet': 'false',
    'parse_svg_bad_color': 'rgb(0, 0, 0)',
    'parse_svg_bad_sheet': 'false',
    'parse_svg_ok_color': 'rgb(2, 3, 4)',
    'parse_svg_ok_sheet': 'true',
    'parse_svg_hash_color': 'rgb(13, 23, 33)',
    'parse_svg_hash_sheet': 'true',
    'parse_doc_sheets': 's_nonce,s_hash,s_svg_ok,s_svg_hash',
    'parse_spv_count': '2',
    'parse_spvs': 'style-src-elem|inline|s_bad|enforce;style-src-elem|inline|s_svg_bad|enforce',
    'dyn_bad_sheet': 'false',
    'dyn_bad_color': 'rgb(0, 0, 0)',
    'nonce_only_sheet': 'false',
    'nonce_only_color': 'rgb(0, 0, 0)',
    'dyn_hash_sheet': 'true',
    'dyn_hash_color': 'rgb(11, 21, 31)',
    'dyn_svg_bad_sheet': 'false',
    'insertRule_color': 'rgb(21, 22, 23)',
    'adopted_color': 'rgb(31, 32, 33)',
    'el_style_color': 'rgb(41, 42, 43)',
    'dyn_bad_order': 'spv_before_err',
    'dyn_bad_ev': 'E',
    'dyn_hash_ev': 'L',
    'dyn_svg_bad_ev': 'E',
    'spv_after_dyn': '2',
    'retry_sheet': 'true',
    'retry_color': 'rgb(4, 5, 6)',
    'revoke_sheet': 'false',
    'revoke_color': 'rgb(0, 0, 0)',
    're_refuse_sheet': 'false',
    'data_before_sheet': 'false',
    'data_after_sheet': 'true',
    'data_after_color': 'rgb(12, 22, 32)',
    'rm_before_sheet': 'true',
    'rm_after_sheet': 'false',
    'rm_after_color': 'rgb(0, 0, 0)',
    'retry_ev': 'L',
    'revoke_ev': 'E',
    'revoke_order': 'spv_before_err',
    're_refuse_ev': 'E',
    're_refuse_spv_delta': '4',
    're_refuse_spv_list': 'style-src-elem|inline|s_bad|enforce;style-src-elem|inline|s_data|enforce;style-src-elem|inline|s_nonce|enforce;style-src-elem|inline|s_rm|enforce',
    'final_doc_sheets': 's_hash,dyn_bad,dyn_hash,s_data,s_svg_ok,s_svg_hash',
})

if hits['refused_import'] == 0:
    passed += 1
else:
    failures.append('core refused_import hits=%d want=0' % hits['refused_import'])

run_page('/chunked', {
    'ck_color': 'rgb(1, 2, 3)',
    'ck_sheet': 'true',
    'ck_spv': '0',
})

run_page('/dom-paths', {
    'tpl_parse_spv': '0',
    'tpl_ins_sheet': 'false',
    'tpl_ins_color': 'rgb(0, 0, 0)',
    'clone_ok_sheet': 'true',
    'clone_ok_color': 'rgb(20, 21, 22)',
    'ih_bad_sheet': 'false',
    'ih_bad_color': 'rgb(0, 0, 0)',
    'ih_ok_sheet': 'true',
    'ih_ok_color': 'rgb(33, 34, 35)',
    'sh_bad_sheet': 'false',
    'sh_ok_sheet': 'true',
    'sh_bad_color': 'rgb(0, 0, 0)',
    'sh_ok_color': 'rgb(43, 44, 45)',
    'sh_sheets_len': '1',
    'sh_inner_spv': 'sh_bad',
    'total_spv': '3',
    'spvs': 'style-src-elem|inline|host|enforce;style-src-elem|inline|ih_bad|enforce;style-src-elem|inline|tpl_s|enforce',
})

run_page('/meta-order', {
    'before_color': 'rgb(1, 2, 3)',
    'before_sheet': 'true',
    'after_color': 'rgb(0, 0, 0)',
    'after_sheet': 'false',
    'after_ok_color': 'rgb(7, 8, 9)',
    'after_ok_sheet': 'true',
    'spv_count': '1',
    'spvs': 'style-src-elem|inline|after|enforce',
})

run_page('/image-turn', {
    'it_color': 'rgb(1, 2, 3)',
    'it_img_spv': '1',
})

run_page('/frames', {
    'fcsp': 'rgb(0, 0, 0)|rgb(4, 5, 6)|false|true|false|2',
    'ffree': 'rgb(7, 8, 9)|true',
    'fsrcdoc': 'rgb(0, 0, 0)|false|1',
})

run_page('/report-only', {
    'ro_color': 'rgb(15, 25, 35)',
    'ro_bg': 'rgb(16, 26, 36)',
    'ro_sheet': 'true',
    'ro_dyn_sheet': 'true',
    'ro_dyn_ev': 'L',
    'ro_spv_count': '2',
    'ro_spvs': 'style-src-elem|inline|ro_d|report;style-src-elem|inline|ro_s|report',
})

run_page('/no-policy', {
    'np_c1': 'rgb(50, 60, 70)',
    'np_bg': 'rgb(52, 62, 72)',
    'np_c2': 'rgb(51, 61, 71)',
    'np_sheets': '3',
    'np_ev': 'L',
    'np_spv': '0',
})

run_page('/directives-allow', {
    'da_color': 'rgb(70, 80, 90)',
    'da_sheet': 'true',
    'da_spv': '0',
})

run_page('/directives-block', {
    'db_color': 'rgb(0, 0, 0)',
    'db_sheet': 'false',
    'db_spv': '1',
    'db_spvs': 'style-src-elem|inline|db|enforce',
})

run_page('/xhtml', {
    'xb_c': 'rgb(1, 2, 3)',
    'xb_s': 'true',
    'xa_c': 'rgb(0, 0, 0)',
    'xa_s': 'false',
    'xok_c': 'rgb(7, 8, 9)',
    'xok_s': 'true',
    'x_spv': '1',
})

run_page('/unclosed-svg-blocked', {
    'during': 'rgb(0, 0, 0)',
    'after_slow': 'rgb(0, 0, 0)',
    'end': 'rgb(0, 0, 0)',
    'spv_count': '1',
    'spvs': 'style-src-elem|inline|us_bad|enforce',
}, render_output=os.path.join(work, 'unclosed-svg-blocked.png'))
if hits['unclosed_bg'] == 0:
    passed += 1
else:
    failures.append('unclosed-svg-blocked unclosed_bg hits=%d want=0' % hits['unclosed_bg'])

run_page('/unclosed-svg-allowed', {
    'during': 'rgb(0, 0, 0)',
    'after': 'rgb(5, 6, 7)',
    'end': 'rgb(5, 6, 7)',
    'sheet': 'true',
    'spv_count': '0',
}, render_output=os.path.join(work, 'unclosed-svg-allowed.png'))
if hits['allowed_bg'] >= 1:
    passed += 1
else:
    failures.append('unclosed-svg-allowed allowed_bg hits=%d want>=1' % hits['allowed_bg'])

run_page('/unclosed-svg-nopolicy', {
    'during': 'rgb(8, 9, 10)',
    'after': 'rgb(8, 9, 10)',
    'spv_count': '0',
})

run_page('/docwrite-csp', {
    'bad_open': 'rgb(0, 0, 0)',
    'bad_closed': 'rgb(0, 0, 0)',
    'bad_later': 'rgb(0, 0, 0)',
    'bad_sheet': 'false',
    'ok_open': 'rgb(0, 0, 0)',
    'ok_closed': 'rgb(11, 12, 13)',
    'ok_later': 'rgb(11, 12, 13)',
    'ok_sheet': 'true',
    'spv_count': '1',
    'spvs': 'style-src-elem|inline|dw_bad|enforce',
})

run_page('/docwrite-nopolicy', {
    'open': 'rgb(14, 15, 16)',
    'closed': 'rgb(14, 15, 16)',
    'spv_count': '0',
})

print('checks passed=%d failed=%d' % (passed, len(failures)))
for f in failures:
    print('FAIL:', f)
sys.exit(0 if not failures else 1)
PY

if /usr/bin/python3 -I "$work/driver.py" "$browser" "$work"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
