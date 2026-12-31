/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the clipboard's types in the browser engine: ClipboardItem
 * (its construction, types, getType and supports), navigator.clipboard.write
 * (its errors in their order, the forms it writes and the web data), read and
 * readText (the question the person is asked, what they answer, the forms
 * read, the permissions policy, and what ends a wait), the types a copy's setData writes and a paste's
 * DataTransfer gives back, the types a paste asks for, a picture, web data
 * that does not read, a form longer than the limit, a copy whose text is
 * longer than that, a Blob of a frame's, a document that is not in a secure
 * context, and a view of its own threads.  The clipboard is a mock that keeps
 * what is written and answers a read with what it offers; asked whether a
 * page may read, it refuses, answers or holds the question as the test says.
 *
 *   browser-clipboard-items-host-test BUILD_DIR
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	1000.0
#define OUTPUT_MAX	32768
#define FORMS_MAX	8
#define TYPE_MAX	64
#define PATH_MAX_LEN	512

/* The engine's limit of one form, and one more. */
#define TOO_LONG	(16U * 1024U * 1024U + 1U)

/* What the mock does when it is asked whether a page may read: it has no way to ask, it answers, or it holds the question. */
enum mock_ask {
	MOCK_ASK_REFUSE,
	MOCK_ASK_ANSWER,
	MOCK_ASK_HOLD
};

/* One form on the mock clipboard. */
struct form {
	char type[TYPE_MAX];
	unsigned char *data;
	size_t length;
};

/* The mock clipboard: what was written last, what a read is answered with, and what a read asked for. */
struct mock_clipboard {
	int write_error;
	struct form written[FORMS_MAX];
	size_t written_count;
	unsigned writes;
	struct form offered[FORMS_MAX];
	size_t offered_count;
	char asked[256];
	unsigned reads;

	/* What the question whether a page may read gets, and the questions, reads held and cancels seen. */
	enum mock_ask ask_mode;
	int ask_error;
	int hold_read;
	uint64_t ask_id;
	uint64_t cancel_id;
	unsigned asks;
	unsigned cancels;

	/* The types the last read or question asked for. */
	char types[FORMS_MAX][TYPE_MAX];
	size_t type_count;
};

/* One page a server of this machine gives: its socket, the headers it adds and its text. */
struct server {
	int listener;
	const char *headers;
	const char *body;
	pthread_t thread;
};

static struct mock_clipboard mock;

/* Console output captured for the active check. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

/* A one pixel PNG. */
static const unsigned char png_bytes[] = {
	137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 1, 0, 0, 0, 1,
	8, 2, 0, 0, 0, 144, 119, 83, 222, 0, 0, 0, 12, 73, 68, 65, 84, 120, 156, 99, 248, 207,
	192, 0, 0, 3, 1, 1, 0, 201, 254, 146, 239, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130
};

/* The head every page starts with: a line of what happened, of a call that may throw, and of a promise. */
#define PAGE_HEAD \
	"<!doctype html><html><head><meta charset=utf-8></head><body style='margin:0'>" \
	"<button id=go style='position:fixed;left:10px;top:10px;width:200px;height:60px'>Go</button>" \
	"<div id=src style='position:fixed;left:10px;top:100px'>source</div>" \
	"<script>" \
	"function L(n,v){console.log(n+' '+v);}" \
	"function S(n,f){try{L(n,f());}catch(e){L(n,e.name+': '+e.message);}}" \
	"function T(n,f){var p;try{p=f();}catch(e){L(n,'THROW '+e.name+': '+e.message);return;}" \
	" p.then(function(v){L(n,'OK '+v);},function(e){L(n,'REJ '+e.name+': '+e.message);});}" \
	"var PNG=new Uint8Array([137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1," \
	"8,2,0,0,0,144,119,83,222,0,0,0,12,73,68,65,84,120,156,99,248,207,192,0,0,3,1,1,0,201,254,146,239," \
	"0,0,0,0,73,69,78,68,174,66,96,130]);" \
	"function item(o){return new ClipboardItem(o);}" \
	"function blob(s,t){return new Blob([s],{type:t});}" \
	"function write(o){return navigator.clipboard.write([item(o)]);}" \
	"document.addEventListener('paste',function(e){" \
	" var d=e.clipboardData,i,t=d.types,f;" \
	" L('ptypes',JSON.stringify(t));" \
	" for(i=0;i<t.length;i++)if(t[i]!=='Files')L('d '+t[i],d.getData(t[i]));" \
	" L('pitems',JSON.stringify(Array.from(d.items).map(function(it){return [it.kind,it.type];})));" \
	" f=d.files;L('pfiles',f.length+(f.length?' '+f[0].type+' '+f[0].name+' '+f[0].size:''));" \
	" e.preventDefault();" \
	"});"

/* The main page: what is logged as it loads, and one step for each click of the button. */
static const char main_page_html[] =
	PAGE_HEAD
	"S('fn',function(){return typeof ClipboardItem+' '+ClipboardItem.length;});"
	"S('proto',function(){var n=Object.getOwnPropertyNames(ClipboardItem.prototype);"
	" return [n.indexOf('types')>=0,n.indexOf('getType')>=0,n.indexOf('constructor')>=0,'presentationStyle' in ClipboardItem.prototype]+'';});"
	"S('tag',function(){return Object.prototype.toString.call(item({'text/plain':'x'}));});"
	"S('noarg',function(){return new ClipboardItem();});"
	"S('null',function(){return item(null);});"
	"S('num',function(){return item(5);});"
	"S('empty',function(){return item({});});"
	"S('nonew',function(){return ClipboardItem({'text/plain':'x'});});"
	"S('bad',function(){return JSON.stringify(item({'bad':'x'}).types);});"
	"S('case',function(){return JSON.stringify(item({'Text/PLAIN':'a','TEXT/html; charset=utf-8':'b'}).types);});"
	"S('frozen',function(){var i=item({'text/plain':'x'});return [Object.isFrozen(i.types),i.types===i.types]+'';});"
	"S('sup',function(){return ['text/plain','text/html','image/png','image/svg+xml','web foo/bar','web text/html',"
	" 'text/uri-list','text/rtf','image/jpeg','TEXT/PLAIN','web foo/bar;a=1','WEB foo/bar'].map(function(t){return ClipboardItem.supports(t);})+'';});"
	"S('sup0',function(){return ClipboardItem.supports();});"
	"var one=item({'text/plain':'x'});"
	"T('gtmiss',function(){return one.getType('text/html');});"
	"T('gtcase',function(){return one.getType('Text/Plain');});"
	"T('gt0',function(){return one.getType();});"
	"T('gtrej',function(){return item({'text/plain':Promise.reject(new RangeError('no'))}).getType('text/plain');});"
	"T('gt',function(){return one.getType('text/plain').then(function(b){return b.text().then(function(s){return b.type+' '+b.size+' '+s;});});});"
	"T('gtweb',function(){return item({'web a/b':blob('x','c/d')}).getType('web a/b').then(function(b){return b.type+' '+b.size;});});"
	"T('gtnum',function(){return item({'text/plain':5}).getType('text/plain').then(function(b){return b.text();});});"
	"T('gto',function(){return item({'text/plain':{toString:function(){return 'obj';}}}).getType('text/plain').then(function(b){return b.text();});});"
	"T('w0',function(){return navigator.clipboard.write();});"
	"T('wnull',function(){return navigator.clipboard.write(null);});"
	"T('wstr',function(){return navigator.clipboard.write('abc');});"
	"T('wblob',function(){return navigator.clipboard.write(blob('x','text/plain'));});"
	"T('wbadel',function(){return navigator.clipboard.write([1]);});"
	"T('wempty',function(){return navigator.clipboard.write([]);});"
	"T('wnoact',function(){return write({'text/plain':'x'});});"
	"T('wtnoact',function(){return navigator.clipboard.writeText('x');});"
	"T('read',function(){return navigator.clipboard.read();});"
	"T('readtext',function(){return navigator.clipboard.readText();});"
	"var steps=["
	"function(){T('two',function(){return navigator.clipboard.write([item({'text/plain':'a'}),item({'text/plain':'b'})]);});},"
	"function(){T('unsup',function(){return write({'text/plain':'y','application/z':'x'});});},"
	"function(){T('params',function(){return write({'text/plain;charset=utf-8':'x'});});},"
	"function(){T('rej',function(){return write({'text/plain':Promise.reject(new RangeError('no'))});});},"
	"function(){T('mism',function(){return write({'text/plain':blob('x','text/html')});});},"
	"function(){T('mismcase',function(){return write({'text/plain':blob('x','TEXT/PLAIN;charset=utf-8')});});},"
	"function(){T('pngstr',function(){return write({'image/png':'abc'});});},"
	"function(){T('pngbad',function(){return write({'image/png':blob('notpng','image/png')});});},"
	"function(){T('full',function(){return write({'text/plain':'pl','text/html':'<b>h</b>','image/png':blob(PNG,'image/png'),'web a/b':blob('cust','a/b')});});},"
	"function(){T('slow',function(){return write({'text/plain':new Promise(function(r){setTimeout(function(){r('slow');},100);})});});},"
	"function(){T('latin',function(){return write({'web x/y':'\\u00e9'});});},"
	"function(){T('svg',function(){return write({'image/svg+xml':'<svg/>'});});},"
	"function(){T('fail',function(){return write({'text/plain':'x'});});},"
	"function(){T('wt',function(){return navigator.clipboard.writeText('wt');});}"
	"];var next=0;"
	"go.addEventListener('click',function(){steps[next++]();});"
	"document.addEventListener('copy',function(e){var d=e.clipboardData;d.setData('text/html','<p>raw</p>');"
	" d.setData('text/plain','pt');d.setData('application/x-foo','FOO');e.preventDefault();});"
	"</script></body></html>";

/* A page whose only taker of a paste is a form's control. */
static const char field_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8></head><body style='margin:0'>"
	"<textarea id=ta style='position:fixed;left:10px;top:10px;width:200px;height:100px'></textarea>"
	"<script>addEventListener('keydown',function(e){if(e.key==='F5'){e.preventDefault();console.log('ta '+ta.value);}},true);</script>"
	"</body></html>";

