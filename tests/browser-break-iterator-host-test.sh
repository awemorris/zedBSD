#!/bin/sh
# Intl.v8BreakIterator: the boundaries of characters, words, sentences and
# lines, and the shape pages test for.  The expected lines are what a
# current Chromium prints.
# Last line: browser-break-iterator-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-break-iterator-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-break-iterator-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-break-iterator}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><title>t</title><script>
'use strict';
const V=Intl.v8BreakIterator;
function T(n,f){let r;try{r=JSON.stringify(f())}catch(e){r='THROW '+e.name}console.log('R '+n+' = '+r)}
function B(type,s){const b=new V('en',{type:type});b.adoptText(s);const a=[];for(let p=b.first();p!==-1;p=b.next())a.push(p+b.breakType().slice(0,3));return a.join(' ')}
const LINES=['The quick brown fox.','Hi, 3.5 cats.  Ok?\nNext','a\r\nb\n\nc','one-two (three) "four" $5.00 10% a/b','日本語の文章、です。「はい」と言った。','テキスト',
  'Hello 日本 world','한국어 단어','https://example.com/a?b=1','soft\u00adhyphen no\u00a0break zero\u200bwidth','👍🏽 x 🇯🇵🇺🇸 e\u0301a','tab\tx','a\u2028b',' lead',''];
LINES.forEach((s,i)=>T('line '+i,()=>B('line',s)));
['abc 12 a1 1a 3.5','foo_bar, x!','한국 x',''].forEach((s,i)=>T('word '+i,()=>B('word',s)));
['One. Two','One? Two!\nThree\n'].forEach((s,i)=>T('sentence '+i,()=>B('sentence',s)));
T('character',()=>B('character','e\u0301a👍🏽'));
T('kana',()=>{const b=new V('ja');b.adoptText('テキストを');return [b.next(),b.breakType(),b.next(),b.current()]});
T('shape',()=>[V.name,V.length,Object.keys(Intl).length,Object.prototype.toString.call(new V()),Object.getOwnPropertyNames(V),Object.getOwnPropertyNames(V.prototype).sort()]);
T('getter',()=>{const d=Object.getOwnPropertyDescriptor(V.prototype,'next'),b=new V();return [typeof d.get,d.enumerable,d.configurable,b.next===b.next,b.adoptText.length,b.next.length]});
T('detached',()=>{const b=new V('en'),n=b.next,f=b.first;b.adoptText('x y');return [n(),n(),f(),n.call(null)]});
T('end',()=>{const b=new V('en');b.adoptText('abc');return [b.next(),b.next(),b.next(),b.current(),b.first()]});
T('no text',()=>{const b=new V('en');return [b.current(),b.next(),b.breakType()]});
T('no new',()=>V('ja') instanceof V);
T('resolved',()=>[new V('ja').resolvedOptions(),new V('en',{type:'line'}).resolvedOptions()]);
T('bad type',()=>new V('en',{type:'x'}));
T('null options',()=>new V('en',null));
T('illegal',()=>V.prototype.first);
T('supported',()=>V.supportedLocalesOf(['en','ja-JP']));
console.log('R END');
</script>
HTML

cat > "$work/expected" <<'TEXT'
R line 0 = "0non 4non 10non 16non 20non"
R line 1 = "0non 4non 8non 15non 19num 23non"
R line 2 = "0non 3num 5num 6num 7non"
R line 3 = "0non 4non 8non 16non 23non 29non 33non 35non 36non"
R line 4 = "0non 1non 2non 3non 4non 5non 7non 8non 10non 12non 14non 15non 16non 17non 19non"
R line 5 = "0non 1non 2non 3non 4non"
R line 6 = "0non 6non 7non 9non 14non"
R line 7 = "0non 1non 2non 4non 5non 6non"
R line 8 = "0non 8non 20non 22non 25non"
R line 9 = "0non 5non 12non 21non 26non 31non"
R line 10 = "0non 5non 7non 11non 16non 19non"
R line 11 = "0non 4non 5non"
R line 12 = "0non 2num 3non"
R line 13 = "0non 1non 5non"
R line 14 = "0non"
R word 0 = "0non 3let 4non 6num 7non 9num 10non 12let 13non 16num"
R word 1 = "0non 7let 8non 9non 10let 11non"
R word 2 = "0non 2let 3non 4let"
R word 3 = "0non"
R sentence 0 = "0non 5non 8num"
R sentence 1 = "0non 5non 10non 16num"
R character = "0non 2non 3non 7non"
R kana = [4,"ideo",5,5]
R shape = ["v8BreakIterator",0,0,"[object Object]",["length","name","prototype","supportedLocalesOf"],["adoptText","breakType","constructor","current","first","next","resolvedOptions"]]
R getter = ["function",false,true,true,1,0]
R detached = [1,2,0,1]
R end = [3,-1,-1,3,0]
R no text = [0,-1,"none"]
R no new = true
R resolved = [{"locale":"ja","type":"word"},{"locale":"en","type":"line"}]
R bad type = THROW RangeError
R null options = THROW TypeError
R illegal = THROW TypeError
R supported = ["en","ja-JP"]
R END
TEXT

timeout 60 "$browser" --render --settle-ms=800 --output="$work/page.ppm" --width=400 --height=300 "$work/page.html" 2>&1 |
	sed -n 's/^console: \(R .*\)$/\1/p' > "$work/got"
if ! diff "$work/expected" "$work/got"; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
