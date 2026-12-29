#!/bin/sh
# Verifies that Content-Security-Policy style-src and style-src-elem govern
# external <link rel=stylesheet>, <link rel="alternate stylesheet">,
# <link rel=preload as=style>, @import rules, redirects (async and sync),
# document-level cache isolation across policies, default-src fallback,
# report-only policies, and pre-parse scanning without fetching refused URLs.
# Last line: browser-csp-style-link-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-csp-style-link-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-csp-style-link-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-csp-style-link.XXXXXX") || exit 1
fi

cat > "$work/driver.py" <<'PY'
import collections
import http.server
import os
import subprocess
import sys
import threading
import urllib.parse

browser, work = sys.argv[1], sys.argv[2]

hits = collections.Counter()
ports = {}

COMMON_JS = r'''
var SPVS = [];
var EV = {};
var LOGS = [];
function L(k, v) { console.log('CHK ' + k + '=' + v); }
function C(id, prop) { return getComputedStyle(document.getElementById(id))[prop || 'color']; }
addEventListener('securitypolicyviolation', function(e) {
  var id = (e.target && e.target.id) ? e.target.id : (e.target && e.target.nodeName ? e.target.nodeName : 'win');
  var uri = e.blockedURI.replace(location.origin, '@A@').replace('@B_PLACEHOLDER@', '@' + 'B@');
  SPVS.push(e.effectiveDirective + '|' + uri + '|' + id + '|' + e.disposition);
  LOGS.push('SPV:' + uri);
});
function watch(el, name) {
  el.addEventListener('load', function() { EV[name] = (EV[name] || '') + 'L'; LOGS.push('EV:' + name + ':load'); });
  el.addEventListener('error', function() { EV[name] = (EV[name] || '') + 'E'; LOGS.push('EV:' + name + ':error'); });
}
'''

CSS_BODIES = {
    '/ok.css': '#p_ok{color:rgb(1,2,3)}',
    '/dup.css': '#p_dup{color:rgb(2,3,4)}',
    '/alt.css': '#p_alt{color:rgb(3,4,5)}',
    '/pre.css': '#p_pre{color:rgb(4,5,6)}',
    '/self.css': '#p_self{color:rgb(5,6,7)}',
    '/b-only.css': '#p_other{color:rgb(6,7,8)}',
    '/b-redir.css': '#p_redir{color:rgb(7,8,9)}',
    '/b-nonce-redir.css': '#p_nredir{color:rgb(8,9,10)}',
    '/b-imp.css': '#p_imp_child{color:rgb(9,10,11)}',
    '/b-st-imp.css': '#p_st_imp{color:rgb(10,11,12)}',
    '/b-imp-redir.css': '#p_imp_redir{color:rgb(11,12,13)}',
    '/imp-parent.css': '@import "@B@/b-imp.css"; #p_imp_parent{color:rgb(12,13,14)}',
    '/imp-redir-parent.css': '@import "/redir-imp.css"; #p_imp_rp{color:rgb(13,14,15)}',
    '/shared1.css': '#p_sh1{color:rgb(20,21,22)}',
    '/shared2.css': '#p_sh2{color:rgb(23,24,25)}',
    '/scan-blocked.css': '#p_sb{color:rgb(30,31,32)}',
    '/scan-pre-blocked.css': '#p_spb{color:rgb(33,34,35)}',
    '/scan-redir-target.css': '#p_srt{color:rgb(36,37,38)}',
    '/ro-blocked.css': '#p_ro{color:rgb(40,41,42)}',
    '/ro-redir-target.css': '#p_ror{color:rgb(43,44,45)}',
    '/ro-imp-parent.css': '@import "@B@/ro-imp-child.css"; #p_roip{color:rgb(46,47,48)}',
    '/ro-imp-child.css': '#p_roic{color:rgb(49,50,51)}',
    '/def.css': '#p_def{color:rgb(52,53,54)}',
    '/frame-imp-blocked.css': '#fp_imp{color:rgb(60,61,62)}',
    '/frame-imp-free.css': '#fp_imp{color:rgb(61,62,63)}',
    '/frame-imp-sand.css': '#fp_imp{color:rgb(62,63,64)}',
    '/frame-imp-same.css': '#fp_imp{color:rgb(64,65,66)}',
    '/stable1.css': '#p1{color:rgb(70,71,72)}',
    '/stable2.css': '#p2{color:rgb(71,72,73)}',
    '/refused-later.css': '#p_ref{color:rgb(72,73,74)}',
    '/refused-rehref.css': '#p_ref{color:rgb(73,74,75)}',
    '/meta-before.css': '#p_mb{color:rgb(76,77,78)}',
    '/meta-after.css': '#p_ma{color:rgb(77,78,79)}',
    '/np-sheet.css': '#p_np{color:rgb(80,81,82)}',
    '/alt-notitle.css': '#p_np{background-color:rgb(81,82,83)}',
    '/alt-emptytitle.css': '#p_np{background-color:rgb(82,83,84)}',
    '/alt-titled.css': '#p_np{background-color:rgb(83,84,85)}',
    '/alt-csp-notitle.css': '#p_alt{color:rgb(84,85,86)}',
    '/alt-csp-empty.css': '#p_alt{color:rgb(85,86,87)}',
    '/alt-csp-titled.css': '#p_alt{color:rgb(86,87,88)}',
    '/b-multi-target.css': '#p_multi{color:rgb(90,91,92)}',
    '/imp-keep-style.css': '#p_ks{color:rgb(255,0,0)}',
    '/imp-keep-link.css': '@import "/imp-keep-child.css"; #p_kl{color:rgb(10,20,30)}',
    '/imp-keep-child.css': '#p_kc{color:rgb(255,0,0)}',
    '/imp-permit.css': '#p_perm{color:rgb(255,0,0)}',
    '/imp-pre.css': '#p_pre{color:rgb(255,0,0)}',
    '/imp-mut-before.css': '#p_mut{color:rgb(20,30,40)}',
    '/imp-mut-after.css': '#p_mut{color:rgb(21,31,41)}',
    '/imp-reins.css': '#p_reins{color:rgb(30,40,50)}',
    '/imp-post-new.css': '#p_post{color:rgb(40,50,60)}',
    '/pshare-imp1.css': '@import "/pshare-child1.css"; #p_ps1_own{color:rgb(1,1,1)}',
    '/pshare-child1.css': '#p_ps1{color:rgb(255,0,0)}',
    '/pshare-imp2.css': '@import "/pshare-child2.css"; #p_ps2_own{color:rgb(2,2,2)}',
    '/pshare-imp2b.css': '@import "/pshare-child2.css"; #p_ps2_own{color:rgb(2,2,2)}',
    '/pshare-child2.css': '#p_ps2{color:rgb(255,0,0)}',
    '/pshare-imp3.css': '@import "/pshare-child3.css"; #p_ps3_own{color:rgb(3,3,3)}',
    '/pshare-child3.css': '#p_ps3{color:rgb(255,0,0)}',
    '/pshare-keep.css': '@import "/pshare-keep-child.css"; #p_pk_own{color:rgb(4,4,4)}',
    '/pshare-keep-child.css': '#p_pk{color:rgb(10,20,30)}',
    '/nopol-shared.css': '#p_nps{color:rgb(15,25,35)}',
    '/ed-ins-style.css': '#p_eis{color:rgb(255,0,0)}',
    '/ed-ins-link.css': '@import "/ed-ins-link-child.css"; i{}',
    '/ed-ins-link-child.css': '#p_eil{color:rgb(255,0,0)}',
    '/ed-del-keep.css': '#p_edk{color:rgb(255,0,0)}',
    '/ed-del-drop.css': '#p_edd{color:rgb(11,22,33)}',
    '/ed-del-recheck.css': '#p_edr{color:rgb(255,0,0)}',
    '/ed-med-recheck.css': '#p_emr{color:rgb(255,0,0)}',
    '/ed-med-link.css': '@import "/ed-med-link-child.css"; i{}',
    '/ed-med-link-child.css': '#p_eml{color:rgb(255,0,0)}',
}