/* A page whose copies leave forms longer than the limit, and that writes Blobs of a frame's. */
static const char edge_page_html[] =
	PAGE_HEAD
	"var big='x'.repeat(16*1024*1024+1),forms=null,frame=document.createElement('iframe');"
	"frame.style.cssText='position:fixed;left:10px;top:200px';document.body.appendChild(frame);"
	"document.addEventListener('copy',function(e){for(var t in forms)e.clipboardData.setData(t,forms[t]);e.preventDefault();});"
	"function copy(n,f){forms=f;L(n,document.execCommand('copy'));}"
	"function other(b,t){return new frame.contentWindow.Blob([b],{type:t});}"
	"var steps=["
	"function(){copy('bigtext',{'text/plain':big,'text/html':'small','a/b':'c'});},"
	"function(){copy('bightml',{'text/html':big,'text/plain':'small'});},"
	"function(){copy('bigown',{'a/b':big,'text/html':'h','text/plain':'small'});},"
	"function(){L('foreign',other('x','text/plain') instanceof Blob);"
	" T('frblob',function(){return write({'text/html':other('<b>x</b>','text/html'),'image/png':other(PNG,'image/png'),"
	" 'web a/b':other('w','a/b'),'text/plain':Promise.resolve('str')});});},"
	"function(){T('frmism',function(){return write({'text/plain':other('x','text/html')});});},"
	"function(){T('frget',function(){return item({'text/plain':other('abc','text/plain')}).getType('text/plain').then(function(b){return b.size;});});},"
	"function(){T('plainobj',function(){return write({'text/plain':{a:1}});});}"
	"];var next=0;"
	"go.addEventListener('click',function(){steps[next++]();});"
	"</script></body></html>";

/*
 * A page that writes Blobs whose contents it changes or hides, and that
 * copies and pastes very many types.
 */
static const char blob_page_html[] =
	PAGE_HEAD
	"var GIF=new Uint8Array([71,73,70,56,57,97,1,0,1,0,128,0,0,0,0,0,255,255,255,33,249,4,1,0,0,0,0,44,0,0,0,0,1,0,1,0,0,2,2,68,1,0,59]);"
	"addEventListener('paste',function(e){var d=e.clipboardData;L('count',d.types.length+' '+d.items.length+' '+d.getData('t999')+d.getData('t1000'));"
	" e.preventDefault();e.stopImmediatePropagation();},true);"
	"document.addEventListener('copy',function(e){var d=e.clipboardData,i,n=d.items.length;for(i=0;i<8000;i++)d.setData('a/'+i,'v'+i);"
	" L('many',d.types.length+' '+d.items.length+' '+d.getData('a/7999'));d.setData('a/0','z');L('again',d.getData('a/0')+' '+d.getData('a/1')+' '+d.types[0]);"
	" d.clearData('a/1');L('cleared',d.getData('a/1')+'|'+d.getData('a/2'));e.preventDefault();});"
	"var big,steps=["
	"function(){T('nopng',function(){return write({'image/png':blob(new Uint8Array([1,2,3,4,5,6,7,8,9]),'image/png')});});},"
	"function(){T('gif',function(){return write({'image/png':blob(GIF,'image/png')});});},"
	"function(){var a=new Uint8Array([65,65,65,65]),b=blob(a,'text/plain');T('mutate',function(){return write({'text/plain':b,'image/png':blob(PNG,'image/png')});});"
	" Promise.resolve().then().then().then().then().then().then(function(){a.fill(66);});},"
	"function(){var b=blob('zz','text/plain');Object.defineProperty(b,'_bytes',{get:function(){return new Uint8Array([81]);},configurable:true});"
	" T('getter',function(){return write({'text/plain':b});});},"
	"function(){T('broken',function(){return write({'text/plain':blob(new Uint8Array([239,187,191,97,255,98]),'text/plain')});});},"
	"function(){big=blob('x'.repeat(4*1024*1024),'a/b');L('made',big.size);},"
	"function(){T('huge',function(){return write({'web a/b':big});});},"
	"function(){L('copied',document.execCommand('copy'));}"
	"];var next=0;"
	"go.addEventListener('click',function(){steps[next++]();});"
	"</script></body></html>";

/* A page that says what a document has of the clipboard. */
static const char context_page_html[] =
	"<!doctype html><html><body><script>"
	"console.log('context '+[isSecureContext,typeof ClipboardItem,'ClipboardItem' in window,typeof navigator.clipboard]);"
	"</script></body></html>";

/* A page that reads the clipboard at a key's press. */
static const char read_page_html[] =
	PAGE_HEAD
	"function rt(n){T(n,function(){return navigator.clipboard.readText();});}"
	"function q(){navigator.permissions.query({name:'clipboard-read'}).then(function(s){L('q',s.state);});}"
	"function dump(n,o){T(n,function(){return navigator.clipboard.read(o).then(function(a){"
	" var it=a[0];L(n+'n',a.length+' '+(it instanceof ClipboardItem)+' '+JSON.stringify(it.types));"
	" return Promise.all(it.types.map(function(t){return it.getType(t).then(function(b){"
	"  if(t==='image/png')return [t,b.type,b.size];return b.text().then(function(s){return [t,b.type,b.size,s];});});}))"
	"  .then(function(r){r.forEach(function(v){L(n,v.join('|'));});return 'done';});});});}"
	"var actions={"
	"'1':function(){rt('r1');},"
	"'q':q,"
	"'r':function(){dump('rd');},"
	"'u':function(){dump('un',{unsanitized:['text/html']});},"
	"'x':function(){T('x1',function(){return navigator.clipboard.read(3);});"
	" T('x2',function(){return navigator.clipboard.read({unsanitized:['text/plain']});});},"
	"'c':function(){rt('c1');rt('c2');rt('c3');}};"
	"addEventListener('keydown',function(e){var f=actions[e.key];if(f){e.preventDefault();f();}},true);"
	"</script></body></html>";

/* A page that reads from a timer once it is loaded, without the person's activation, and asks the permission's state. */
static const char early_page_html[] =
	PAGE_HEAD
	"setTimeout(function(){T('early',function(){return navigator.clipboard.readText();});},10);"
	"navigator.permissions.query({name:'clipboard-read'}).then(function(s){L('eq',s.state);});"
	"</script></body></html>";

/* A page with two sandboxed frames that read at a click, the second allowed to by its allow attribute. */
static const char frames_page_html[] =
	PAGE_HEAD
	"function mk(id,y,allow){var f=document.createElement('iframe');f.setAttribute('sandbox','allow-scripts');"
	" if(allow)f.setAttribute('allow',allow);"
	" f.style.cssText='position:fixed;left:10px;border:0;width:300px;height:80px;top:'+y+'px';"
	" f.srcdoc='<body style=margin:0><button style=width:200px;height:60px>b</button><script>'+"
	"  'document.querySelector(\"button\").onclick=function(){navigator.clipboard.readText().then('+"
	"  'function(v){console.log(\"'+id+' OK \"+v)},function(e){console.log(\"'+id+' REJ \"+e.message)})}<\\/script>';"
	" document.body.appendChild(f);}"
	"mk('a',100);mk('b',200,'clipboard-read *');"
	"</script></body></html>";

/* A page whose frame reads at a click and is taken away while the question waits. */
static const char removed_page_html[] =
	PAGE_HEAD
	"var f=document.createElement('iframe');f.style.cssText='position:fixed;left:10px;top:100px;border:0;width:300px;height:80px';"
	"f.srcdoc='<body style=margin:0><button style=width:200px;height:60px>b</button><script>'+"
	" 'document.querySelector(\"button\").onclick=function(){navigator.clipboard.readText().then(function(){},function(){});'+"
	" 'setTimeout(function(){parent.document.querySelector(\"iframe\").remove();},50);}<\\/script>';"
	"document.body.appendChild(f);"
	"</script></body></html>";

/* The page a server gives with a policy that allows no document to read. */
static const char policy_page_html[] =
	"<!doctype html><html><body><script>"
	"navigator.clipboard.readText().then(function(v){console.log('pp OK '+v);},function(e){console.log('pp '+e.name+': '+e.message);});"
	"</script></body></html>";

/* A page that reads at a key's press while it is shown, and as it is left (pagehide). */
static const char leaving_page_html[] =
	PAGE_HEAD
	"function rt(n){T(n,function(){return navigator.clipboard.readText();});}"
	"addEventListener('pagehide',function(){rt('gone');});"
	"addEventListener('keydown',function(e){if(e.key==='1'){e.preventDefault();rt('r1');}},true);"
	"</script></body></html>";

/*
 * A page that parses the HTML it reads in another document, as a page that
 * inserts it would, and says what of it could run.
 */
static const char cleaned_page_html[] =
	PAGE_HEAD
	"var other=document.implementation.createHTMLDocument('');"
	"function found(node){var all=node.querySelectorAll('*'),list=[],i,j,a,v;for(i=0;i<all.length;i++){"
	" if(all[i].localName==='script')list.push('script');a=all[i].attributes;for(j=0;j<a.length;j++){"
	"  v=a[j].value.replace(/[\\u0000-\\u0020]/g,'').toLowerCase();"
	"  if(/^on/i.test(a[j].name)||v.indexOf('javascript:')===0)list.push(all[i].localName+' '+a[j].name);}}return list.join();}"
	"function left(s){var w=['<table></table>','<table><tbody></tbody></table>','<table><tr></tr></table>'],n=['table','tbody','tr'],i,d,h,f,list=[];"
	" other.body.innerHTML=s;f=found(other.body);if(f)list.push(f);"
	" for(i=0;i<w.length;i++){d=other.createElement('div');d.innerHTML=w[i];h=d.querySelector(n[i]);h.innerHTML=s;f=found(h);if(f)list.push(n[i]+': '+f);}"
	" return list.join();}"
	"addEventListener('keydown',function(e){if(e.key!=='1')return;e.preventDefault();"
	" T('html',function(){return navigator.clipboard.read().then(function(a){return a[0].getType('text/html');})"
	"  .then(function(b){return b.text();}).then(function(s){L('left','['+left(s)+']');L('pre',s);return 'read';});});},true);"
	"addEventListener('keydown',function(e){if(e.key!=='2')return;e.preventDefault();"
	" T('long',function(){return navigator.clipboard.read().then(function(a){return a[0].getType('text/html');})"
	"  .then(function(b){return 'read '+(b.size>0);});});},true);"
	"</script></body></html>";

