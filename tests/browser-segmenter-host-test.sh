#!/bin/sh
# Intl.Segmenter: grapheme clusters, words and sentences.  The expected
# lines are what a current Chromium prints, but for the Chinese, Japanese
# and Thai words: Chromium divides those with a dictionary, this browser
# where the script changes.  With the Unicode Character Database's break
# tests on the machine, all their lines are checked as well.
# Last line: browser-segmenter-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-segmenter-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-segmenter-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
	work=$(cd "$work" && pwd) || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-segmenter.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><title>t</title><script>
'use strict';
function T(n,f){let r;try{r=f();r=JSON.stringify(r)}catch(e){r='THROW '+e.name+': '+e.message}console.log('R '+n+' = '+r)}
const G=s=>[...new Intl.Segmenter('en').segment(s)].map(x=>x.segment+'@'+x.index);
const W=(s,l)=>[...new Intl.Segmenter(l||'en',{granularity:'word'}).segment(s)].map(x=>x.segment+(x.isWordLike?'!':''));
const S=(s,l)=>[...new Intl.Segmenter(l||'en',{granularity:'sentence'}).segment(s)].map(x=>x.segment);
T('g plain',()=>G('abc'));
T('g mark',()=>G('e\u0301a'));
T('g emoji',()=>G('👨‍👩‍👧‍👦👍🏽🇯🇵🇺🇸x'));
T('g crlf',()=>G('a\r\nb\n'));
T('g hangul',()=>G('각한'));
T('g indic',()=>G('क्षि'));
T('g lone',()=>G('\ud83dx').length);
T('g empty',()=>G(''));
T('w plain',()=>W('Hello, world! It\'s 3.14 & 1,000 (a_b) foo.bar x-y'));
T('w spaces',()=>W('a  b\n\nc\td'));
T('w url',()=>W('https://example.com/a?b=1 me@x.org #tag @you $5 10% 3km'));
T('w accents',()=>W('Crème brûlée naïve l’amour O\'Neil'));
T('w cyrillic',()=>W('Привет, мир'));
T('w emoji',()=>W('ok 👍🏽👨‍👩‍👧 🇯🇵'));
T('w korean',()=>W('안녕하세요 세계'));
T('w hebrew',()=>W('שלום צה"ל'));
// Chinese, Japanese and Thai words are runs of one script here (no dictionary).
T('w kana',()=>W('カタカナ ﾃｽﾄ','ja'));
T('w ja',()=>W('東京都に行きました。','ja'));
T('w ja2',()=>W('今日はいい天気ですね','ja'));
T('w zh',()=>W('我们去北京大学','zh'));
T('w thai',()=>W('สวัสดีครับ','th'));
T('s plain',()=>S('Hello world. How are you? Fine! Mr. Smith went. e.g. this one. 3.14 is pi. "Yes." he said.'));
T('s lines',()=>S('One line\nTwo line\r\nThree. four'));
T('s ja',()=>S('東京に行った。楽しかった！「はい。」と言った。','ja'));
T('s dots',()=>S('Wait... what? OK… Then.'));
T('defaults',()=>new Intl.Segmenter().resolvedOptions());
T('resolved',()=>new Intl.Segmenter('ja-JP',{granularity:'word'}).resolvedOptions());
T('bad gran',()=>new Intl.Segmenter('en',{granularity:'x'}));
T('bad options',()=>[1,null,'x'].map(o=>{try{new Intl.Segmenter('en',o);return 0}catch(e){return e.name}}));
T('no new',()=>Intl.Segmenter('en'));
T('bad locale',()=>new Intl.Segmenter('x'));
const des=(o,k)=>{const x=Object.getOwnPropertyDescriptor(o,k);return x?[typeof x.get,typeof x.value,x.writable,x.enumerable,x.configurable]:null};
const sg=new Intl.Segmenter('en',{granularity:'word'}),ss=sg.segment('Hello big world');
T('segments shape',()=>[Array.isArray(ss),Object.prototype.toString.call(ss),Object.getOwnPropertyNames(ss),Object.getOwnPropertyNames(Object.getPrototypeOf(ss)),ss[0]===undefined]);
T('containing',()=>[0,4,5,6,8,14].map(i=>ss.containing(i)));
T('containing out',()=>[ss.containing(15)===undefined,ss.containing(-1)===undefined,ss.containing(NaN).segment,ss.containing().segment,ss.containing('7').segment]);
T('containing mid',()=>new Intl.Segmenter('en').segment('a👍🏽b').containing(3));
T('data g',()=>new Intl.Segmenter('en').segment('a').containing(0));
T('data keys',()=>Object.keys([...ss][0]));
T('iterator',()=>{const i=ss[Symbol.iterator]();const p=Object.getPrototypeOf(i);return [Object.prototype.toString.call(i),Object.getOwnPropertyNames(p),i[Symbol.iterator]()===i,i.next(),des(p,'next')]});
T('iterator end',()=>{const i=ss[Symbol.iterator]();let n=0;while(!i.next().done)n++;return [n,i.next()]});
T('two iterators',()=>[...ss].length===[...ss].length);
T('iterator helper',()=>typeof ss[Symbol.iterator]().map);
T('members',()=>[Object.getOwnPropertyNames(Intl.Segmenter.prototype),Object.getOwnPropertyNames(Intl.Segmenter),Intl.Segmenter.length,Intl.Segmenter.prototype.segment.length,Intl.Segmenter.prototype[Symbol.toStringTag]]);
T('desc',()=>[des(Intl.Segmenter.prototype,'segment'),des(Object.getPrototypeOf(ss),'containing')]);
T('illegal',()=>Intl.Segmenter.prototype.segment.call({},'a'));
T('illegal containing',()=>ss.containing.call({},0));
T('segment undefined',()=>[...sg.segment()].map(x=>x.segment));
T('supported',()=>Intl.Segmenter.supportedLocalesOf(['en','ja-JP','de']));
T('speed',()=>{const s='The quick brown fox. '.repeat(5000);const t=performance.now();let n=0;for(const x of sg.segment(s))n++;for(let i=0;i<2000;i++)sg.segment(s).containing(i*50);return [n,performance.now()-t<3000]});
console.log('R END');
</script>
HTML