PAGES = {}

# 1. Nonce policy: nonce link allowed (even across cross-origin redirect), missing nonce blocked (with sheet non-null + SecurityError on cssRules),
#    duplicate blocked links produce 2 violations + 2 errors, alternate stylesheet checked, preload as=style checked,
#    <style nonce> @import is NOT exempted by nonce (other rules in <style> still apply).
PAGES['/nonce'] = (
    [('Content-Security-Policy', "style-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''</script>
<link id=l_ok rel=stylesheet nonce=n href="/ok.css">
<link id=l_nredir rel=stylesheet nonce=n href="/redir-nonce.css">
<link id=l_dup1 rel=stylesheet href="/dup.css">
<link id=l_dup2 rel=stylesheet href="/dup.css">
<link id=l_alt rel="alternate stylesheet" title=q href="/alt.css">
<link id=l_pre rel=preload as=style href="/pre.css">
<style id=s_imp nonce=n>@import "@B@/b-st-imp.css"; #p_st_own{color:rgb(14,15,16)}</style>
<p id=p_ok>1</p><p id=p_nredir>2</p><p id=p_dup>3</p><p id=p_alt>4</p><p id=p_pre>5</p><p id=p_st_own>6</p><p id=p_st_imp>7</p>
<script nonce=n>
window.addEventListener('load', function() {
  L('ok_color', C('p_ok'));
  L('nredir_color', C('p_nredir'));
  L('dup_color', C('p_dup'));
  L('alt_color', C('p_alt'));
  L('st_own_color', C('p_st_own'));
  L('st_imp_color', C('p_st_imp'));

  var ldup1 = document.getElementById('l_dup1');
  L('dup1_has_sheet', !!ldup1.sheet);
  var rulesRes = 'none';
  if (ldup1.sheet) {
    try { rulesRes = 'len:' + ldup1.sheet.cssRules.length; } catch (e) { rulesRes = 'err:' + e.name; }
  }
  L('dup1_rules', rulesRes);

  // Dynamically add two identical refused links + one refused preload + one refused alternate + one allowed nonce link to capture load/error events cleanly.
  var d1 = document.createElement('link'); d1.rel = 'stylesheet'; d1.href = '/dup.css?d'; watch(d1, 'd1');
  var d2 = document.createElement('link'); d2.rel = 'stylesheet'; d2.href = '/dup.css?d'; watch(d2, 'd2');
  var da = document.createElement('link'); da.rel = 'alternate stylesheet'; da.title = 'a'; da.href = '/alt.css?d'; watch(da, 'da');
  var dp = document.createElement('link'); dp.rel = 'preload'; dp.as = 'style'; dp.href = '/pre.css?d'; watch(dp, 'dp');
  var dok = document.createElement('link'); dok.rel = 'stylesheet'; dok.nonce = 'n'; dok.href = '/ok.css?d'; watch(dok, 'dok');
  var dnr = document.createElement('link'); dnr.rel = 'stylesheet'; dnr.nonce = 'n'; dnr.href = '/redir-nonce.css?d'; watch(dnr, 'dnr');
  document.head.appendChild(d1);
  document.head.appendChild(d2);
  document.head.appendChild(da);
  document.head.appendChild(dp);
  document.head.appendChild(dok);
  document.head.appendChild(dnr);

  setTimeout(function() {
    L('d1_ev', EV['d1'] || 'none');
    L('d2_ev', EV['d2'] || 'none');
    L('da_ev', EV['da'] || 'none');
    L('dp_ev', EV['dp'] || 'none');
    L('dok_ev', EV['dok'] || 'none');
    L('dnr_ev', EV['dnr'] || 'none');
    L('d1_sheet', !!d1.sheet);
    // Count violations for each category.
    function countPrefix(prefix) {
      var n = 0;
      for (var i = 0; i < SPVS.length; i++) {
        if (SPVS[i] === prefix) n++;
      }
      return n;
    }
    L('spv_dup_parse', countPrefix('style-src-elem|@A@/dup.css|#document|enforce'));
    L('spv_dup_dyn', countPrefix('style-src-elem|@A@/dup.css?d|#document|enforce'));
    L('spv_alt_parse', countPrefix('style-src-elem|@A@/alt.css|#document|enforce'));
    L('spv_alt_dyn', countPrefix('style-src-elem|@A@/alt.css?d|#document|enforce'));
    L('spv_pre_parse', countPrefix('style-src-elem|@A@/pre.css|#document|enforce'));
    L('spv_pre_dyn', countPrefix('style-src-elem|@A@/pre.css?d|#document|enforce'));
    L('spv_st_imp', countPrefix('style-src-elem|' + '@' + 'B@/b-st-imp.css|#document|enforce'));
    L('spv_before_err_d1', LOGS.indexOf('SPV:@A@/dup.css?d') < LOGS.indexOf('EV:d1:error'));
    L('spv_total', SPVS.length);
    console.log('DONE');
  }, 400);
});
</script>'''
)

# 2. 'self' policy: same-origin allowed, cross-origin blocked, data: blocked, blob: blocked,
#    cross-origin redirect blocked (blockedURI = original asked URL), external @import blocked (parent rules still apply, link fires error),
#    external @import cross-origin redirect blocked (blockedURI = original asked import URL, link fires error).
PAGES['/self'] = (
    [('Content-Security-Policy', "style-src 'self'; script-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''</script>
<p id=p_self>1</p><p id=p_other>2</p><p id=p_redir>3</p><p id=p_data>4</p><p id=p_blob>5</p>
<p id=p_imp_parent>6</p><p id=p_imp_child>7</p><p id=p_imp_rp>8</p><p id=p_imp_redir>9</p>
<script nonce=n>
window.addEventListener('load', function() {
  var lSelf = document.createElement('link'); lSelf.rel = 'stylesheet'; lSelf.href = '/self.css'; watch(lSelf, 'self');
  var lOther = document.createElement('link'); lOther.rel = 'stylesheet'; lOther.href = '@B@/b-only.css'; watch(lOther, 'other');
  var lRedir = document.createElement('link'); lRedir.rel = 'stylesheet'; lRedir.href = '/redir-cross.css'; watch(lRedir, 'redir');
  var lData = document.createElement('link'); lData.rel = 'stylesheet'; lData.href = 'data:text/css,%23p_data{color:rgb(1,2,3)}'; watch(lData, 'data');
  var blobUrl = URL.createObjectURL(new Blob(['#p_blob{color:rgb(1,2,3)}'], {type: 'text/css'}));
  var lBlob = document.createElement('link'); lBlob.rel = 'stylesheet'; lBlob.href = blobUrl; watch(lBlob, 'blob');
  var lImp = document.createElement('link'); lImp.rel = 'stylesheet'; lImp.href = '/imp-parent.css'; watch(lImp, 'imp');
  var lImpR = document.createElement('link'); lImpR.rel = 'stylesheet'; lImpR.href = '/imp-redir-parent.css'; watch(lImpR, 'impr');
  document.head.appendChild(lSelf);
  document.head.appendChild(lOther);
  document.head.appendChild(lRedir);
  document.head.appendChild(lData);
  document.head.appendChild(lBlob);
  document.head.appendChild(lImp);
  document.head.appendChild(lImpR);

  setTimeout(function() {
    L('self_c', C('p_self')); L('self_ev', EV['self'] || 'none');
    L('other_c', C('p_other')); L('other_ev', EV['other'] || 'none');
    L('redir_c', C('p_redir')); L('redir_ev', EV['redir'] || 'none');
    var redirSheet = lRedir.sheet;
    var redirRules = 'missing';
    if (redirSheet) {
      try { void redirSheet.cssRules; redirRules = 'readable'; } catch (e) { redirRules = e.name; }
    }
    L('redir_sheet', redirSheet !== null ? 'nonnull' : 'null');
    L('redir_rules', redirRules);
    L('data_c', C('p_data')); L('data_ev', EV['data'] || 'none');
    L('blob_c', C('p_blob')); L('blob_ev', EV['blob'] || 'none');
    L('imp_parent_c', C('p_imp_parent')); L('imp_child_c', C('p_imp_child')); L('imp_ev', EV['imp'] || 'none');
    L('impr_parent_c', C('p_imp_rp')); L('impr_child_c', C('p_imp_redir')); L('impr_ev', EV['impr'] || 'none');
    L('spv_count', SPVS.length);
    L('spvs', SPVS.slice().sort().join(';'));
    console.log('DONE');
  }, 500);
});
</script>'''
)

# 3. Cache isolation in both orders:
#    Order A: parent (no policy) fetches /shared1.css first -> iframe (style-src 'none') links /shared1.css -> refused in iframe.
#    Order B: parent (style-src 'none') refuses /shared2.css first -> iframe (no policy) links /shared2.css -> admitted in iframe.
PAGES['/iso-a-frame'] = (
    [('Content-Security-Policy', "style-src 'none'; script-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''</script>
<p id=p_sh1>1</p>
<script nonce=n>
window.addEventListener('load', function() {
  var l = document.createElement('link'); l.rel = 'stylesheet'; l.href = '/shared1.css'; watch(l, 'l');
  document.head.appendChild(l);
  setTimeout(function() {
    parent.postMessage({from:'isoA', c:C('p_sh1'), ev:EV['l']||'none', spv:SPVS.length}, '*');
  }, 350);
});
</script>'''
)
PAGES['/iso-a'] = (
    [],
    '<!doctype html><meta charset=utf-8><link rel=stylesheet href="/shared1.css"><p id=p_sh1>1</p>'
    '<script>window.addEventListener("load", function() {'
    'console.log("CHK parent_c=" + getComputedStyle(document.getElementById("p_sh1")).color);'
    'addEventListener("message", function(e) {'
    '  console.log("CHK frame=" + e.data.c + "|" + e.data.ev + "|" + e.data.spv); console.log("DONE");'
    '});'
    'var f = document.createElement("iframe"); f.src = "/iso-a-frame"; document.body.appendChild(f);'
    '});</script>'
)

PAGES['/iso-b-frame'] = (
    [],
    '<!doctype html><meta charset=utf-8><p id=p_sh2>2</p>'
    '<script>window.addEventListener("load", function() {'
    'var l = document.createElement("link"); l.rel = "stylesheet"; l.href = "/shared2.css";'
    'var ev = ""; l.onload = function(){ ev += "L"; }; l.onerror = function(){ ev += "E"; };'
    'document.head.appendChild(l);'
    'setTimeout(function() { parent.postMessage({from:"isoB", c:getComputedStyle(document.getElementById("p_sh2")).color, ev:ev}, "*"); }, 350);'
    '});</script>'
)
PAGES['/iso-b'] = (
    [('Content-Security-Policy', "style-src 'none'; script-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''</script>
<link id=l_p rel=stylesheet href="/shared2.css"><p id=p_sh2>2</p>
<script nonce=n>
window.addEventListener('load', function() {
  L('parent_c', C('p_sh2'));
  addEventListener('message', function(e) {
    L('frame', e.data.c + '|' + e.data.ev);
    L('parent_spv', SPVS.length);
    console.log('DONE');
  });
  var f = document.createElement('iframe'); f.src = '/iso-b-frame'; document.body.appendChild(f);
});
</script>'''
)

# 4. Pre-parse scan must NOT fetch refused <link rel=stylesheet>, refused <link rel=preload as=style>, or cross-origin redirect targets.
PAGES['/scan'] = (
    [('Content-Security-Policy', "style-src 'self'; font-src 'self'; script-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><head>'
    '<link rel=stylesheet href="@B@/scan-blocked.css">'
    '<link rel=preload as=style href="@B@/scan-pre-blocked.css">'
    '<link rel=preload as=font crossorigin href="@B@/scan-font.woff2">'
    '<link rel=stylesheet href="/scan-redir.css">'
    '</head><body><p id=p_sb>1</p><p id=p_spb>2</p><p id=p_srt>3</p>'
    '<script nonce=n>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'console.log("CHK sb=" + getComputedStyle(document.getElementById("p_sb")).color);'
    'console.log("CHK srt=" + getComputedStyle(document.getElementById("p_srt")).color);'
    'console.log("DONE");'
    '}, 300);'
    '});</script></body>'
)

# 5. default-src fallback and style-src-elem override.
PAGES['/default-block'] = (
    [('Content-Security-Policy', "default-src 'none'; script-src 'nonce-n'; img-src 'self'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''</script>
<link id=ld rel=stylesheet href="/def.css"><p id=p_def>1</p>
<script nonce=n>window.addEventListener('load', function() {
  setTimeout(function() { L('c', C('p_def')); L('spvs', SPVS.join(';')); console.log('DONE'); }, 250);
});</script>'''
)
PAGES['/elem-allow'] = (
    [('Content-Security-Policy', "default-src 'none'; script-src 'nonce-n'; img-src 'self'; style-src 'none'; style-src-elem 'self'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + r'''</script>
<link id=ld rel=stylesheet href="/def.css"><p id=p_def>1</p>
<script nonce=n>window.addEventListener('load', function() {
  setTimeout(function() { L('c', C('p_def')); L('spv', SPVS.length); console.log('DONE'); }, 250);
});</script>'''
)

# 6. Report-Only: direct link, cross-origin redirect, and @import all apply and load, while firing report-only violations.
PAGES['/report-only'] = (
    [('Content-Security-Policy-Report-Only', "style-src 'self'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + r'''</script>
<p id=p_ro>1</p><p id=p_ror>2</p><p id=p_roip>3</p><p id=p_roic>4</p>
<script>window.addEventListener('load', function() {
  var l1 = document.createElement('link'); l1.rel = 'stylesheet'; l1.href = '@B@/ro-blocked.css'; watch(l1, 'l1');
  var l2 = document.createElement('link'); l2.rel = 'stylesheet'; l2.href = '/ro-redir.css'; watch(l2, 'l2');
  var l3 = document.createElement('link'); l3.rel = 'stylesheet'; l3.href = '/ro-imp-parent.css'; watch(l3, 'l3');
  document.head.appendChild(l1);
  document.head.appendChild(l2);
  document.head.appendChild(l3);
  setTimeout(function() {
    L('ro_c', C('p_ro')); L('ro_ev', EV['l1'] || 'none');
    L('ror_c', C('p_ror')); L('ror_ev', EV['l2'] || 'none');
    L('roip_c', C('p_roip')); L('roic_c', C('p_roic')); L('roimp_ev', EV['l3'] || 'none');
    L('spv_count', SPVS.length);
    L('spvs', SPVS.slice().sort().join(';'));
    console.log('DONE');
  }, 500);
});</script>'''
)

# 7. Iframe <style> @import policy isolation across parent/child policy combinations and sandboxed frames.
PAGES['/frame-imp-child-blocked'] = (
    [('Content-Security-Policy', "style-src 'unsafe-inline'; script-src 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<style>@import "@B@/frame-imp-blocked.css"; #fp{color:rgb(1,2,3)}</style>'
    '<p id=fp>1</p><p id=fp_imp>2</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'parent.postMessage({from:"blocked", own:C("fp"), imp:C("fp_imp"), spv:SPVS.length, spvs:SPVS.join(";")}, "*");'
    '}, 350);'
    '});</script>'
)
PAGES['/frame-imp-child-csp'] = (
    [],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<iframe src="/frame-imp-child-blocked"></iframe>'
    '<script>addEventListener("message", function(e) {'
    'L("child_own", e.data.own); L("child_imp", e.data.imp);'
    'L("child_spv", e.data.spv); L("child_spvs", e.data.spvs);'
    'L("parent_spv", SPVS.length); console.log("DONE");'
    '});</script>'
)

PAGES['/frame-imp-child-free'] = (
    [],
    '<!doctype html><meta charset=utf-8>'
    '<style>@import "@B@/frame-imp-free.css"; #fp{color:rgb(2,3,4)}</style>'
    '<p id=fp>1</p><p id=fp_imp>2</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'parent.postMessage({from:"free", imp:getComputedStyle(document.getElementById("fp_imp")).color}, "*");'
    '}, 350);'
    '});</script>'
)
PAGES['/frame-imp-parent-csp'] = (
    [('Content-Security-Policy', "style-src 'unsafe-inline'; script-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + '</script>'
    '<iframe src="/frame-imp-child-free"></iframe>'
    '<script nonce=n>addEventListener("message", function(e) {'
    'L("child_imp", e.data.imp); L("parent_spv", SPVS.length); console.log("DONE");'
    '});</script>'
)

PAGES['/frame-imp-child-sand'] = (
    [],
    '<!doctype html><meta charset=utf-8>'
    '<style>@import "@B@/frame-imp-sand.css";</style>'
    '<p id=fp_imp>2</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'parent.postMessage({from:"sand", imp:getComputedStyle(document.getElementById("fp_imp")).color}, "*");'
    '}, 350);'
    '});</script>'
)
PAGES['/frame-imp-sandbox'] = (
    [('Content-Security-Policy', "style-src 'unsafe-inline'; script-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script nonce=n>' + COMMON_JS + '</script>'
    '<iframe sandbox="allow-scripts" src="@B@/frame-imp-child-sand"></iframe>'
    '<script nonce=n>addEventListener("message", function(e) {'
    'L("child_imp", e.data.imp); L("parent_spv", SPVS.length); console.log("DONE");'
    '});</script>'
)

PAGES['/frame-imp-child-allow'] = (
    [('Content-Security-Policy', "style-src 'self' 'unsafe-inline'; script-src 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<style>@import "/frame-imp-same.css";</style>'
    '<p id=fp_imp>2</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'parent.postMessage({from:"allow", imp:C("fp_imp"), spv:SPVS.length}, "*");'
    '}, 350);'
    '});</script>'
)
PAGES['/frame-imp-child-nopolicy'] = (
    [],
    '<!doctype html><meta charset=utf-8>'
    '<style>@import "/frame-imp-same.css";</style>'
    '<p id=fp_imp>2</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'parent.postMessage({from:"nopolicy", imp:getComputedStyle(document.getElementById("fp_imp")).color}, "*");'
    '}, 350);'
    '});</script>'
)
PAGES['/frame-imp-allow'] = (
    [],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<iframe src="/frame-imp-child-allow"></iframe>'
    '<iframe src="/frame-imp-child-nopolicy"></iframe>'
    '<script>var R = {}; addEventListener("message", function(e) {'
    'R[e.data.from] = e.data;'
    'if (R.allow && R.nopolicy) {'
    '  L("allow_imp", R.allow.imp); L("allow_spv", R.allow.spv);'
    '  L("np_imp", R.nopolicy.imp); L("parent_spv", SPVS.length); console.log("DONE");'
    '}'
    '});</script>'
)

# 8. One-time <link> judgment: nonce removal preserves applied sheets, later nonce alone does not
#    fetch refused links, changing href re-judges, and links before <meta> CSP keep their sheet.
PAGES['/link-nonce-stable'] = (
    [('Content-Security-Policy', "script-src 'unsafe-inline'; style-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<link id=l1 nonce=n rel=stylesheet href="/stable1.css">'
    '<link id=l2 nonce=n rel=stylesheet href="/stable2.css">'
    '<p id=p1>1</p><p id=p2>2</p>'
    '<script>window.addEventListener("load", function() {'
    'L("before1", C("p1")); L("before2", C("p2"));'
    'document.getElementById("l1").removeAttribute("nonce");'
    'document.getElementById("l2").nonce = "";'
    'var s = document.createElement("style"); s.nonce = "n"; s.textContent = "b{color:red}"; document.head.appendChild(s);'
    'document.getElementById("p1").className = "changed";'
    'L("after1", C("p1")); L("after2", C("p2"));'
    'setTimeout(function() {'
    'L("later1", C("p1")); L("later2", C("p2")); L("spv_count", SPVS.length); console.log("DONE");'
    '}, 350);'
    '});</script>'
)

PAGES['/link-refused-stable'] = (
    [('Content-Security-Policy', "script-src 'unsafe-inline'; style-src 'nonce-n'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<link id=lbad rel=stylesheet href="/refused-later.css">'
    '<p id=p_ref>1</p>'
    '<script>window.addEventListener("load", function() {'
    'L("before", C("p_ref"));'
    'var el = document.getElementById("lbad");'
    'el.nonce = "n";'
    'var s = document.createElement("style"); s.nonce = "n"; s.textContent = "b{color:red}"; document.head.appendChild(s);'
    'L("after_nonce", C("p_ref"));'
    'setTimeout(function() {'
    'L("still_refused", C("p_ref"));'
    'L("spv_before_rehref", SPVS.length);'
    'el.href = "/refused-rehref.css";'
    'setTimeout(function() {'
    'L("after_rehref", C("p_ref")); L("spv_final", SPVS.length); console.log("DONE");'
    '}, 350);'
    '}, 350);'
    '});</script>'
)

PAGES['/link-meta-order'] = (
    [],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<link id=l_before rel=stylesheet href="/meta-before.css">'
    '<script>void getComputedStyle(document.documentElement).color;</script>'
    '<meta http-equiv="Content-Security-Policy" content="style-src \'none\'">'
    '<link id=l_after rel=stylesheet href="/meta-after.css">'
    '</head><body><p id=p_mb>1</p><p id=p_ma>2</p>'
    '<script>window.addEventListener("load", function() {'
    'L("before_c", C("p_mb")); L("after_c", C("p_ma"));'
    'setTimeout(function() {'
    'L("later_before_c", C("p_mb")); L("later_after_c", C("p_ma"));'
    'L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE");'
    '}, 350);'
    '});</script></body>'
)

# 9. Alternate stylesheet title filtering and policy-less unchanged behavior.
PAGES['/link-nopolicy'] = (
    [],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<link rel=stylesheet href="/np-sheet.css">'
    '<link rel="alternate stylesheet" href="/alt-notitle.css">'
    '<link rel="alternate stylesheet" title="" href="/alt-emptytitle.css">'
    '<link rel="alternate stylesheet" title="alt1" href="/alt-titled.css">'
    '<p id=p_np>1</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() { L("c", C("p_np")); L("spv", SPVS.length); console.log("DONE"); }, 350);'
    '});</script>'
)

PAGES['/link-alt-csp'] = (
    [('Content-Security-Policy', "style-src 'none'; script-src 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<link rel="alternate stylesheet" href="/alt-csp-notitle.css">'
    '<link rel="alternate stylesheet" title="" href="/alt-csp-empty.css">'
    '<link rel="alternate stylesheet" title="t" href="/alt-csp-titled.css">'
    '<p id=p_alt>1</p>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() { L("c", C("p_alt")); L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE"); }, 350);'
    '});</script>'
)

# 10. Multi-policy redirect hop rules cache separation: two links to the same redirecting URL
#     with distinct effective redirect rules do not share a cached sheet entry.
PAGES['/link-redir-rules'] = (
    [
        ('Content-Security-Policy', "style-src 'nonce-a' 'self' @B@; script-src 'unsafe-inline'"),
        ('Content-Security-Policy', "style-src 'nonce-b' 'self'; script-src 'unsafe-inline'"),
        ('Content-Security-Policy', "style-src 'self' @B@; script-src 'unsafe-inline'"),
    ],
    '<!doctype html><meta charset=utf-8><script>' + COMMON_JS + '</script>'
    '<p id=p_multi>1</p>'
    '<script>window.addEventListener("load", function() {'
    'var lAllow = document.createElement("link"); lAllow.rel = "stylesheet"; lAllow.nonce = "b"; lAllow.href = "/redir-multi.css"; watch(lAllow, "allow");'
    'var lBlock = document.createElement("link"); lBlock.rel = "stylesheet"; lBlock.nonce = "a"; lBlock.href = "/redir-multi.css"; watch(lBlock, "block");'
    'document.head.appendChild(lAllow);'
    'document.head.appendChild(lBlock);'
    'setTimeout(function() {'
    'L("allow_ev", EV["allow"] || "none"); L("block_ev", EV["block"] || "none");'
    'L("c", C("p_multi")); L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE");'
    '}, 500);'
    '});</script>'
)

# 11. Active @import sheets stay applied after a later <meta> CSP is added.
PAGES['/import-meta-keep'] = (
    [],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<style id=st_before>@import "/imp-keep-style.css";</style>'
    '<link id=lk_before rel=stylesheet href="/imp-keep-link.css">'
    '<script>void getComputedStyle(document.documentElement).color;</script>'
    '<meta http-equiv="Content-Security-Policy" content="style-src \'none\'">'
    '</head><body><p id=p_ks>1</p><p id=p_kl>2</p><p id=p_kc>3</p>'
    '<script>'
    'L("after_ks", C("p_ks")); L("after_kc", C("p_kc"));'
    'setTimeout(function() {'
    'L("later_ks", C("p_ks")); L("later_kl", C("p_kl")); L("later_kc", C("p_kc"));'
    'L("spv_count", SPVS.length); L("spvs", SPVS.join(";")); console.log("DONE");'
    '}, 450);'
    '</script></body>'
)

# 12. Adding a permissive <meta> CSP does not drop or re-fetch an already active @import.
PAGES['/import-meta-permit'] = (
    [('Content-Security-Policy', "style-src 'self' 'unsafe-inline'; script-src 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<style id=st_perm>@import "/imp-permit.css";</style>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'L("before", C("p_perm"));'
    'var m = document.createElement("meta");'
    'm.httpEquiv = "Content-Security-Policy";'
    'm.content = "style-src \'self\' \'unsafe-inline\' https:";'
    'document.head.appendChild(m);'
    'var s = document.createElement("style"); s.textContent = "b{color:red}"; document.head.appendChild(s);'
    'L("immediate", C("p_perm"));'
    'setTimeout(function() {'
    'L("later", C("p_perm")); L("spv_count", SPVS.length); console.log("DONE");'
    '}, 450);'
    '}, 100);'
    '});</script></head><body><p id=p_perm>1</p></body>'
)

# 13. Imports added, edited, or re-inserted after a <meta> CSP are judged by the new policy,
#     while untouched prior imports keep applying.
PAGES['/import-meta-after'] = (
    [('Content-Security-Policy', "style-src 'self' 'unsafe-inline'; script-src 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<style id=st_keep>@import "/imp-pre.css";</style>'
    '<style id=st_mut>@import "/imp-mut-before.css";</style>'
    '<style id=st_reins>@import "/imp-reins.css";</style>'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'L("before_pre", C("p_pre")); L("before_mut", C("p_mut")); L("before_reins", C("p_reins"));'
    'var m = document.createElement("meta");'
    'm.httpEquiv = "Content-Security-Policy";'
    'm.content = "style-src \'unsafe-inline\'";'
    'document.head.appendChild(m);'
    'var sNew = document.createElement("style"); sNew.textContent = "@import \\"/imp-post-new.css\\";"; document.head.appendChild(sNew);'
    'document.getElementById("st_mut").textContent = "@import \\"/imp-mut-after.css\\";";'
    'var sRe = document.getElementById("st_reins"); sRe.remove(); document.head.appendChild(sRe);'
    'L("after_pre", C("p_pre"));'
    'setTimeout(function() {'
    'L("later_pre", C("p_pre")); L("later_mut", C("p_mut")); L("later_reins", C("p_reins")); L("later_post", C("p_post"));'
    'L("spv_count", SPVS.length); L("spvs", SPVS.slice().sort().join(";")); console.log("DONE");'
    '}, 450);'
    '}, 100);'
    '});</script></head><body><p id=p_pre>1</p><p id=p_mut>2</p><p id=p_reins>3</p><p id=p_post>4</p></body>'
)

# 14. New or re-inserted <link> elements after a <meta> CSP increases the policy count do not
#     reuse remembered @import entries from prior-policy sheets, while untouched sheets stay applied.
PAGES['/link-policy-count-same'] = (
    [('Content-Security-Policy', "style-src 'self' 'nonce-n'; script-src 'unsafe-inline'")],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<link id=l1 nonce=n rel=stylesheet href="/pshare-imp1.css">'
    '<link id=l2 nonce=n rel=stylesheet href="/pshare-imp2.css">'
    '<link id=l3 nonce=n rel=stylesheet href="/pshare-imp3.css">'
    '<link id=lk nonce=n rel=stylesheet href="/pshare-keep.css">'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'L("b4_1", C("p_ps1")); L("b4_2", C("p_ps2")); L("b4_3", C("p_ps3")); L("b4_k", C("p_pk"));'
    'var m = document.createElement("meta");'
    'm.httpEquiv = "Content-Security-Policy";'
    'm.content = "style-src \'nonce-n\'";'
    'document.head.appendChild(m);'
    'var k1 = document.createElement("link"); k1.rel = "stylesheet"; k1.nonce = "n"; k1.href = "/pshare-imp1.css";'
    'document.getElementById("l1").remove(); document.head.appendChild(k1);'
    'var k2 = document.createElement("link"); k2.rel = "stylesheet"; k2.nonce = "n"; k2.href = "/pshare-imp2b.css";'
    'document.getElementById("l2").remove(); document.head.appendChild(k2);'
    'var x3 = document.getElementById("l3"); x3.remove(); document.head.appendChild(x3);'
    'L("m_1", C("p_ps1")); L("m_2", C("p_ps2")); L("m_3", C("p_ps3")); L("m_k", C("p_pk"));'
    'setTimeout(function() {'
    'L("m2_1", C("p_ps1")); L("m2_2", C("p_ps2")); L("m2_3", C("p_ps3")); L("m2_k", C("p_pk"));'
    'L("spv_count", SPVS.length); L("spvs", SPVS.slice().sort().join(";")); console.log("DONE");'
    '}, 550);'
    '}, 120);'
    '});</script></head><body><p id=p_ps1>1</p><p id=p_ps2>2</p><p id=p_ps3>3</p><p id=p_pk>4</p></body>'
)

# 15. Policy-less pages continue sharing external <link> sheets with a single network request.
PAGES['/link-nopolicy-share'] = (
    [],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<link id=la rel=stylesheet href="/nopol-shared.css">'
    '<script>window.addEventListener("load", function() {'
    'var lb = document.createElement("link"); lb.rel = "stylesheet"; lb.href = "/nopol-shared.css";'
    'document.head.appendChild(lb);'
    'setTimeout(function() { L("c", C("p_nps")); L("spv", SPVS.length); console.log("DONE"); }, 350);'
    '});</script></head><body><p id=p_nps>1</p></body>'
)

# 16. CSSOM edits that preserve @import order and conditions keep active @import sheets after a
#     later <meta> CSP, while edits that change @import order or conditions discard and re-judge.
PAGES['/import-cssom-keep'] = (
    [],
    '<!doctype html><meta charset=utf-8><head><script>' + COMMON_JS + '</script>'
    '<style id=st_ins>@import "/ed-ins-style.css"; i{}</style>'
    '<link id=lk_ins rel=stylesheet href="/ed-ins-link.css">'
    '<style id=st_del>@import "/ed-del-keep.css"; i{}</style>'
    '<style id=st_delimp>@import "/ed-del-drop.css"; @import "/ed-del-recheck.css"; i{}</style>'
    '<style id=st_med>@import "/ed-med-recheck.css"; i{}</style>'
    '<link id=lk_med rel=stylesheet href="/ed-med-link.css">'
    '<script>window.addEventListener("load", function() {'
    'setTimeout(function() {'
    'L("b4_ins", C("p_eis")); L("b4_ins2", C("p_eil")); L("b4_del", C("p_edk"));'
    'L("b4_delimp", C("p_edr")); L("b4_med", C("p_emr")); L("b4_med2", C("p_eml"));'
    'var m = document.createElement("meta");'
    'm.httpEquiv = "Content-Security-Policy";'
    'm.content = "style-src \'none\'";'
    'document.head.appendChild(m);'
    'document.getElementById("st_ins").sheet.insertRule("#p_new1{color:rgb(1,2,3)}", 1);'
    'document.getElementById("lk_ins").sheet.insertRule("#p_new2{color:rgb(4,5,6)}", 1);'
    'document.getElementById("st_del").sheet.deleteRule(1);'
    'document.getElementById("st_delimp").sheet.deleteRule(0);'
    'document.getElementById("st_med").sheet.cssRules[0].media.mediaText = "screen";'
    'document.getElementById("lk_med").sheet.cssRules[0].media.mediaText = "screen";'
    'L("m_ins", C("p_eis")); L("m_ins2", C("p_eil")); L("m_del", C("p_edk"));'
    'setTimeout(function() {'
    'L("m2_ins", C("p_eis")); L("m2_ins2", C("p_eil")); L("m2_del", C("p_edk"));'
    'L("m2_new1", C("p_new1")); L("m2_new2", C("p_new2"));'
    'L("m2_delimp", C("p_edr")); L("m2_med", C("p_emr")); L("m2_med2", C("p_eml"));'
    'L("spv_count", SPVS.length); L("spvs", SPVS.slice().sort().join(";")); console.log("DONE");'
    '}, 550);'
    '}, 120);'
    '});</script></head><body>'
    '<p id=p_eis>1</p><p id=p_eil>2</p><p id=p_edk>3</p><p id=p_edd>4</p>'
    '<p id=p_edr>5</p><p id=p_emr>6</p><p id=p_eml>7</p><p id=p_new1>8</p><p id=p_new2>9</p>'
    '</body>'
)


def make_handler(origin_name):
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def reply(self, code, ctype, body, extra=()):
            self.send_response(code)
            self.send_header('Content-Type', ctype)
            self.send_header('Cache-Control', 'no-store')
            for k, v in extra:
                self.send_header(k, v)
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            split = urllib.parse.urlsplit(self.path)
            path = split.path
            hits[(origin_name, path)] += 1
            if origin_name == 'A':
                if path == '/redir-nonce.css':
                    self.reply(302, 'text/plain', b'', [('Location', ports['B'] + '/b-nonce-redir.css')])
                    return
                if path == '/redir-cross.css':
                    self.reply(302, 'text/plain', b'', [('Location', ports['B'] + '/b-redir.css')])
                    return
                if path == '/redir-imp.css':
                    self.reply(302, 'text/plain', b'', [('Location', ports['B'] + '/b-imp-redir.css')])
                    return
                if path == '/scan-redir.css':
                    self.reply(302, 'text/plain', b'', [('Location', ports['B'] + '/scan-redir-target.css')])
                    return
                if path == '/ro-redir.css':
                    self.reply(302, 'text/plain', b'', [('Location', ports['B'] + '/ro-redir-target.css')])
                    return
                if path == '/redir-multi.css':
                    self.reply(302, 'text/plain', b'', [('Location', ports['B'] + '/b-multi-target.css')])
                    return
                if path in PAGES:
                    hdrs, text = PAGES[path]
                    hdrs = [(k, v.replace('@B@', ports['B'])) for k, v in hdrs]
                    text = text.replace('@B_PLACEHOLDER@', ports['B']).replace('@B@', ports['B'])
                    self.reply(200, 'text/html; charset=utf-8', text.encode('utf-8'), hdrs)
                    return
            elif path == '/frame-imp-child-sand':
                hdrs, text = PAGES[path]
                text = text.replace('@B_PLACEHOLDER@', ports['B']).replace('@B@', ports['B'])
                self.reply(200, 'text/html; charset=utf-8', text.encode('utf-8'), hdrs)
                return
            if path in CSS_BODIES:
                text = CSS_BODIES[path].replace('@B@', ports['B']).replace('@A@', ports['A'])
                self.reply(200, 'text/css; charset=utf-8', text.encode('utf-8'))
                return
            self.reply(404, 'text/plain', b'')
    return Handler


servers = {}
for origin_name in ('A', 'B'):
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), make_handler(origin_name))
    srv.daemon_threads = True
    servers[origin_name] = srv
    ports[origin_name] = 'http://127.0.0.1:%d' % srv.server_address[1]
    threading.Thread(target=srv.serve_forever, daemon=True).start()

failures = []
passed = 0

def check_eq(label, actual, want):
    global passed
    if actual == want:
        passed += 1
    else:
        failures.append('%s: got=%r want=%r' % (label, actual, want))

def run_page(path, expect, async_mode=True):
    cmd = [browser, '--run']
    if async_mode:
        cmd.append('--async')
    cmd.extend(['--settle-ms=2500', ports['A'] + path])
    res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    out = res.stdout.decode('utf-8', 'replace')
    tag = path.lstrip('/') + ('-async' if async_mode else '-sync')
    with open(os.path.join(work, tag + '.out'), 'w', encoding='utf-8') as fh:
        fh.write(out)
    got = {}
    done = False
    for line in out.splitlines():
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
        check_eq(tag + ' ' + k, got.get(k), want)

run_page('/nonce', {
    'ok_color': 'rgb(1, 2, 3)',
    'nredir_color': 'rgb(8, 9, 10)',
    'dup_color': 'rgb(0, 0, 0)',
    'alt_color': 'rgb(0, 0, 0)',
    'st_own_color': 'rgb(14, 15, 16)',
    'st_imp_color': 'rgb(0, 0, 0)',
    'dup1_has_sheet': 'true',
    'dup1_rules': 'err:SecurityError',
    'd1_ev': 'E',
    'd2_ev': 'E',
    'da_ev': 'E',
    'dp_ev': 'E',
    'dok_ev': 'L',
    'dnr_ev': 'L',
    'd1_sheet': 'true',
    'spv_dup_parse': '2',
    'spv_dup_dyn': '2',
    'spv_alt_parse': '1',
    'spv_alt_dyn': '1',
    'spv_pre_parse': '1',
    'spv_pre_dyn': '1',
    'spv_st_imp': '1',
    'spv_before_err_d1': 'true',
    'spv_total': '9',
}, async_mode=True)

# Verify refused URLs were NEVER requested from the servers.
check_eq('hits A /dup.css', hits[('A', '/dup.css')], 0)
check_eq('hits A /alt.css', hits[('A', '/alt.css')], 0)
check_eq('hits A /pre.css', hits[('A', '/pre.css')], 0)
check_eq('hits B /b-st-imp.css', hits[('B', '/b-st-imp.css')], 0)

# Test /self in both async (loader) and sync (blocking) modes.
for mode in (True, False):
    run_page('/self', {
        'self_c': 'rgb(5, 6, 7)', 'self_ev': 'L',
        'other_c': 'rgb(0, 0, 0)', 'other_ev': 'E',
        'redir_c': 'rgb(0, 0, 0)', 'redir_ev': 'E',
        'redir_sheet': 'nonnull', 'redir_rules': 'SecurityError',
        'data_c': 'rgb(0, 0, 0)', 'data_ev': 'E',
        'blob_c': 'rgb(0, 0, 0)', 'blob_ev': 'E',
        'imp_parent_c': 'rgb(12, 13, 14)', 'imp_child_c': 'rgb(0, 0, 0)', 'imp_ev': 'E',
        'impr_parent_c': 'rgb(13, 14, 15)', 'impr_child_c': 'rgb(0, 0, 0)', 'impr_ev': 'E',
        'spv_count': '6',
        'spvs': (
            'style-src-elem|@A@/redir-cross.css|#document|enforce;'
            'style-src-elem|@A@/redir-imp.css|#document|enforce;'
            'style-src-elem|@B@/b-imp.css|#document|enforce;'
            'style-src-elem|@B@/b-only.css|#document|enforce;'
            'style-src-elem|blob|#document|enforce;'
            'style-src-elem|data|#document|enforce'
        ),
    }, async_mode=mode)

check_eq('hits B /b-only.css', hits[('B', '/b-only.css')], 0)
check_eq('hits B /b-redir.css', hits[('B', '/b-redir.css')], 0)
check_eq('hits B /b-imp.css', hits[('B', '/b-imp.css')], 0)
check_eq('hits B /b-imp-redir.css', hits[('B', '/b-imp-redir.css')], 0)

run_page('/iso-a', {
    'parent_c': 'rgb(20, 21, 22)',
    'frame': 'rgb(0, 0, 0)|E|1',
}, async_mode=True)

run_page('/iso-b', {
    'parent_c': 'rgb(0, 0, 0)',
    'frame': 'rgb(23, 24, 25)|L',
    'parent_spv': '1',
}, async_mode=True)

run_page('/scan', {
    'sb': 'rgb(0, 0, 0)',
    'srt': 'rgb(0, 0, 0)',
}, async_mode=True)
check_eq('hits B /scan-blocked.css', hits[('B', '/scan-blocked.css')], 0)
check_eq('hits B /scan-pre-blocked.css', hits[('B', '/scan-pre-blocked.css')], 0)
check_eq('hits B /scan-font.woff2', hits[('B', '/scan-font.woff2')], 0)
check_eq('hits B /scan-redir-target.css', hits[('B', '/scan-redir-target.css')], 0)

run_page('/default-block', {
    'c': 'rgb(0, 0, 0)',
    'spvs': 'style-src-elem|@A@/def.css|#document|enforce',
}, async_mode=True)
check_eq('hits A /def.css before allow', hits[('A', '/def.css')], 0)

run_page('/elem-allow', {
    'c': 'rgb(52, 53, 54)',
    'spv': '0',
}, async_mode=True)

run_page('/report-only', {
    'ro_c': 'rgb(40, 41, 42)', 'ro_ev': 'L',
    'ror_c': 'rgb(43, 44, 45)', 'ror_ev': 'L',
    'roip_c': 'rgb(46, 47, 48)', 'roic_c': 'rgb(49, 50, 51)', 'roimp_ev': 'L',
    'spv_count': '3',
    'spvs': (
        'style-src-elem|@A@/ro-redir.css|#document|report;'
        'style-src-elem|@B@/ro-blocked.css|#document|report;'
        'style-src-elem|@B@/ro-imp-child.css|#document|report'
    ),
}, async_mode=True)

run_page('/frame-imp-child-csp', {
    'child_own': 'rgb(1, 2, 3)',
    'child_imp': 'rgb(0, 0, 0)',
    'child_spv': '1',
    'child_spvs': 'style-src-elem|@B@/frame-imp-blocked.css|#document|enforce',
    'parent_spv': '0',
}, async_mode=True)
check_eq('hits B /frame-imp-blocked.css', hits[('B', '/frame-imp-blocked.css')], 0)

run_page('/frame-imp-parent-csp', {
    'child_imp': 'rgb(61, 62, 63)',
    'parent_spv': '0',
}, async_mode=True)

run_page('/frame-imp-sandbox', {
    'child_imp': 'rgb(62, 63, 64)',
    'parent_spv': '0',
}, async_mode=True)

run_page('/frame-imp-allow', {
    'allow_imp': 'rgb(64, 65, 66)',
    'allow_spv': '0',
    'np_imp': 'rgb(64, 65, 66)',
    'parent_spv': '0',
}, async_mode=True)

run_page('/link-nonce-stable', {
    'before1': 'rgb(70, 71, 72)',
    'before2': 'rgb(71, 72, 73)',
    'after1': 'rgb(70, 71, 72)',
    'after2': 'rgb(71, 72, 73)',
    'later1': 'rgb(70, 71, 72)',
    'later2': 'rgb(71, 72, 73)',
    'spv_count': '0',
}, async_mode=True)

run_page('/link-refused-stable', {
    'before': 'rgb(0, 0, 0)',
    'after_nonce': 'rgb(0, 0, 0)',
    'still_refused': 'rgb(0, 0, 0)',
    'spv_before_rehref': '1',
    'after_rehref': 'rgb(73, 74, 75)',
    'spv_final': '1',
}, async_mode=True)
check_eq('hits A /refused-later.css', hits[('A', '/refused-later.css')], 0)
check_eq('hits A /refused-rehref.css', hits[('A', '/refused-rehref.css')], 1)

run_page('/link-meta-order', {
    'before_c': 'rgb(76, 77, 78)',
    'after_c': 'rgb(0, 0, 0)',
    'later_before_c': 'rgb(76, 77, 78)',
    'later_after_c': 'rgb(0, 0, 0)',
    'spv_count': '1',
    'spvs': 'style-src-elem|@A@/meta-after.css|#document|enforce',
}, async_mode=True)
check_eq('hits A /meta-after.css', hits[('A', '/meta-after.css')], 0)

run_page('/link-nopolicy', {
    'c': 'rgb(80, 81, 82)',
    'spv': '0',
}, async_mode=True)
check_eq('hits A /alt-notitle.css', hits[('A', '/alt-notitle.css')], 0)
check_eq('hits A /alt-emptytitle.css', hits[('A', '/alt-emptytitle.css')], 0)
check_eq('hits A /alt-titled.css', hits[('A', '/alt-titled.css')] >= 1, True)

run_page('/link-alt-csp', {
    'c': 'rgb(0, 0, 0)',
    'spv_count': '1',
    'spvs': 'style-src-elem|@A@/alt-csp-titled.css|#document|enforce',
}, async_mode=True)
check_eq('hits A /alt-csp-notitle.css', hits[('A', '/alt-csp-notitle.css')], 0)
check_eq('hits A /alt-csp-empty.css', hits[('A', '/alt-csp-empty.css')], 0)
check_eq('hits A /alt-csp-titled.css', hits[('A', '/alt-csp-titled.css')], 0)

run_page('/link-redir-rules', {
    'allow_ev': 'L',
    'block_ev': 'E',
    'c': 'rgb(90, 91, 92)',
    'spv_count': '1',
    'spvs': 'style-src-elem|@A@/redir-multi.css|#document|enforce',
}, async_mode=True)

run_page('/import-meta-keep', {
    'after_ks': 'rgb(255, 0, 0)',
    'after_kc': 'rgb(255, 0, 0)',
    'later_ks': 'rgb(255, 0, 0)',
    'later_kl': 'rgb(10, 20, 30)',
    'later_kc': 'rgb(255, 0, 0)',
    'spv_count': '0',
    'spvs': '',
}, async_mode=True)
check_eq('hits A /imp-keep-style.css', hits[('A', '/imp-keep-style.css')], 1)
check_eq('hits A /imp-keep-child.css', hits[('A', '/imp-keep-child.css')], 1)

run_page('/import-meta-permit', {
    'before': 'rgb(255, 0, 0)',
    'immediate': 'rgb(255, 0, 0)',
    'later': 'rgb(255, 0, 0)',
    'spv_count': '0',
}, async_mode=True)
check_eq('hits A /imp-permit.css', hits[('A', '/imp-permit.css')], 1)

run_page('/import-meta-after', {
    'before_pre': 'rgb(255, 0, 0)',
    'before_mut': 'rgb(20, 30, 40)',
    'before_reins': 'rgb(30, 40, 50)',
    'after_pre': 'rgb(255, 0, 0)',
    'later_pre': 'rgb(255, 0, 0)',
    'later_mut': 'rgb(0, 0, 0)',
    'later_reins': 'rgb(0, 0, 0)',
    'later_post': 'rgb(0, 0, 0)',
    'spv_count': '3',
    'spvs': (
        'style-src-elem|@A@/imp-mut-after.css|#document|enforce;'
        'style-src-elem|@A@/imp-post-new.css|#document|enforce;'
        'style-src-elem|@A@/imp-reins.css|#document|enforce'
    ),
}, async_mode=True)
check_eq('hits A /imp-pre.css', hits[('A', '/imp-pre.css')], 1)
check_eq('hits A /imp-reins.css', hits[('A', '/imp-reins.css')], 1)
check_eq('hits A /imp-mut-after.css', hits[('A', '/imp-mut-after.css')], 0)
check_eq('hits A /imp-post-new.css', hits[('A', '/imp-post-new.css')], 0)

run_page('/link-policy-count-same', {
    'b4_1': 'rgb(255, 0, 0)',
    'b4_2': 'rgb(255, 0, 0)',
    'b4_3': 'rgb(255, 0, 0)',
    'b4_k': 'rgb(10, 20, 30)',
    'm_1': 'rgb(0, 0, 0)',
    'm_2': 'rgb(0, 0, 0)',
    'm_3': 'rgb(0, 0, 0)',
    'm_k': 'rgb(10, 20, 30)',
    'm2_1': 'rgb(0, 0, 0)',
    'm2_2': 'rgb(0, 0, 0)',
    'm2_3': 'rgb(0, 0, 0)',
    'm2_k': 'rgb(10, 20, 30)',
    'spv_count': '3',
    'spvs': (
        'style-src-elem|@A@/pshare-child1.css|#document|enforce;'
        'style-src-elem|@A@/pshare-child2.css|#document|enforce;'
        'style-src-elem|@A@/pshare-child3.css|#document|enforce'
    ),
}, async_mode=True)
check_eq('hits A /pshare-child1.css', hits[('A', '/pshare-child1.css')], 1)
check_eq('hits A /pshare-child2.css', hits[('A', '/pshare-child2.css')], 1)
check_eq('hits A /pshare-child3.css', hits[('A', '/pshare-child3.css')], 1)
check_eq('hits A /pshare-keep-child.css', hits[('A', '/pshare-keep-child.css')], 1)

run_page('/link-nopolicy-share', {
    'c': 'rgb(15, 25, 35)',
    'spv': '0',
}, async_mode=True)
check_eq('hits A /nopol-shared.css', hits[('A', '/nopol-shared.css')], 1)

run_page('/import-cssom-keep', {
    'b4_ins': 'rgb(255, 0, 0)',
    'b4_ins2': 'rgb(255, 0, 0)',
    'b4_del': 'rgb(255, 0, 0)',
    'b4_delimp': 'rgb(255, 0, 0)',
    'b4_med': 'rgb(255, 0, 0)',
    'b4_med2': 'rgb(255, 0, 0)',
    'm_ins': 'rgb(255, 0, 0)',
    'm_ins2': 'rgb(255, 0, 0)',
    'm_del': 'rgb(255, 0, 0)',
    'm2_ins': 'rgb(255, 0, 0)',
    'm2_ins2': 'rgb(255, 0, 0)',
    'm2_del': 'rgb(255, 0, 0)',
    'm2_new1': 'rgb(1, 2, 3)',
    'm2_new2': 'rgb(4, 5, 6)',
    'm2_delimp': 'rgb(0, 0, 0)',
    'm2_med': 'rgb(0, 0, 0)',
    'm2_med2': 'rgb(0, 0, 0)',
    'spv_count': '3',
    'spvs': (
        'style-src-elem|@A@/ed-del-recheck.css|#document|enforce;'
        'style-src-elem|@A@/ed-med-link-child.css|#document|enforce;'
        'style-src-elem|@A@/ed-med-recheck.css|#document|enforce'
    ),
}, async_mode=True)
check_eq('hits A /ed-ins-style.css', hits[('A', '/ed-ins-style.css')], 1)
check_eq('hits A /ed-ins-link-child.css', hits[('A', '/ed-ins-link-child.css')], 1)
check_eq('hits A /ed-del-keep.css', hits[('A', '/ed-del-keep.css')], 1)
check_eq('hits A /ed-del-recheck.css', hits[('A', '/ed-del-recheck.css')], 1)
check_eq('hits A /ed-med-recheck.css', hits[('A', '/ed-med-recheck.css')], 1)
check_eq('hits A /ed-med-link-child.css', hits[('A', '/ed-med-link-child.css')], 1)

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