/* HTML whose elements or attributes could run, some only once it is parsed again. */
static const char *const risky_html[] = {
	"<iframe src=\"javascript:parent.f()\"></iframe>",
	"<iframe src=\" java\tscript:parent.f()\"></iframe>",
	"<svg><a><animate attributeName=href values=\"javascript:f()\"/><set attributeName=xlink:href to=\"javascript:f()\"/></a></svg>",
	"<math><mtext><form><mglyph><style></math><img src onerror=f()></style></mglyph></form></mtext></math>",
	"<math><mtext><table><mglyph><style></math><img src onerror=f()></style>",
	"<math><mtext><table><mglyph><xmp></math><img src onerror=f()></xmp>",
	"<math><mtext><form><malignmark><noframes></math><img src onerror=f()></noframes></malignmark></form></mtext></math>",
	"<form><math><mtext></form><form><mglyph><style></math><img src onerror=f()></style></mglyph></form></mtext></math>",
	"<svg></p><style><a id=\"</style><img src=1 onerror=f()>\">",
	"<noembed><img title=\"</noembed><img src onerror=f()>\"></noembed>",
	"<math><mo><table><caption></caption></table><mglyph><xmp><!--</xmp><img src=x onerror=f()>--></xmp></mglyph></mo></math>",
	"<math><mo><table><tr><td></td></tr></table><mglyph><style><!--</style><img src=x onerror=f()>--></style></mglyph></mo></math>",
	"<math><mo><table><tr><td></td></tr></table><mglyph><noembed><!--</noembed><img src=x onerror=f()>--></noembed></mglyph></mo></math>"
};

/* The page of the view of its own threads. */
static const char thread_page_html[] =
	PAGE_HEAD
	"go.addEventListener('click',function(){T('tw',function(){return write({'text/plain':'tp','text/html':'<i>t</i>'});});});"
	"</script></body></html>";

static void console_cb(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static void wake_cb(void *context);
static void forms_clear(struct form *forms, size_t *count);
static void form_add(struct form *forms, size_t *count, const char *type, const void *data, size_t length);
static void offer(const char *type, const char *text);
static void offer_written(void);
static int create_view(int threaded, void *stack_base, struct browser_view **out);
static int load_page(struct browser_view *view, const char *dir, const char *name, const char *html);
static void press(struct browser_view *view, const char *key, const char *code, uint32_t mods);
static void click(struct browser_view *view, double x, double y);
static void pump(struct browser_view *view, const char *line);
static void reset_capture(void);
static void expect_line(const char *label, const char *line);
static void expect_no(const char *label, const char *text);
static void expect_uint(const char *label, size_t got, size_t expected);
static void expect_str(const char *label, const char *got, const char *expected);
static void expect_written(const char *label, size_t at, const char *type, const void *data, size_t length);
static void step(struct browser_view *view, int write_error);
static void test_load_checks(struct browser_view *view, const char *dir);
static void test_write(struct browser_view *view);
static void test_copy_paste(struct browser_view *view);
static void test_pasted_forms(struct browser_view *view);
static void test_field(struct browser_view *view, const char *dir);
static void test_edges(struct browser_view *view, const char *dir);
static void test_context(struct browser_view *view, const char *dir);
static void test_blobs(const char *dir, void *stack_base);
static double timed_step(struct browser_view *view, const char *line);
static int server_start(struct server *server, const char *headers, const char *body);
static void server_stop(struct server *server);
static void *serve_page(void *argument);
static void test_threads(const char *dir, void *stack_base);
static void mock_answer(struct browser_view *view, uint64_t id, int error);
static struct browser_view *open_page(const char *label, const char *dir, void *stack_base, const char *name, const char *html);
static void ask_as(enum mock_ask mode, int error);
static void key_step(struct browser_view *view, const char *key, const char *code);
static void expect_counts(const char *label, unsigned asks, unsigned reads);
static void test_read_grant(const char *dir, void *stack_base);
static void test_read_refusals(const char *dir, void *stack_base);
static void test_read_forms(const char *dir, void *stack_base);
static void test_read_waits(const char *dir, void *stack_base);
static void test_read_frames(const char *dir, void *stack_base);
static void test_read_policy(const char *dir, void *stack_base);
static double read_long(struct browser_view *view, const char *open, const char *fill, const char *tail, size_t depth);
static void test_read_threads(const char *dir, void *stack_base);
static void test_read_leaving(const char *dir, void *stack_base, int threaded);
static void test_read_cleaned(const char *dir, void *stack_base);

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	const char *verdict;
	void *stack_base;
	int error;

	/* The stack's base, taken before any call into the view. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* The pages are written into a scratch directory. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-clipboard-items-host-test BUILD_DIR\n");
		return 2;
	}

	/* The engine keeps its files there too. */
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* The engine's threads. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* A view of the caller's thread. */
	error = create_view(0, stack_base, &view);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* The page as it loads, then its steps, copies and pastes. */
	test_load_checks(view, argv[1]);
	test_write(view);
	test_copy_paste(view);
	test_pasted_forms(view);
	test_field(view, argv[1]);
	test_edges(view, argv[1]);
	test_context(view, argv[1]);
	browser_view_destroy(view);
	test_blobs(argv[1], stack_base);

	/* The reads a script asks for, each in a view of its own. */
	test_read_grant(argv[1], stack_base);
	test_read_refusals(argv[1], stack_base);
	test_read_forms(argv[1], stack_base);
	test_read_cleaned(argv[1], stack_base);
	test_read_waits(argv[1], stack_base);
	test_read_frames(argv[1], stack_base);
	test_read_policy(argv[1], stack_base);
	test_read_leaving(argv[1], stack_base, 0);
	test_read_leaving(argv[1], stack_base, 1);

	/* A view of its own threads. */
	test_threads(argv[1], stack_base);
	test_read_threads(argv[1], stack_base);
	forms_clear(mock.written, &mock.written_count);
	forms_clear(mock.offered, &mock.offered_count);

	/* The summary. */
	verdict = "PASS";
	if (failures != 0)
		verdict = "FAIL";

	/* The summary's status. */
	printf("browser-clipboard-items-host-test: %s (%u of %u failed)\n", verdict, failures, checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Keeps a console line of the page. */
static void
console_cb(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	/* Only the text counts. */
	(void)context;
	(void)view;
	(void)level;

	/* Each line ends with a newline, for expect_line. */
	room = sizeof(output) - 2 - output_used;
	if (length > room)
		length = room;

	/* The line and its newline. */
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used++] = '\n';
	output[output_used] = '\0';
}

/*
 * The mock clipboard: a write is kept and answered at once, a read is answered
 * with the offered forms of the types asked for (unless reads are held), and
 * the question whether a page may read gets what the test set.
 */
static int
clipboard_cb(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	const char *separator;
	size_t index;
	size_t used;

	/* The mock is the test's own. */
	(void)context;

	/* A write is kept whole. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		forms_clear(mock.written, &mock.written_count);
		for (index = 0; index < request->item_count; index++) {
			form_add(mock.written, &mock.written_count, request->items[index].type,
			         request->items[index].data, request->items[index].length);
		}

		/* The answer is given in the callback. */
		mock.writes++;
		(void)browser_view_clipboard_answer(view, request->id, mock.write_error, NULL, 0);
		return 0;
	}

	/* A cancel is counted. */
	if (request->operation == BROWSER_CLIPBOARD_CANCEL) {
		mock.cancels++;
		mock.cancel_id = request->id;
		return 0;
	}

	/* What was asked for, in its order. */
	mock.asked[0] = '\0';
	mock.type_count = 0;
	used = 0;
	for (index = 0; index < request->item_count; index++) {
		separator = "";
		if (index != 0)
			separator = " ";

		/* The type, after those before it, and kept for the answer. */
		used += (size_t)snprintf(mock.asked + used, sizeof(mock.asked) - used, "%s%s", separator, request->items[index].type);
		if (mock.type_count < FORMS_MAX) {
			snprintf(mock.types[mock.type_count], TYPE_MAX, "%s", request->items[index].type);
			mock.type_count++;
		}
	}

	/* The question: refused, held or answered with what the read gives. */
	if (request->operation == BROWSER_CLIPBOARD_ASK_READ) {
		mock.asks++;
		mock.ask_id = request->id;
		if (mock.ask_mode == MOCK_ASK_REFUSE)
			return ENOTSUP;
		if (mock.ask_mode == MOCK_ASK_ANSWER)
			mock_answer(view, request->id, mock.ask_error);
		return 0;
	}

	/* A read, held or answered at once. */
	mock.reads++;
	if (!mock.hold_read)
		mock_answer(view, request->id, 0);

	/* Succeeded: the read is answered, or held. */
	return 0;
}

/* Answers a read or a question with an error, or else with the offered forms of the types it asked for. */
static void
mock_answer(
	struct browser_view *view,
	uint64_t id,
	int error)
{
	struct browser_clipboard_item items[FORMS_MAX];
	size_t index;
	size_t at;
	size_t count;
	int same;

	/* An error carries no forms. */
	if (error != 0) {
		(void)browser_view_clipboard_answer(view, id, error, NULL, 0);
		return;
	}

	/* The offered forms of the types asked for, in the order asked. */
	count = 0;
	for (index = 0; index < mock.type_count; index++) {
		for (at = 0; at < mock.offered_count && count < FORMS_MAX; at++) {
			same = strcmp(mock.offered[at].type, mock.types[index]);
			if (same != 0)
				continue;

			/* The form goes into the answer. */
			items[count].type = mock.offered[at].type;
			items[count].data = (const char *)mock.offered[at].data;
			items[count].length = mock.offered[at].length;
			count++;
		}
	}

	/* Nothing of those types is an empty clipboard. */
	if (count == 0)
		(void)browser_view_clipboard_answer(view, id, ENOENT, NULL, 0);
	else
		(void)browser_view_clipboard_answer(view, id, 0, items, count);
}

/* The view's wake and frame wake: the test polls the view. */
static void
wake_cb(
	void *context)
{
	(void)context;
}

