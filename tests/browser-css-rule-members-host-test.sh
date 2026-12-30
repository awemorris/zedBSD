#!/bin/sh
# The rule objects of a style sheet: @keyframes, @page, @position-try,
# @container and the rule list.  The expected lines are what a current
# Chromium prints.
# Last line: browser-css-rule-members-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-rule-members-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-rule-members-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-rule-members.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><title>t</title><style id=s>
@keyframes grow { from { left: 0px; } 50% { left: 10px; } to { left: 100px; } }
@page :first { margin: 1cm; size: a4; }
@page { margin-top: 2cm; @top-left { content: "x"; } }
@position-try --below { top: 10px; }
@counter-style dots { system: cyclic; symbols: "*" "+"; suffix: " "; range: 1 5; }
@view-transition { navigation: auto; types: slide, back; }
@container card (min-width: 100px) { p { color: red; } }
@font-face { font-family: F; src: url(x.woff2); }
p { color: red; }
</style><div id=d style="position:absolute;animation:grow 1s linear -.5s paused">x</div><script>
'use strict';
function T(n,f){let r;try{r=f();r=JSON.stringify(r)}catch(e){r='THROW '+e.name+': '+e.message}console.log('R '+n+' = '+r)}
const R=document.getElementById('s').sheet.cssRules,[K,P1,P2,PT,CS,VT,CT,FF,ST]=R;
const left=()=>getComputedStyle(d).left;
const des=(o,k)=>{const x=Object.getOwnPropertyDescriptor(o,k);return x?[typeof x.get,typeof x.set,typeof x.value,x.enumerable,x.configurable]:null};
T('kf length',()=>[K.length,K[0].keyText,K[2].keyText,K[3]===undefined,K[1]===K.cssRules[1]]);
T('kf iterate',()=>[...K].map(k=>k.cssText));
T('kf text',()=>K.cssText);
T('kf for in',()=>{const a=[];for(const k in K)a.push(k);return a.slice(0,8)});
T('kf members',()=>['name','cssRules','length','appendRule','deleteRule','findRule'].map(k=>des(CSSKeyframesRule.prototype,k)));
T('kf iterator',()=>CSSKeyframesRule.prototype[Symbol.iterator]===Array.prototype.values);
T('left before',left);
T('kf find',()=>[K.findRule('from')===K[0],K.findRule('0%')===K[0],K.findRule('50%')===K[1],K.findRule('50')===null,K.findRule('100%')===K[2],K.findRule('TO')===K[2],K.findRule('')]);
T('kf append',()=>{const r=K.appendRule('20%, 75% { left: 50px; color: red !important; }');return [r===undefined,K.length,K[3].keyText,K[3].cssText,K[3].parentRule===K]});
T('left same',left);
T('kf append bad',()=>{K.appendRule('bad { left: 1px }');return K.length});
T('kf append two',()=>{K.appendRule('30% { left: 1px } 40% { left: 2px }');return K.length});
T('kf append empty',()=>{K.appendRule('');return K.length});
T('kf append out',()=>{K.appendRule('120% { left: 1px }');return K.length});
T('kf append none',()=>K.appendRule());
T('kf find list',()=>[K.findRule('20%,75%')===K[3],K.findRule('75%, 20%')===null,K.findRule('20%')===null]);
T('kf append 50',()=>{K.appendRule('50% { left: 70px }');return [K.length,left(),K.findRule('50%')===K[4]]});
T('kf delete',()=>{K.deleteRule('50%');return [K.length,left()]});
T('kf delete none',()=>{K.deleteRule('33%');return K.length});
T('kf delete all',()=>{K.deleteRule('50%');return [K.length,left()]});
T('kf name',()=>{K.name='other';return [K.name,left(),K.cssText.split('{')[0]]});
T('kf name back',()=>{K.name='grow';return [K.name,left()]});
T('kf name odd',()=>{K.name='a b';const r=[K.name,K.cssText.split('{')[0]];K.name='none';r.push(K.cssText.split('{')[0]);K.name='grow';return r});
T('kf keyText',()=>{const k=K[0];k.keyText='10%';const r=[k.keyText,k.cssText];k.keyText='from, 25%';r.push(k.keyText);return r});
T('kf keyText bad',()=>{K[0].keyText='x'});
T('kf keyText bad after',()=>K[0].keyText);
T('kf keyText out',()=>{K[0].keyText='-1%'});
T('kf style',()=>{K[0].style='left: 33px';return [K[0].cssText,typeof K[0].style]});
T('kf style important',()=>{K[0].style.setProperty('left','44px','important');return K[0].cssText});
T('kf style live',()=>{K[0].style.left='20px';K[0].keyText='0%';return [K[0].cssText,left()]});
T('page style',()=>{P1.style='margin: 2cm';return P1.cssText});
T('page selector',()=>{P1.selectorText=':left';const r=[P1.selectorText,P1.cssText];P1.selectorText='big:right';r.push(P1.selectorText);P1.selectorText='::x';r.push(P1.selectorText);P1.selectorText='';r.push(P1.selectorText,P1.cssText);return r});
T('page rest',()=>[P2.cssText,P2.cssRules.length,P2.cssRules[0].name]);
T('margin type',()=>[CSSRule.MARGIN_RULE,P2.cssRules[0].type,P2.cssRules[0].MARGIN_RULE,Object.keys(CSSRule)]);
T('try style',()=>{PT.style='top: 5px; color: red; width: 3px';return [PT.name,PT.cssText]});
const mk=t=>{const s=new CSSStyleSheet;s.replaceSync(t);return s.cssRules};
T('ct conditions',()=>[CT.conditions.map(c=>[c.name,c.query,Object.getPrototypeOf(c)===Object.prototype,Object.isFrozen(c)]),Object.isFrozen(CT.conditions),CT.conditions===CT.conditions]);
T('ct many',()=>{const r=mk('@container a (width > 1px), (height > 2px), b { }');return r.length?[r[0].conditions,r[0].containerName,r[0].containerQuery,r[0].conditionText]:0});
T('list item',()=>[des(CSSRuleList.prototype,'item'),des(CSSRuleList.prototype,'length'),R.item(0)===K,R.item(99),R.item===CSSRuleList.prototype.item,CSSRuleList.prototype.item.length]);
T('list illegal',()=>CSSRuleList.prototype.item.call({},0));
T('list no arg',()=>R.item());
T('list iterator',()=>CSSRuleList.prototype[Symbol.iterator]===Array.prototype.values);
T('style own setter',()=>{ST.style='color: blue';return ST.cssText});
T('ff style',()=>{FF.style='font-family: G';return FF.cssText});
T('illegal kf',()=>CSSKeyframesRule.prototype.appendRule.call({},'0%{}'));
T('illegal get',()=>Object.getOwnPropertyDescriptor(CSSKeyframeRule.prototype,'keyText').get.call({}));
T('illegal set',()=>Object.getOwnPropertyDescriptor(CSSPageRule.prototype,'style').set.call({},'x'));
T('type',()=>[K.type,K[0].type,PT.type,VT.type,CS.type,CT.type]);
console.log('R END');
</script>
HTML