cat > "$work/expected" <<'TEXT'
R g plain = ["a@0","b@1","c@2"]
R g mark = ["é@0","a@2"]
R g emoji = ["👨‍👩‍👧‍👦@0","👍🏽@11","🇯🇵@15","🇺🇸@19","x@23"]
R g crlf = ["a@0","\r\n@1","b@3","\n@4"]
R g hangul = ["각@0","한@1"]
R g indic = ["क्षि@0"]
R g lone = 2
R g empty = []
R w plain = ["Hello!",","," ","world!","!"," ","It's!"," ","3.14!"," ","&"," ","1,000!"," ","(","a_b!",")"," ","foo!",".","bar!"," ","x!","-","y!"]
R w spaces = ["a!","  ","b!","\n","\n","c!","\t","d!"]
R w url = ["https!",":","/","/","example!",".","com!","/","a!","?","b!","=","1!"," ","me!","@","x!",".","org!"," ","#","tag!"," ","@","you!"," ","$","5!"," ","10!","%"," ","3km!"]
R w accents = ["Crème!"," ","brûlée!"," ","naïve!"," ","l’amour!"," ","O'Neil!"]
R w cyrillic = ["Привет!",","," ","мир!"]
R w emoji = ["ok!"," ","👍🏽","👨‍👩‍👧"," ","🇯🇵"]
R w korean = ["안녕하세요!"," ","세계!"]
R w hebrew = ["שלום!"," ","צה\"ל!"]
R w kana = ["カタカナ!"," ","ﾃｽﾄ!"]
R w ja = ["東京都!","に!","行!","きました!","。"]
R w ja2 = ["今日!","はいい!","天気!","ですね!"]
R w zh = ["我们去北京大学!"]
R w thai = ["สวัสดีครับ!"]
R s plain = ["Hello world. ","How are you? ","Fine! ","Mr. ","Smith went. e.g. this one. ","3.14 is pi. ","\"Yes.\" he said."]
R s lines = ["One line\n","Two line\r\n","Three. four"]
R s ja = ["東京に行った。","楽しかった！「","はい。」","と言った。"]
R s dots = ["Wait... what? ","OK… Then."]
R defaults = {"locale":"en-US","granularity":"grapheme"}
R resolved = {"locale":"ja-JP","granularity":"word"}
R bad gran = THROW RangeError: Value x out of range for Intl.Segmenter options property granularity
R bad options = ["TypeError","TypeError","TypeError"]
R no new = THROW TypeError: Constructor Intl.Segmenter requires 'new'
R bad locale = THROW RangeError: Invalid language tag: x
R segments shape = [false,"[object Object]",[],["containing"],true]
R containing = [{"segment":"Hello","index":0,"input":"Hello big world","isWordLike":true},{"segment":"Hello","index":0,"input":"Hello big world","isWordLike":true},{"segment":" ","index":5,"input":"Hello big world","isWordLike":false},{"segment":"big","index":6,"input":"Hello big world","isWordLike":true},{"segment":"big","index":6,"input":"Hello big world","isWordLike":true},{"segment":"world","index":10,"input":"Hello big world","isWordLike":true}]
R containing out = [true,true,"Hello","Hello","big"]
R containing mid = {"segment":"👍🏽","index":1,"input":"a👍🏽b"}
R data g = {"segment":"a","index":0,"input":"a"}
R data keys = ["segment","index","input","isWordLike"]
R iterator = ["[object Segmenter String Iterator]",["next"],true,{"value":{"segment":"Hello","index":0,"input":"Hello big world","isWordLike":true},"done":false},["undefined","function",true,false,true]]
R iterator end = [5,{"done":true}]
R two iterators = true
R iterator helper = "function"
R members = [["constructor","resolvedOptions","segment"],["length","name","prototype","supportedLocalesOf"],0,1,"Intl.Segmenter"]
R desc = [["undefined","function",true,false,true],["undefined","function",true,false,true]]
R illegal = THROW TypeError: Method Intl.Segmenter.prototype.segment called on incompatible receiver #<Object>
R illegal containing = THROW TypeError: Method %Segments.prototype%.containing called on incompatible receiver #<Object>
R segment undefined = ["undefined"]
R supported = ["en","ja-JP","de"]
R speed = [45000,true]
R END
TEXT