/* Frees the forms of a list. */
static void
forms_clear(
	struct form *forms,
	size_t *count)
{
	size_t index;

	/* Each copy of the bytes. */
	for (index = 0; index < *count; index++)
		free(forms[index].data);

	/* The list is empty. */
	*count = 0;
}

/* Adds a copy of a form to a list. */
static void
form_add(
	struct form *forms,
	size_t *count,
	const char *type,
	const void *data,
	size_t length)
{
	struct form *form;

	/* The list keeps as many as fit. */
	if (*count >= FORMS_MAX)
		return;

	/* The next place of the list. */
	form = &forms[*count];
	form->data = malloc(length + 1);
	if (form->data == NULL)
		return;

	/* The bytes, and a zero after them for printing. */
	if (length != 0)
		memcpy(form->data, data, length);

	/* The zero is not of the form. */
	form->data[length] = '\0';
	form->length = length;
	snprintf(form->type, sizeof(form->type), "%s", type);
	(*count)++;
}

/* Offers one text form to the next reads, after those offered. */
static void
offer(
	const char *type,
	const char *text)
{
	form_add(mock.offered, &mock.offered_count, type, text, strlen(text));
}

/* Offers what was written last to the next reads. */
static void
offer_written(void)
{
	size_t index;

	/* What was offered before goes. */
	forms_clear(mock.offered, &mock.offered_count);

	/* A copy of each written form. */
	for (index = 0; index < mock.written_count; index++) {
		form_add(mock.offered, &mock.offered_count, mock.written[index].type,
		         mock.written[index].data, mock.written[index].length);
	}
}

/* A focused view with the mock clipboard, of the caller's thread or of its own threads. */
static int
create_view(
	int threaded,
	void *stack_base,
	struct browser_view **out)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	/* The fonts of the tree. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The page's console and the mock clipboard. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;

	/* The view's size and how it fetches. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (threaded) {
		options.threading = BROWSER_THREADING_OWN;
		options.wake = wake_cb;
		options.frame_wake = wake_cb;
	}

	/* The view, with the focus. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;

	/* Keys go to it. */
	browser_view_focus(view, 1);
	*out = view;

	/* Succeeded: the view is ready. */
	return 0;
}

/* Writes a page into dir and loads it. */
static int
load_page(
	struct browser_view *view,
	const char *dir,
	const char *name,
	const char *html)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	FILE *file;
	size_t length;
	size_t wrote;
	int error;

	/* The page's file. */
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;

	/* The whole text. */
	length = strlen(html);
	wrote = fwrite(html, 1, length, file);
	fclose(file);
	if (wrote != length)
		return EIO;

	/* The page, loaded and laid out. */
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0)
		return error;

	/* Its scripts have run and it is laid out. */
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown. */
	return 0;
}