cat > "$work/expected" <<'TEXT'
R kf length = [3,"0%","100%",true,true]
R kf iterate = ["0% { left: 0px; }","50% { left: 10px; }","100% { left: 100px; }"]
R kf text = "@keyframes grow { \n  0% { left: 0px; }\n  50% { left: 10px; }\n  100% { left: 100px; }\n}"
R kf for in = ["0","1","2","name","cssRules","appendRule","deleteRule","findRule"]
R kf members = [["function","function","undefined",true,true],["function","undefined","undefined",true,true],["function","undefined","undefined",true,true],["undefined","undefined","function",true,true],["undefined","undefined","function",true,true],["undefined","undefined","function",true,true]]
R kf iterator = true
R left before = "10px"
R kf find = [true,true,true,true,true,true,null]
R kf append = [true,4,"20%, 75%","20%, 75% { left: 50px; }",true]
R left same = "10px"
R kf append bad = 4
R kf append two = 4
R kf append empty = 4
R kf append out = 4
R kf append none = THROW TypeError: Failed to execute 'appendRule' on 'CSSKeyframesRule': 1 argument required, but only 0 present.
R kf find list = [true,true,true]
R kf append 50 = [5,"70px",true]
R kf delete = [4,"10px"]
R kf delete none = 4
R kf delete all = [3,"50px"]
R kf name = ["other","8px","@keyframes other "]
R kf name back = ["grow","50px"]
R kf name odd = ["a b","@keyframes a\\ b ","@keyframes none "]
R kf keyText = ["10%","10% { left: 0px; }","0%, 25%"]
R kf keyText bad = THROW SyntaxError: Failed to set the 'keyText' property on 'CSSKeyframeRule': The key 'x' is invalid and cannot be parsed
R kf keyText bad after = "0%, 25%"
R kf keyText out = THROW SyntaxError: Failed to set the 'keyText' property on 'CSSKeyframeRule': The key '-1%' is invalid and cannot be parsed
R kf style = ["0%, 25% { left: 33px; }","object"]
R kf style important = "0%, 25% { left: 44px !important; }"
R kf style live = ["0% { left: 20px; }","50px"]
R page style = "@page :first { margin: 2cm; }"
R page selector = [":left","@page :left { margin: 2cm; }","big:right","big:right","","@page { margin: 2cm; }"]
R page rest = ["@page { margin-top: 2cm; @top-left { content: \"x\"; } }",1,"top-left"]
R margin type = [9,9,9,["STYLE_RULE","CHARSET_RULE","IMPORT_RULE","MEDIA_RULE","FONT_FACE_RULE","PAGE_RULE","MARGIN_RULE","NAMESPACE_RULE","KEYFRAMES_RULE","KEYFRAME_RULE","COUNTER_STYLE_RULE","FONT_FEATURE_VALUES_RULE","SUPPORTS_RULE"]]
R try style = ["--below","@position-try --below { top: 5px; width: 3px; }"]
R ct conditions = [[["card","(min-width: 100px)",true,false]],true,true]
R ct many = [[{"name":"a","query":"(width > 1px)"},{"name":"","query":"(height > 2px)"},{"name":"b","query":""}],"","","a (width > 1px), (height > 2px), b"]
R list item = [["undefined","undefined","function",true,true],["function","undefined","undefined",true,true],true,null,true,1]
R list illegal = THROW TypeError: Illegal invocation
R list no arg = THROW TypeError: Failed to execute 'item' on 'CSSRuleList': 1 argument required, but only 0 present.
R list iterator = true
R style own setter = "p { color: blue; }"
R ff style = THROW TypeError: Cannot set property style of #<CSSFontFaceRule> which has only a getter
R illegal kf = THROW TypeError: Illegal invocation
R illegal get = THROW TypeError: Illegal invocation
R illegal set = THROW TypeError: Illegal invocation
R type = [7,8,0,0,11,0]
R END
TEXT

timeout 60 "$browser" --render --settle-ms=800 --output="$work/page.ppm" --width=400 --height=300 "$work/page.html" 2>&1 |
	sed -n 's/^console: \(R .*\)$/\1/p' > "$work/got"
if diff "$work/expected" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