timeout 60 "$browser" --render --settle-ms=800 --output="$work/page.ppm" --width=400 --height=300 "$work/page.html" 2>&1 |
	sed -n 's/^console: \(R .*\)$/\1/p' > "$work/got"
if ! diff "$work/expected" "$work/got"; then
	echo "$name: FAIL"
	exit 1
fi

# The database's own tests.  A colon does not join letters here (as in Chromium), so the 17 lines with one differ, and so does
# the line of a pictograph a later version of the database took back.
lists=/usr/share/unicode/auxiliary
if [ ! -f "$lists/WordBreakTest.txt" ]; then
	echo "$name: the break tests are not on this machine: not checked"
	echo "$name: PASS"
	exit 0
fi
/usr/bin/python3 -I - "$lists" "$work/lists.html" <<'PYTHON' || exit 1
import re,sys
def rows(f):
    o=[]
    for l in open('%s/%sBreakTest.txt'%(sys.argv[1],f),encoding='utf-8'):
        l=l.split('#')[0].strip()
        if not l: continue
        o.append(re.sub(r'\s*÷\s*','/',l).strip('/').replace('×','').replace('  ',' '))
    return o
w=open(sys.argv[2],'w',encoding='utf-8')
w.write('<!DOCTYPE html><meta charset=utf-8><title>t</title><script>\nlet total=0,wrong=0,shown=0;\nfunction run(name,kind,list){const sg=new Intl.Segmenter("en",{granularity:kind});let bad=0;for(const row of list.trim().split("\\n")){const want=row.split("/").map(p=>String.fromCodePoint(...p.trim().split(/\\s+/).map(x=>parseInt(x,16))));const got=[...sg.segment(want.join(""))].map(x=>x.segment);total++;if(want.join("\\u0000")!==got.join("\\u0000")){bad++;if(bad<=5)console.log("R wrong "+name+" "+row)}}console.log("R "+name+" "+list.trim().split("\\n").length+" wrong "+bad)}\n')
for n,k in (('Grapheme','grapheme'),('Word','word'),('Sentence','sentence')): w.write('run("%s","%s",`%s`);\n'%(n,k,'\n'.join(rows(n))))
w.write('console.log("R END");\n</script>\n')
PYTHON
cat > "$work/expected" <<'TEXT'
R Grapheme 1187 wrong 1
R Word 1826 wrong 17
R Sentence 512 wrong 0
R END
TEXT
timeout 60 "$browser" --render --settle-ms=800 --output="$work/page.ppm" --width=400 --height=300 "$work/lists.html" 2>&1 |
	sed -n 's/^console: \(R .*\)$/\1/p' > "$work/got"
grep -v '^R wrong' "$work/got" > "$work/counts"
if diff "$work/expected" "$work/counts"; then
	echo "$name: PASS"
	exit 0
fi
grep '^R wrong' "$work/got"
echo "$name: FAIL"
exit 1