/* Presses and lets go of a key, and settles the view. */
static void
press(
	struct browser_view *view,
	const char *key,
	const char *code,
	uint32_t mods)
{
	(void)browser_view_key(view, key, code, NULL, 1, 0, mods);
	(void)browser_view_key(view, key, code, NULL, 0, 0, mods);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* A click of the left button, and settles the view. */
static void
click(
	struct browser_view *view,
	double x,
	double y)
{
	(void)browser_view_pointer_move(view, (float)x, (float)y, 0U);
	(void)browser_view_pointer_button(view, (float)x, (float)y, 0, 1, 0U);
	(void)browser_view_pointer_button(view, (float)x, (float)y, 0, 0, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Runs a view of its own threads until the page logged a line, at most about three seconds. */
static void
pump(
	struct browser_view *view,
	const char *line)
{
	const char *found;
	int turn;

	/* The callbacks run from browser_view_process. */
	for (turn = 0; turn < 300; turn++) {
		browser_view_process(view);
		found = strstr(output, line);
		if (found != NULL)
			return;

		/* The view's thread gets its turn. */
		(void)browser_view_settle(view, 10.0, BROWSER_SETTLE_LAYOUT);
		usleep(10000);
	}
}

/* Clears the console output and the mock's record of writes and reads. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
	forms_clear(mock.written, &mock.written_count);
	mock.writes = 0;
	mock.reads = 0;
	mock.asks = 0;
	mock.cancels = 0;
	mock.asked[0] = '\0';
}

/* Checks that the page logged exactly this line. */
static void
expect_line(
	const char *label,
	const char *line)
{
	const char *found;
	size_t length;

	/* A match counts when it is a whole line. */
	checks++;
	length = strlen(line);
	found = strstr(output, line);
	while (found != NULL) {
		if ((found == output || found[-1] == '\n') && found[length] == '\n') {
			printf("PASS %s\n", label);
			return;
		}

		/* The next match. */
		found = strstr(found + 1, line);
	}

	/* None was. */
	failures++;
	printf("FAIL %s: no line [%s] in [%s]\n", label, line, output);
}

/* Checks that the page logged nothing with this text. */
static void
expect_no(
	const char *label,
	const char *text)
{
	const char *found;

	/* One more check. */
	checks++;
	found = strstr(output, text);
	if (found == NULL) {
		printf("PASS %s\n", label);
		return;
	}

	/* The text is there. */
	failures++;
	printf("FAIL %s: [%s] has [%s]\n", label, output, text);
}

/* Checks two counts are the same. */
static void
expect_uint(
	const char *label,
	size_t got,
	size_t expected)
{
	checks++;
	if (got == expected) {
		printf("PASS %s\n", label);
		return;
	}

	/* They differ. */
	failures++;
	printf("FAIL %s: got %zu expected %zu\n", label, got, expected);
}

/* Checks two strings are the same. */
static void
expect_str(
	const char *label,
	const char *got,
	const char *expected)
{
	int differs;

	/* One more check. */
	checks++;
	differs = strcmp(got, expected);
	if (differs == 0) {
		printf("PASS %s\n", label);
		return;
	}

	/* They differ. */
	failures++;
	printf("FAIL %s: got [%s] expected [%s]\n", label, got, expected);
}

/* Checks the type and bytes of the form written at a place. */
static void
expect_written(
	const char *label,
	size_t at,
	const char *type,
	const void *data,
	size_t length)
{
	const struct form *form;
	int same_type;
	int same_bytes;

	/* One more check. */
	checks++;
	if (at >= mock.written_count) {
		failures++;
		printf("FAIL %s: %zu forms written\n", label, mock.written_count);
		return;
	}

	/* The form at the place. */
	form = &mock.written[at];
	same_type = strcmp(form->type, type);
	same_bytes = form->length == length && memcmp(form->data, data, length) == 0;
	if (same_type == 0 && same_bytes) {
		printf("PASS %s\n", label);
		return;
	}

	/* No form, or another one. */
	failures++;
	printf("FAIL %s: got %s [%s] (%zu bytes)\n", label, form->type, (const char *)form->data, form->length);
}

/* Runs the next step of the main page with a click, its write answered with write_error. */
static void
step(
	struct browser_view *view,
	int write_error)
{
	reset_capture();
	mock.write_error = write_error;
	click(view, 100.0, 40.0);
	mock.write_error = 0;
}

/* What a page sees of ClipboardItem and of a write without the person's activation. */
static void
test_load_checks(
	struct browser_view *view,
	const char *dir)
{
	int error;

	/* The page's lines of this load alone. */
	reset_capture();
	error = load_page(view, dir, "main.html", main_page_html);
	expect_uint("load", (size_t)error, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);

	/* The interface. */
	expect_line("fn", "fn function 1");
	expect_line("proto", "proto true,true,true,false");
	expect_line("tag", "tag [object ClipboardItem]");
	expect_line("noarg", "noarg TypeError: Failed to construct 'ClipboardItem': 1 argument required, but only 0 present.");
	expect_line("null", "null TypeError: Failed to construct 'ClipboardItem': Only objects can be converted to record<K,V> types");
	expect_line("num", "num TypeError: Failed to construct 'ClipboardItem': Only objects can be converted to record<K,V> types");
	expect_line("empty", "empty TypeError: Failed to construct 'ClipboardItem': Empty dictionary argument");
	expect_line("nonew",
	            "nonew TypeError: Failed to construct 'ClipboardItem': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
	expect_line("bad-name-kept", "bad [\"bad\"]");
	expect_line("case-kept", "case [\"Text/PLAIN\",\"TEXT/html; charset=utf-8\"]");
	expect_line("frozen", "frozen true,true");
	expect_line("supports", "sup true,true,true,true,true,true,false,false,false,false,false,false");
	expect_line("supports-noarg", "sup0 TypeError: Failed to execute 'supports' on 'ClipboardItem': 1 argument required, but only 0 present.");

	/* getType. */
	expect_line("gt-missing", "gtmiss REJ NotFoundError: Failed to execute 'getType' on 'ClipboardItem': The type was not found");
	expect_line("gt-case", "gtcase REJ NotFoundError: Failed to execute 'getType' on 'ClipboardItem': The type was not found");
	expect_line("gt-noarg", "gt0 REJ TypeError: Failed to execute 'getType' on 'ClipboardItem': 1 argument required, but only 0 present.");
	expect_line("gt-rejected", "gtrej REJ RangeError: no");
	expect_line("gt-string", "gt OK text/plain 1 x");
	expect_line("gt-blob", "gtweb OK c/d 1");
	expect_line("gt-number", "gtnum OK 5");
	expect_line("gt-object", "gto OK obj");

	/* write's arguments, then its permission. */
	expect_line("write-noarg", "w0 REJ TypeError: Failed to execute 'write' on 'Clipboard': 1 argument required, but only 0 present.");
	expect_line("write-null", "wnull REJ TypeError: Failed to execute 'write' on 'Clipboard': The provided value cannot be converted to a sequence.");
	expect_line("write-string", "wstr REJ TypeError: Failed to execute 'write' on 'Clipboard': The provided value cannot be converted to a sequence.");
	expect_line("write-blob", "wblob REJ TypeError: Failed to execute 'write' on 'Clipboard': The object must have a callable @@iterator property.");
	expect_line("write-element", "wbadel REJ TypeError: Failed to execute 'write' on 'Clipboard': Failed to convert value to 'ClipboardItem'.");
	expect_line("write-empty", "wempty OK undefined");
	expect_line("write-noact", "wnoact REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Write permission denied.");
	expect_line("writetext-noact", "wtnoact REJ NotAllowedError: Failed to execute 'writeText' on 'Clipboard': Write permission denied.");
	expect_line("read-refused", "read REJ NotAllowedError: Failed to execute 'read' on 'Clipboard': Read permission denied.");
	expect_line("readtext-refused", "readtext REJ NotAllowedError: Failed to execute 'readText' on 'Clipboard': Read permission denied.");
	expect_uint("noact-writes", mock.writes, 0U);
}

/* The steps of write, each with the person's activation. */
static void
test_write(
	struct browser_view *view)
{
	step(view, 0);
	expect_line("two", "two REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Support for multiple ClipboardItems is not implemented.");
	step(view, 0);
	expect_line("unsupported", "unsup REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type application/z not supported on write.");
	expect_uint("unsupported-writes", mock.writes, 0U);
	step(view, 0);
	expect_line("params",
	            "params REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type text/plain;charset=utf-8 not supported on write.");
	step(view, 0);
	expect_line("rejected", "rej REJ RangeError: no");
	step(view, 0);
	expect_line("mismatch",
	            "mism REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type text/plain does not match the blob's type text/html");
	step(view, 0);
	expect_line("mismatch-case", "mismcase OK undefined");
	expect_written("mismatch-case-form", 0, "text/plain", "x", 1);
	step(view, 0);
	expect_line("png-string",
	            "pngstr REJ DataError: Failed to execute 'write' on 'Clipboard': Failed to read or decode ClipboardItemData for type image/png.");
	step(view, 0);
	expect_line("png-broken",
	            "pngbad REJ DataError: Failed to execute 'write' on 'Clipboard': Failed to read or decode ClipboardItemData for type image/png.");
	expect_uint("png-broken-writes", mock.writes, 0U);

	/* Every kind of form in one write, the richest first. */
	step(view, 0);
	expect_line("full", "full OK undefined");
	expect_uint("full-count", mock.written_count, 4U);
	expect_written("full-html", 0, "text/html", "<b>h</b>", 8);
	expect_written("full-png", 1, "image/png", png_bytes, sizeof(png_bytes));
	expect_written("full-web", 2, "application/x-keiland-web-data", "{\"web\":{\"web a/b\":\"cust\"}}", 26);
	expect_written("full-plain", 3, "text/plain", "pl", 2);

	/* A value that comes late is still written. */
	step(view, 0);
	expect_line("slow", "slow OK undefined");
	expect_written("slow-form", 0, "text/plain", "slow", 4);

	/* One character for each byte of a web format (U+00E9 is C3 A9, written as U+00C3 U+00A9). */
	step(view, 0);
	expect_line("latin", "latin OK undefined");
	expect_written("latin-form", 0, "application/x-keiland-web-data", "{\"web\":{\"web x/y\":\"\xc3\x83\xc2\xa9\"}}", 26);

	/* Each click runs the next step. */
	step(view, 0);
	expect_line("svg", "svg OK undefined");
	expect_written("svg-form", 0, "image/svg+xml", "<svg/>", 6);
	step(view, EACCES);
	expect_line("fail", "fail REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Write permission denied.");
	step(view, 0);
	expect_line("writetext", "wt OK undefined");
	expect_uint("writetext-count", mock.written_count, 1U);
	expect_written("writetext-form", 0, "text/plain", "wt", 2);
}

/* What a copy's setData writes, and the same pasted back. */
static void
test_copy_paste(
	struct browser_view *view)
{
	static const char all[] = "text/html image/png application/x-keiland-web-data text/plain";

	/* Ctrl+C: the listener's data. */
	reset_capture();
	press(view, "c", "KeyC", BROWSER_MOD_CTRL);
	expect_uint("copy-count", mock.written_count, 3U);
	expect_written("copy-html", 0, "text/html", "<p>raw</p>", 10);
	expect_written("copy-web", 1, "application/x-keiland-web-data", "{\"event\":{\"application/x-foo\":\"FOO\"}}", 37);
	expect_written("copy-plain", 2, "text/plain", "pt", 2);

	/* Ctrl+V: the same, as it was set. */
	offer_written();
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_str("paste-asked", mock.asked, all);
	expect_line("paste-types", "ptypes [\"text/plain\",\"text/html\",\"application/x-foo\"]");
	expect_line("paste-plain", "d text/plain pt");
	expect_line("paste-html", "d text/html <p>raw</p>");
	expect_line("paste-own", "d application/x-foo FOO");
	expect_line("paste-items", "pitems [[\"string\",\"text/plain\"],[\"string\",\"text/html\"],[\"string\",\"application/x-foo\"]]");
	expect_line("paste-files", "pfiles 0");

	/* Ctrl+Shift+V: the text alone. */
	reset_capture();
	press(view, "V", "KeyV", BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	expect_str("shift-asked", mock.asked, "text/plain");
	expect_line("shift-types", "ptypes [\"text/plain\"]");
}

/* A picture, web data as other programs could write it, and a form longer than the limit. */
static void
test_pasted_forms(
	struct browser_view *view)
{
	char *large;

	/* A picture is a file named image.png. */
	forms_clear(mock.offered, &mock.offered_count);
	form_add(mock.offered, &mock.offered_count, "image/png", png_bytes, sizeof(png_bytes));
	offer("text/plain", "cap");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("png-types", "ptypes [\"text/plain\",\"Files\"]");
	expect_line("png-items", "pitems [[\"string\",\"text/plain\"],[\"file\",\"image/png\"]]");
	expect_line("png-file", "pfiles 1 image/png image.png 69");

	/* Web data that is not JSON is passed over. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("application/x-keiland-web-data", "{bad");
	offer("text/plain", "x");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("broken-types", "ptypes [\"text/plain\"]");

	/* A value that is no string is passed over, a type is lower case, and the plain text stays its own. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("application/x-keiland-web-data", "{\"event\":{\"a/b\":1,\"C/D\":\"ok\",\"text/plain\":\"no\"}}");
	offer("text/plain", "x");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("odd-types", "ptypes [\"text/plain\",\"c/d\"]");
	expect_line("odd-own", "d c/d ok");
	expect_line("odd-plain", "d text/plain x");

	/* A form longer than the limit makes the whole answer EFBIG: the paste has nothing, not even the plain text. */
	large = malloc(TOO_LONG);
	if (large == NULL) {
		failures++;
		printf("FAIL large: no memory\n");
		return;
	}

	/* Every byte of it is a letter. */
	memset(large, 'x', TOO_LONG);
	forms_clear(mock.offered, &mock.offered_count);
	form_add(mock.offered, &mock.offered_count, "text/html", large, TOO_LONG);
	offer("text/plain", "p");
	free(large);
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_uint("large-read", mock.reads, 1U);
	expect_line("large-no-types", "ptypes []");
	expect_no("large-no-data", "d text/");

	/* The next paste is as before. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "after");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	expect_line("after-large", "d text/plain after");
}

/* A page where only a form's control takes a paste asks for the text alone. */
static void
test_field(
	struct browser_view *view,
	const char *dir)
{
	int error;

	/* The page with the field. */
	error = load_page(view, dir, "field.html", field_page_html);
	expect_uint("field-load", (size_t)error, 0U);
	click(view, 50.0, 50.0);
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/html", "<b>no</b>");
	offer("text/plain", "field");
	reset_capture();
	press(view, "v", "KeyV", BROWSER_MOD_CTRL);
	press(view, "F5", "F5", 0U);
	expect_str("field-asked", mock.asked, "text/plain");
	expect_line("field-value", "ta field");
}

/* Copies with a form longer than the limit, and writes of a frame's Blobs. */
static void
test_edges(
	struct browser_view *view,
	const char *dir)
{
	int error;

	/* The page with the frame. */
	reset_capture();
	error = load_page(view, dir, "edge.html", edge_page_html);
	expect_uint("edge-load", (size_t)error, 0U);

	/* A copy whose text is too long writes nothing of it, and says so. */
	step(view, 0);
	expect_line("copy-long-text", "bigtext false");
	expect_uint("copy-long-text-writes", mock.writes, 0U);

	/* One whose HTML, or whose own type, is too long writes the others. */
	step(view, 0);
	expect_line("copy-long-html", "bightml true");
	expect_uint("copy-long-html-count", mock.written_count, 1U);
	expect_written("copy-long-html-plain", 0, "text/plain", "small", 5);
	step(view, 0);
	expect_line("copy-long-own", "bigown true");
	expect_uint("copy-long-own-count", mock.written_count, 2U);
	expect_written("copy-long-own-html", 0, "text/html", "h", 1);
	expect_written("copy-long-own-plain", 1, "text/plain", "small", 5);

	/* A frame's Blobs are written with their bytes, once the picture is decoded. */
	step(view, 0);
	pump(view, "frblob");
	expect_line("frame-blob-other", "foreign false");
	expect_line("frame-blob", "frblob OK undefined");
	expect_uint("frame-blob-count", mock.written_count, 4U);
	expect_written("frame-blob-html", 0, "text/html", "<b>x</b>", 8);
	expect_written("frame-blob-png", 1, "image/png", png_bytes, sizeof(png_bytes));
	expect_written("frame-blob-web", 2, "application/x-keiland-web-data", "{\"web\":{\"web a/b\":\"w\"}}", 23);
	expect_written("frame-blob-plain", 3, "text/plain", "str", 3);

	/* Their type is looked at, and getType gives them. */
	step(view, 0);
	expect_line("frame-blob-mismatch",
	            "frmism REJ NotAllowedError: Failed to execute 'write' on 'Clipboard': Type text/plain does not match the blob's type text/html");
	expect_uint("frame-blob-mismatch-writes", mock.writes, 0U);
	step(view, 0);
	expect_line("frame-blob-get", "frget OK 3");

	/* Another object is its string still. */
	step(view, 0);
	expect_line("object-value", "plainobj OK undefined");
	expect_written("object-value-plain", 0, "text/plain", "[object Object]", 15);
}

/*
 * Blobs written with the bytes they had, told apart from what a page put in
 * the way of them; a web format of 4 MiB, a paste of 10000 types and a copy
 * of 8000 take no long time.
 */
static void
test_blobs(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	char *types;
	size_t room;
	size_t used;
	size_t index;
	double seconds;

	/* The page. */
	view = open_page("blobs-load", dir, stack_base, "blobs.html", blob_page_html);
	if (view == NULL)
		return;

	/* A picture that is not a PNG, though it decodes. */
	step(view, 0);
	pump(view, "nopng ");
	expect_line("blob-no-png", "nopng REJ DataError: Failed to execute 'write' on 'Clipboard': Failed to read or decode ClipboardItemData for type image/png.");
	step(view, 0);
	pump(view, "gif ");
	expect_line("blob-gif", "gif REJ DataError: Failed to execute 'write' on 'Clipboard': Failed to read or decode ClipboardItemData for type image/png.");
	expect_uint("blob-gif-writes", mock.writes, 0U);

	/* What the page does to its bytes after the call is not written. */
	step(view, 0);
	pump(view, "mutate ");
	expect_line("blob-mutate", "mutate OK undefined");
	expect_written("blob-mutate-text", 1, "text/plain", "AAAA", 4);

	/* A name a page puts on a Blob stands for nothing: the Blob's own bytes are written. */
	step(view, 0);
	pump(view, "getter ");
	expect_line("blob-getter", "getter OK undefined");
	expect_written("blob-getter-text", 0, "text/plain", "zz", 2);

	/* A byte order mark goes, and a broken byte becomes U+FFFD. */
	step(view, 0);
	pump(view, "broken ");
	expect_line("blob-broken", "broken OK undefined");
	expect_written("blob-broken-text", 0, "text/plain", "a\xef\xbf\xbd" "b", 5);

	/* A web format of 4 MiB, one unit for each byte (its Blob made before). */
	step(view, 0);
	pump(view, "made ");
	expect_line("blob-made", "made 4194304");
	seconds = timed_step(view, "huge ");
	expect_line("blob-huge", "huge OK undefined");
	expect_uint("blob-huge-count", mock.written_count, 1U);
	if (mock.written_count == 1U)
		expect_uint("blob-huge-length", mock.written[0].length, 4U * 1024U * 1024U + strlen("{\"web\":{\"web a/b\":\"\"}}"));
	printf("note: 4 MiB web format %.3f s\n", seconds);
	expect_uint("blob-huge-time", seconds < 0.5, 1U);

	/* A copy of 8000 types, with the list of its items in use. */
	seconds = timed_step(view, "copied ");
	expect_line("blob-many", "many 8000 8000 v7999");
	expect_line("blob-again", "again z v1 a/1");
	expect_line("blob-cleared", "cleared |v2");
	printf("note: 8000 types %.3f s\n", seconds);
	expect_uint("blob-many-time", seconds < 0.5, 1U);

	/* A paste of 10000 types of web data gives the first 1000. */
	room = 32U + 10000U * 16U;
	types = malloc(room);
	if (types != NULL) {
		used = (size_t)snprintf(types, room, "{\"event\":{");
		for (index = 0; index < 10000U; index++)
			used += (size_t)snprintf(types + used, room - used, "%s\"t%zu\":\"v\"", index == 0 ? "" : ",", index);
		snprintf(types + used, room - used, "}}");
		forms_clear(mock.offered, &mock.offered_count);
		offer("application/x-keiland-web-data", types);
		free(types);
		reset_capture();
		ask_as(MOCK_ASK_ANSWER, 0);
		seconds = (double)clock() / CLOCKS_PER_SEC;
		press(view, "v", "KeyV", BROWSER_MOD_CTRL);
		pump(view, "count ");
		seconds = (double)clock() / CLOCKS_PER_SEC - seconds;
		expect_line("blob-paste-types", "count 1000 1000 v");
		printf("note: 10000 types pasted %.3f s\n", seconds);
		expect_uint("blob-paste-time", seconds < 1.0, 1U);
	}
	browser_view_destroy(view);
}

/* Clicks the button and waits for a line, and gives the seconds it took. */
static double
timed_step(
	struct browser_view *view,
	const char *line)
{
	struct timespec before;
	struct timespec after;

	clock_gettime(CLOCK_MONOTONIC, &before);
	step(view, 0);
	pump(view, line);
	clock_gettime(CLOCK_MONOTONIC, &after);

	/* Succeeded: the seconds. */
	return (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
}

/* A document in a secure context has ClipboardItem, and one that is not has none. */
static void
test_context(
	struct browser_view *view,
	const char *dir)
{
	struct server server;
	char url[64];
	int port;
	int error;

	/* A file is in one. */
	reset_capture();
	error = load_page(view, dir, "context.html", context_page_html);
	expect_uint("context-file-load", (size_t)error, 0U);
	expect_line("context-file", "context true,function,true,object");

	/* A server of this machine. */
	port = server_start(&server, "", context_page_html);
	expect_uint("context-server", (size_t)(port <= 0), 0U);
	if (port <= 0)
		return;

	/* 0.0.0.0 reaches this machine, and is not one of the names that are taken for it. */
	reset_capture();
	snprintf(url, sizeof(url), "http://0.0.0.0:%d/", port);
	error = browser_view_load(view, url);
	expect_uint("context-http-load", (size_t)error, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_line("context-http", "context false,undefined,false,undefined");

	/* The server ends. */
	server_stop(&server);
}

/* Starts a server of one page on the loopback address: its port, or 0 when it could not. */
static int
server_start(
	struct server *server,
	const char *headers,
	const char *body)
{
	struct sockaddr_in address;
	socklen_t size;
	int error;

	/* A socket of this machine, on a port the system gives. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	size = sizeof(address);
	server->headers = headers;
	server->body = body;
	server->listener = socket(AF_INET, SOCK_STREAM, 0);
	if (server->listener < 0)
		return 0;
	error = bind(server->listener, (struct sockaddr *)&address, size);
	if (error == 0)
		error = listen(server->listener, 8);
	if (error == 0)
		error = getsockname(server->listener, (struct sockaddr *)&address, &size);
	if (error == 0)
		error = pthread_create(&server->thread, NULL, serve_page, server);
	if (error != 0) {
		close(server->listener);
		return 0;
	}

	/* Succeeded: the port it listens on. */
	return (int)ntohs(address.sin_port);
}

/* Shuts a server's socket down, waits for its thread and closes the socket. */
static void
server_stop(
	struct server *server)
{
	(void)shutdown(server->listener, SHUT_RDWR);
	(void)pthread_join(server->thread, NULL);
	close(server->listener);
}

/* Answers every connection with the server's page, until the socket is shut down. */
static void *
serve_page(
	void *argument)
{
	const struct server *server;
	char request[4096];
	char head[256];
	size_t length;
	int peer;

	/* One connection at a time. */
	server = argument;
	length = strlen(server->body);
	for (;;) {
		peer = accept(server->listener, NULL, NULL);
		if (peer < 0)
			break;

		/* The request is not looked at. */
		if (read(peer, request, sizeof(request)) > 0) {
			snprintf(head, sizeof(head),
			         "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\n%sConnection: close\r\n\r\n",
			         length, server->headers);
			(void)send(peer, head, strlen(head), MSG_NOSIGNAL);
			(void)send(peer, server->body, length, MSG_NOSIGNAL);
		}

		/* The connection is over. */
		close(peer);
	}

	/* Nothing to give back. */
	return NULL;
}

/* A view of its own threads gives every form, both ways. */
static void
test_threads(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	int error;

	/* The view. */
	error = create_view(1, stack_base, &view);
	if (error != 0) {
		failures++;
		printf("FAIL create_view threads (%d)\n", error);
		return;
	}

	/* The load. */
	reset_capture();
	error = load_page(view, dir, "thread.html", thread_page_html);
	expect_uint("thread-load", (size_t)error, 0U);
	pump(view, "no line: only the load");

	/* The write. */
	reset_capture();
	(void)browser_view_pointer_move(view, 100.0F, 40.0F, 0U);
	(void)browser_view_pointer_button(view, 100.0F, 40.0F, 0, 1, 0U);
	(void)browser_view_pointer_button(view, 100.0F, 40.0F, 0, 0, 0U);
	pump(view, "tw OK");
	expect_line("thread-write", "tw OK undefined");
	expect_uint("thread-write-count", mock.written_count, 2U);
	expect_written("thread-write-html", 0, "text/html", "<i>t</i>", 8);
	expect_written("thread-write-plain", 1, "text/plain", "tp", 2);

	/* The paste of both. */
	offer_written();
	reset_capture();
	(void)browser_view_key(view, "v", "KeyV", NULL, 1, 0, BROWSER_MOD_CTRL);
	(void)browser_view_key(view, "v", "KeyV", NULL, 0, 0, BROWSER_MOD_CTRL);
	pump(view, "pfiles");
	expect_line("thread-paste-types", "ptypes [\"text/plain\",\"text/html\"]");
	expect_line("thread-paste-plain", "d text/plain tp");
	expect_line("thread-paste-html", "d text/html <i>t</i>");

	/* The view goes. */
	browser_view_destroy(view);
}

/* A new focused view showing a page; NULL, with a failed check, when it could not be made. */
static struct browser_view *
open_page(
	const char *label,
	const char *dir,
	void *stack_base,
	const char *name,
	const char *html)
{
	struct browser_view *view;
	int error;

	/* The view and its page, with nothing held from before. */
	ask_as(MOCK_ASK_REFUSE, 0);
	reset_capture();
	error = create_view(0, stack_base, &view);
	if (error == 0)
		error = load_page(view, dir, name, html);
	expect_uint(label, (size_t)error, 0U);
	if (error != 0)
		return NULL;

	/* Succeeded: the page is shown. */
	return view;
}

/* Sets what the mock does with the next questions, and holds no read. */
static void
ask_as(
	enum mock_ask mode,
	int error)
{
	mock.ask_mode = mode;
	mock.ask_error = error;
	mock.hold_read = 0;
}

/* Presses a key with the console's lines and the mock's counts cleared. */
static void
key_step(
	struct browser_view *view,
	const char *key,
	const char *code)
{
	reset_capture();
	press(view, key, code, 0U);
}

/* Checks how many questions and reads the mock got. */
static void
expect_counts(
	const char *label,
	unsigned asks,
	unsigned reads)
{
	char name[64];

	/* The questions, then the reads. */
	snprintf(name, sizeof(name), "%s-asks", label);
	expect_uint(name, mock.asks, asks);
	snprintf(name, sizeof(name), "%s-reads", label);
	expect_uint(name, mock.reads, reads);
}

#define READ_DENIED "r1 REJ NotAllowedError: Failed to execute 'readText' on 'Clipboard': Read permission denied."

/* The person lets the page read: it is asked once, then only read, without activation too. */
static void
test_read_grant(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	int error;

	/* Before anything is asked. */
	view = open_page("grant-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "hello");
	key_step(view, "q", "KeyQ");
	expect_line("grant-before", "q prompt");

	/* The first read asks. */
	ask_as(MOCK_ASK_ANSWER, 0);
	key_step(view, "1", "Digit1");
	expect_line("grant-first", "r1 OK hello");
	expect_counts("grant-first", 1U, 0U);
	expect_str("grant-types", mock.asked, "text/plain");
	key_step(view, "q", "KeyQ");
	expect_line("grant-state", "q granted");

	/* The next one only reads. */
	key_step(view, "1", "Digit1");
	expect_line("grant-second", "r1 OK hello");
	expect_counts("grant-second", 0U, 1U);

	/* A read of a page of the same origin, with no activation, and its state. */
	reset_capture();
	error = load_page(view, dir, "early.html", early_page_html);
	expect_uint("grant-early-load", (size_t)error, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_line("grant-early", "early OK hello");
	expect_line("grant-early-state", "eq granted");
	expect_counts("grant-early", 0U, 1U);
	browser_view_destroy(view);
}

/* A block, a closed question and an answer that asked nobody. */
static void
test_read_refusals(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	int error;
	int round;

	/* Blocked: asked once, and the page is not asked again until it is loaded again. */
	view = open_page("block-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "secret");
	ask_as(MOCK_ASK_ANSWER, EACCES);
	key_step(view, "1", "Digit1");
	expect_line("block-first", READ_DENIED);
	expect_counts("block-first", 1U, 0U);
	key_step(view, "q", "KeyQ");
	expect_line("block-state", "q denied");
	key_step(view, "1", "Digit1");
	expect_line("block-second", READ_DENIED);
	expect_counts("block-second", 0U, 0U);
	error = load_page(view, dir, "read.html", read_page_html);
	expect_uint("block-reload", (size_t)error, 0U);
	key_step(view, "q", "KeyQ");
	expect_line("block-reloaded-state", "q prompt");
	key_step(view, "1", "Digit1");
	expect_counts("block-reloaded", 1U, 0U);
	browser_view_destroy(view);

	/* Closed: still to be asked, until it was closed three times. */
	view = open_page("close-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	ask_as(MOCK_ASK_ANSWER, ECANCELED);
	for (round = 0; round < 3; round++) {
		key_step(view, "1", "Digit1");
		expect_line("close-read", READ_DENIED);
		expect_counts("close", 1U, 0U);
		key_step(view, "q", "KeyQ");
		if (round < 2)
			expect_line("close-state", "q prompt");
		else
			expect_line("close-state-third", "q denied");
	}

	/* No fourth question. */
	key_step(view, "1", "Digit1");
	expect_line("close-fourth", READ_DENIED);
	expect_counts("close-fourth", 0U, 0U);
	browser_view_destroy(view);

	/* An answer that is none of those leaves it unasked: no allowance. */
	view = open_page("unknown-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	ask_as(MOCK_ASK_ANSWER, EIO);
	key_step(view, "1", "Digit1");
	expect_line("unknown-read", READ_DENIED);
	key_step(view, "q", "KeyQ");
	expect_line("unknown-state", "q prompt");
	key_step(view, "1", "Digit1");
	expect_counts("unknown-again", 1U, 0U);
	browser_view_destroy(view);
}

/* What read gives: the forms in their order, the HTML cleaned or not, its options, and an empty clipboard. */
static void
test_read_forms(
	const char *dir,
	void *stack_base)
{
	static const char html[] =
		"<p class=k onclick=\"a()\">hi<script>s()</script><!--c--><a href=\" JavaScript:alert(1)\">l</a><a href=\"/ok\">o</a></p>"
		"<form action=\"javascript:x\"><b>in</b></form><iframe srcdoc=\"<b>x</b>\"></iframe><img src=i.png onerror=e()><meta content=m>";
	static const char clean[] = "<p class=\"k\">hi<!--c--><a>l</a><a href=\"/ok\">o</a></p><b>in</b><iframe></iframe><img src=\"i.png\">";
	static const char web[] = "{\"web\":{\"web a/b\":\"cu\\u00c3\\u00a9\",\"nope\":\"x\"},\"event\":{\"x/y\":\"ev\"}}";
	struct browser_view *view;
	char line[512];

	/* Every form on the clipboard. */
	view = open_page("forms-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "pl");
	form_add(mock.offered, &mock.offered_count, "image/png", png_bytes, sizeof(png_bytes));
	offer("text/html", html);
	offer("application/x-keiland-web-data", web);
	ask_as(MOCK_ASK_ANSWER, 0);

	/* The web formats, the text, the HTML without what could run, the picture. */
	key_step(view, "r", "KeyR");
	expect_str("forms-types", mock.asked, "text/html image/png application/x-keiland-web-data text/plain");
	expect_line("forms-item", "rdn 1 true [\"web a/b\",\"text/plain\",\"text/html\",\"image/png\"]");
	expect_line("forms-web", "rd web a/b|web a/b|4|cu\xc3\xa9");
	expect_line("forms-plain", "rd text/plain|text/plain|2|pl");
	snprintf(line, sizeof(line), "rd text/html|text/html|%zu|%s", sizeof(clean) - 1, clean);
	expect_line("forms-clean", line);
	expect_line("forms-png", "rd image/png|image/png|69");
	expect_line("forms-done", "rd OK done");

	/* Unsanitized, the HTML is as it was written. */
	key_step(view, "u", "KeyU");
	snprintf(line, sizeof(line), "un text/html|text/html|%zu|%s", sizeof(html) - 1, html);
	expect_line("forms-unsanitized", line);

	/* Wrong options ask for nothing. */
	key_step(view, "x", "KeyX");
	expect_line("forms-bad-options",
	            "x1 REJ TypeError: Failed to execute 'read' on 'Clipboard': The provided value is not of type 'ClipboardReadOptions'.");
	expect_line("forms-bad-unsanitized",
	            "x2 REJ NotAllowedError: Failed to execute 'read' on 'Clipboard': The unsanitized type text/plain is not supported.");
	expect_counts("forms-bad", 0U, 0U);

	/* Web data that is not JSON gives nothing of its own. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("application/x-keiland-web-data", "{bad");
	offer("text/plain", "x");
	key_step(view, "r", "KeyR");
	expect_line("forms-broken-web", "rdn 1 true [\"text/plain\"]");

	/* An empty clipboard: an empty text, and an item with no type. */
	forms_clear(mock.offered, &mock.offered_count);
	key_step(view, "1", "Digit1");
	expect_line("forms-empty-text", "r1 OK ");
	key_step(view, "r", "KeyR");
	expect_line("forms-empty-item", "rdn 1 true []");
	expect_line("forms-empty-done", "rd OK done");
	browser_view_destroy(view);
}

/* A question that waits: reads that join it, leaving the page, and the time limit of a read but none of a question. */
static void
test_read_waits(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	uint64_t asked;
	int turn;
	int error;

	/* Three reads at once ask one question; allowed, the others are read in turn. */
	view = open_page("waits-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "three");
	ask_as(MOCK_ASK_HOLD, 0);
	key_step(view, "c", "KeyC");
	expect_counts("together", 1U, 0U);
	expect_no("together-waits", " OK ");
	mock_answer(view, mock.ask_id, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_line("together-first", "c1 OK three");
	expect_line("together-second", "c2 OK three");
	expect_line("together-third", "c3 OK three");
	expect_counts("together-allowed", 1U, 2U);
	browser_view_destroy(view);

	/* Closed, all three are refused. */
	view = open_page("waits-close-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	ask_as(MOCK_ASK_HOLD, 0);
	key_step(view, "c", "KeyC");
	mock_answer(view, mock.ask_id, ECANCELED);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_line("closed-first", "c1 REJ NotAllowedError: Failed to execute 'readText' on 'Clipboard': Read permission denied.");
	expect_line("closed-third", "c3 REJ NotAllowedError: Failed to execute 'readText' on 'Clipboard': Read permission denied.");
	expect_counts("closed", 1U, 0U);
	browser_view_destroy(view);

	/* A page left while the question waits: it is cancelled once, and a late answer does nothing. */
	view = open_page("leave-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	ask_as(MOCK_ASK_HOLD, 0);
	key_step(view, "1", "Digit1");
	asked = mock.ask_id;
	reset_capture();
	error = load_page(view, dir, "read.html", read_page_html);
	expect_uint("leave-reload", (size_t)error, 0U);
	expect_uint("leave-cancels", mock.cancels, 1U);
	expect_uint("leave-cancel-id", (size_t)mock.cancel_id, (size_t)asked);
	mock_answer(view, asked, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_no("leave-nothing", "r1 ");
	key_step(view, "q", "KeyQ");
	expect_line("leave-state", "q prompt");
	browser_view_destroy(view);

	/* A read the program does not answer is given up after its time limit. */
	view = open_page("timeout-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	offer("text/plain", "t");
	ask_as(MOCK_ASK_ANSWER, 0);
	key_step(view, "1", "Digit1");
	mock.hold_read = 1;
	key_step(view, "1", "Digit1");
	pump(view, "r1 REJ");
	expect_line("timeout-refused", READ_DENIED);
	expect_counts("timeout", 0U, 1U);
	expect_uint("timeout-cancels", mock.cancels, 1U);
	browser_view_destroy(view);

	/* A question has no time limit. */
	view = open_page("patient-load", dir, stack_base, "read.html", read_page_html);
	if (view == NULL)
		return;
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "late");
	ask_as(MOCK_ASK_HOLD, 0);
	key_step(view, "1", "Digit1");
	for (turn = 0; turn < 32; turn++) {
		usleep(100000);
		browser_view_process(view);
	}

	/* Still waiting, then answered. */
	expect_no("patient-waits", "r1 ");
	expect_uint("patient-cancels", mock.cancels, 0U);
	mock_answer(view, mock.ask_id, 0);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	expect_line("patient-answered", "r1 OK late");
	browser_view_destroy(view);
}

/* A sandboxed frame reads only when its allow attribute lets it, and a frame taken away cancels its question. */
static void
test_read_frames(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;

	/* Without the attribute the policy refuses it, with it the person is asked. */
	view = open_page("frames-load", dir, stack_base, "frames.html", frames_page_html);
	if (view == NULL)
		return;
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "sb");
	ask_as(MOCK_ASK_ANSWER, 0);
	reset_capture();
	click(view, 50.0, 120.0);
	expect_line("frames-blocked",
	            "a REJ Failed to execute 'readText' on 'Clipboard': The Clipboard API has been blocked because of a permissions policy applied to the current document.");
	expect_counts("frames-blocked", 0U, 0U);
	reset_capture();
	click(view, 50.0, 220.0);
	expect_line("frames-allowed", "b OK sb");
	expect_counts("frames-allowed", 1U, 0U);
	browser_view_destroy(view);

	/* A frame taken away while its question waits. */
	view = open_page("removed-load", dir, stack_base, "removed.html", removed_page_html);
	if (view == NULL)
		return;
	ask_as(MOCK_ASK_HOLD, 0);
	reset_capture();
	click(view, 50.0, 120.0);
	pump(view, "no line: only the timer");
	expect_counts("removed", 1U, 0U);
	expect_uint("removed-cancels", mock.cancels, 1U);
	browser_view_destroy(view);
}

/* A document whose Permissions-Policy allows no one to read is refused without a question. */
static void
test_read_policy(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	struct server server;
	char url[64];
	int port;
	int error;

	/* The server of the page and its header. */
	port = server_start(&server, "Permissions-Policy: clipboard-read=()\r\n", policy_page_html);
	expect_uint("policy-server", (size_t)(port <= 0), 0U);
	if (port <= 0)
		return;

	/* A view, then the page of the server. */
	view = open_page("policy-load", dir, stack_base, "read.html", read_page_html);
	if (view != NULL) {
		ask_as(MOCK_ASK_ANSWER, 0);
		reset_capture();
		snprintf(url, sizeof(url), "http://127.0.0.1:%d/", port);
		error = browser_view_load(view, url);
		expect_uint("policy-http-load", (size_t)error, 0U);
		(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
		expect_line("policy-refused",
		            "pp NotAllowedError: Failed to execute 'readText' on 'Clipboard': The Clipboard API has been blocked because of a permissions policy applied to the current document.");
		expect_counts("policy", 0U, 0U);
		browser_view_destroy(view);
	}

	/* The server ends. */
	server_stop(&server);
}

/* A view of its own threads asks and reads the same way. */
static void
test_read_threads(
	const char *dir,
	void *stack_base)
{
	struct browser_view *view;
	int error;

	/* The view. */
	error = create_view(1, stack_base, &view);
	if (error != 0) {
		failures++;
		printf("FAIL create_view read threads (%d)\n", error);
		return;
	}

	/* The load. */
	reset_capture();
	error = load_page(view, dir, "read.html", read_page_html);
	expect_uint("thread-read-load", (size_t)error, 0U);
	pump(view, "no line: only the load");

	/* The read asks, and gives what it was answered. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "tr");
	ask_as(MOCK_ASK_ANSWER, 0);
	reset_capture();
	(void)browser_view_key(view, "1", "Digit1", NULL, 1, 0, 0U);
	(void)browser_view_key(view, "1", "Digit1", NULL, 0, 0, 0U);
	pump(view, "r1 ");
	expect_line("thread-read", "r1 OK tr");
	expect_counts("thread-read", 1U, 0U);

	/* The view goes. */
	browser_view_destroy(view);
}

/*
 * A page that reads as it is left asks and reads nothing, and the page shown
 * after it, or after a load that fails, reads as before: in a view of the
 * caller's thread or of its own.
 */
static void
test_read_leaving(
	const char *dir,
	void *stack_base,
	int threaded)
{
	struct browser_view *view;
	char url[PATH_MAX_LEN + 32];
	int error;

	/* The page that reads as it goes. */
	ask_as(MOCK_ASK_HOLD, 0);
	reset_capture();
	error = create_view(threaded, stack_base, &view);
	if (error == 0)
		error = load_page(view, dir, "leaving.html", leaving_page_html);
	expect_uint("leaving-load", (size_t)error, 0U);
	if (error != 0)
		return;
	pump(view, "no line: only the load");

	/* Left: nothing asked. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/plain", "kept");
	reset_capture();
	error = load_page(view, dir, "read.html", read_page_html);
	expect_uint("leaving-next-load", (size_t)error, 0U);
	pump(view, "no line: only the load");
	expect_counts("leaving", 0U, 0U);

	/* The page shown after it asks as any page does. */
	ask_as(MOCK_ASK_ANSWER, 0);
	reset_capture();
	(void)browser_view_key(view, "1", "Digit1", NULL, 1, 0, 0U);
	(void)browser_view_key(view, "1", "Digit1", NULL, 0, 0, 0U);
	pump(view, "r1 ");
	expect_line("leaving-next-read", "r1 OK kept");
	expect_counts("leaving-next", 1U, 0U);

	/* Back to the page kept, which reads again; left again, although allowed, it reads nothing. */
	reset_capture();
	error = browser_view_go(view, -1);
	expect_uint("leaving-back", (size_t)error, 0U);
	pump(view, "no line: only the step back");
	reset_capture();
	(void)browser_view_key(view, "1", "Digit1", NULL, 1, 0, 0U);
	(void)browser_view_key(view, "1", "Digit1", NULL, 0, 0, 0U);
	pump(view, "r1 ");
	expect_line("leaving-shown-again", "r1 OK kept");
	expect_counts("leaving-shown-again", 0U, 1U);
	reset_capture();
	error = load_page(view, dir, "read.html", read_page_html);
	expect_uint("leaving-again-load", (size_t)error, 0U);
	pump(view, "no line: only the load");
	expect_counts("leaving-again", 0U, 0U);

	/* A load that fails leaves the page shown, which reads still. */
	snprintf(url, sizeof(url), "file://%s/missing.html", dir);
	(void)browser_view_load(view, url);
	pump(view, "no line: only the failure");
	reset_capture();
	(void)browser_view_key(view, "1", "Digit1", NULL, 1, 0, 0U);
	(void)browser_view_key(view, "1", "Digit1", NULL, 0, 0, 0U);
	pump(view, "r1 ");
	expect_line("leaving-failed-load", "r1 OK kept");
	browser_view_destroy(view);
}

/*
 * The HTML read holds nothing that runs, however a page parses it, and keeps
 * a newline a parse of its own would drop.
 */
static void
test_read_cleaned(
	const char *dir,
	void *stack_base)
{
	static const char pre[] = "<pre>\n\ncode</pre>";
	struct browser_view *view;
	double plain;
	double deep;
	char label[32];
	size_t index;

	/* The page that parses what it reads. */
	view = open_page("cleaned-load", dir, stack_base, "cleaned.html", cleaned_page_html);
	if (view == NULL)
		return;
	ask_as(MOCK_ASK_ANSWER, 0);

	/* Each of them, read and parsed again. */
	for (index = 0; index < sizeof(risky_html) / sizeof(risky_html[0]); index++) {
		forms_clear(mock.offered, &mock.offered_count);
		offer("text/html", risky_html[index]);
		key_step(view, "1", "Digit1");
		snprintf(label, sizeof(label), "cleaned-%zu", index);
		expect_line(label, "left []");
		snprintf(label, sizeof(label), "cleaned-read-%zu", index);
		expect_line(label, "html OK read");
	}

	/* The newline at the start of a preformatted block stays. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/html", pre);
	key_step(view, "1", "Digit1");
	expect_line("cleaned-pre", "pre <pre>\n\ncode</pre>");

	/* Text elements deep inside take about the time of the same tree without them. */
	plain = read_long(view, "<div>", "<style>x</style>", "", 1500);
	expect_line("cleaned-long-plain", "long OK read true");
	deep = read_long(view, "<div>", "<style><</style>", "", 1500);
	expect_line("cleaned-long-deep", "long OK read true");
	expect_uint("cleaned-long-deep-time", deep <= plain * 3 + 0.5, 1);
	plain = read_long(view, "<g>", "", "x", 3000);
	expect_line("cleaned-long-groups", "long OK read true");
	deep = read_long(view, "<style>", "", "x", 3000);
	expect_line("cleaned-long-styles", "long OK read true");
	expect_uint("cleaned-long-styles-time", deep <= plain * 3 + 0.5, 1);
	browser_view_destroy(view);
}

/*
 * Reads HTML of depth times open, then depth times fill, then twenty times depth
 * of tail; an open other than <div> goes inside <svg>.  Returns the seconds it took.
 */
static double
read_long(
	struct browser_view *view,
	const char *open,
	const char *fill,
	const char *tail,
	size_t depth)
{
	struct timespec before;
	struct timespec after;
	char *html;
	size_t room;
	size_t used;
	size_t index;

	/* Room for the start, each part's repeats and the end. */
	room = 8 + depth * (strlen(open) + strlen(fill) + 20 * strlen(tail)) + 1;
	html = malloc(room);
	if (html == NULL)
		return 0;

	/* The elements inside svg are foreign ones. */
	used = 0;
	if (strcmp(open, "<div>") != 0)
		used += (size_t)snprintf(html, room, "<svg>");

	/* The nesting, what it holds, and the text at the bottom. */
	for (index = 0; index < depth; index++)
		used += (size_t)snprintf(html + used, room - used, "%s", open);
	for (index = 0; index < depth; index++)
		used += (size_t)snprintf(html + used, room - used, "%s", fill);
	for (index = 0; index < 20 * depth; index++)
		used += (size_t)snprintf(html + used, room - used, "%s", tail);
	html[used] = '\0';

	/* The read, timed. */
	forms_clear(mock.offered, &mock.offered_count);
	offer("text/html", html);
	free(html);
	clock_gettime(CLOCK_MONOTONIC, &before);
	key_step(view, "2", "Digit2");
	clock_gettime(CLOCK_MONOTONIC, &after);

	/* Succeeded: the seconds. */
	return (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
}
