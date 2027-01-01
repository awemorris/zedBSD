/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for what a copy and a cut put on the clipboard as text/html
 * beside the text, and for what a paste of text/html puts into an editing
 * host, with a mock clipboard that keeps the last write and answers a read
 * with what the case gives (or with that write).
 *
 * The copy cases check what the written HTML holds and does not hold; the
 * paste cases check the page's report of the field and the events, printed by
 * F5; the safety cases check that no script of what was pasted ran and that
 * nothing that could run is left, reported by F8; and the large pastes are
 * judged by the elements they leave in the field (the count key), F9 telling
 * the events alone.  Their times are only printed: a run that does not end is
 * stopped by the script.
 *
 *   browser-editing-paste-html-host-test BUILD_DIR
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Settle duration in milliseconds and buffer capacities. */
#define SETTLE_MS	2000.0
#define OUTPUT_MAX	262144
#define PATH_MAX_LEN	512
#define KEPT_MAX	8
#define TYPE_MAX	64
#define WANT_MAX	8

/* The paragraphs of the large paste (each with four elements), of the huge one, and the depth of the nested one. */
#define LARGE_PARAGRAPHS	1250
#define HUGE_PARAGRAPHS		25000
#define NESTED_DEPTH		5000

/* The longest a large and a huge paste may take, in milliseconds. */

/* One copy or cut: the key that sets the page up, what the written HTML has and lacks, the written text and the page's report. */
struct copy_case {
	const char *label;
	const char *key;
	const char *command;
	const char *has[WANT_MAX];
	const char *lacks[WANT_MAX];
	const char *plain;
	const char *report;
};

/*
 * One paste: the key that sets the page up, the HTML (its length when it holds
 * a NUL, else 0) and the text on the clipboard (NULL: none), whether Shift is
 * held, and the page's report.
 */
struct paste_case {
	const char *label;
	const char *key;
	const char *html;
	size_t length;
	const char *plain;
	int shift;
	const char *report;
};

/* A case of HTML made of repeated pieces: the pieces, the field's text length after, and the elements it holds then. */
struct piece {
	const char *text;
	size_t count;
};
struct amplifying_case {
	const char *label;
	struct piece pieces[5];
	const char *length;
	const char *elements;
};

/* One dangerous HTML: nothing of it may run, and nothing that could is left. */
struct safety_case {
	const char *label;
	const char *html;
	size_t length;
};

/* What is written on the clipboard by the last write. */
static struct {
	char type[TYPE_MAX];
	char *data;
	size_t length;
} kept[KEPT_MAX];
static size_t kept_count;
static unsigned writes;

/* Console output captured for the active test case. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* Test counters for checks executed and failures observed. */
static unsigned checks;
static unsigned failures;

static void console_cb(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int clipboard_cb(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
static const char *kept_data(const char *type);
static void kept_clear(void);
static int create_view(void *stack_base, struct browser_view **out);
static int write_file(const char *path, const char *content);
static int load_page(struct browser_view *view, const char *dir, const char *name, const char *html);
static int send_key(struct browser_view *view, const char *key, const char *code, const char *text, uint32_t mods);
static void reset_capture(void);
static void expect_true(const char *label, int truth, const char *got);
static void expect_str(const char *label, const char *got, const char *expected);
static void run_copy_case(struct browser_view *view, const struct copy_case *wanted);
static int put_clipboard(const char *html, size_t length, const char *plain);
static void run_paste_case(struct browser_view *view, const struct paste_case *wanted);
static void run_transfer_case(struct browser_view *view, const struct paste_case *wanted);
static void run_safety_case(struct browser_view *view, const struct safety_case *wanted);
static void run_round_trip(struct browser_view *view);
static void run_large_case(struct browser_view *view, const char *label, const char *html, const char *length, const char *elements);
static void run_attributed_case(struct browser_view *view, const char *label, size_t elements, size_t attributes, size_t last,
    const char *length, const char *counts);
static void run_refused_case(struct browser_view *view, const char *label, const char *key, const char *report);
static void run_undo_case(struct browser_view *view);
static char *paragraphs(size_t count);
static char *repeated(const struct piece *pieces, size_t count);
static void run_amplifying_case(struct browser_view *view, const struct amplifying_case *wanted);
static char *nested(size_t depth);

/*
 * The page: a case key writes #src and selects in it; F5 reports what #src
 * holds.  The body draws in 16px monospace, black, so that the computed
 * values written by a copy are known.
 */
static const char copy_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>body{margin:0;font:16px/20px monospace}</style></head><body>"
	"<div id=src contenteditable></div>"
	"<iframe id=fr srcdoc=\"<img src=rel.png>x\"></iframe>"
	"<script>"
	"var src=document.getElementById('src');"
	"function select(a,b,c,d){var s=getSelection(),r=document.createRange();r.setStart(a,b);r.setEnd(c,d);s.removeAllRanges();s.addRange(r);}"
	"function all(){select(src,0,src,src.childNodes.length);}"
	"function make(html){src.innerHTML=html;src.focus();}"
	"function text(id){return document.getElementById(id).firstChild;}"
	"var cases={"
	"  format:function(){make('foo<b>bar</b>baz');all();},"
	"  inside:function(){make('<b id=q>barbaz</b>');select(text('q'),1,text('q'),3);},"
	"  heading:function(){make('<h2 id=h>foo bar</h2>');select(text('h'),4,text('h'),7);},"
	"  oneItem:function(){make('<ul><li id=p>foo bar</li><li>q</li></ul>');select(text('p'),4,text('p'),7);},"
	"  wholeItem:function(){make('<ul><li id=p>foo</li><li>q</li></ul>');select(text('p'),0,text('p'),3);},"
	"  cells:function(){make('<table><tbody><tr><td id=p>ab</td><td id=r>cd</td></tr></tbody></table>');select(text('p'),1,text('r'),1);},"
	"  oneCell:function(){make('<table><tbody><tr><td id=p>abcd</td></tr></tbody></table>');select(text('p'),1,text('p'),3);},"
	"  unshown:function(){make('a<script>SCR1</' + 'script><style>i{}/*STY1*/</style><!--COM1--><span style=\"display:none\">NONE1</span>'+"
	"    '<span style=\"visibility:hidden\">HID1</span><noscript>NOS1</noscript><template>TPL1</template>z');all();},"
	"  handlers:function(){make('<a href=\"http://x/y\" onclick=\"1\" nonce=\"n1\" data-q=\"1&lt;2\">l</a>');all();},"
	"  picture:function(){make('<img alt=q src=\"data:image/gif;base64,R0lGODlhAQABAAAAACw=\">');all();},"
	"  caret:function(){make('abc');select(src.firstChild,1,src.firstChild,1);},"
	"  cut:function(){make('ab<b>cd</b>ef');select(src.firstChild,1,src.lastChild,1);},"
	"  lineEnd:function(){make('<p id=a>foo</p><p id=b>bar</p>');select(text('a'),0,text('b'),0);},"
	"  slotted:function(){make('<div id=h>UNSLOTTED<span slot=s>slot1</span></div>');"
	"    document.getElementById('h').attachShadow({mode:'open'}).innerHTML='<slot name=s></slot>';all();},"
	"  media:function(){make('a<video>NOVIDEO<source src=\"v.mp4\"></video><canvas>NOCANVAS</canvas><audio controls>NOAUDIO</audio>z');all();},"
	"  frame:function(){var f=document.getElementById('fr'),d=f.contentDocument;f.contentWindow.focus();d.getSelection().selectAllChildren(d.body);}"
	"};"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log(src.innerHTML);}"
	"  else if(cases[e.key]){e.preventDefault();cases[e.key]();}"
	"},true);"
	"</script></body></html>";

/* The computed values a copy writes for plain text of the page. */
#define PLAIN_STYLE	"color: rgb(0, 0, 0); font-family: monospace; font-size: 16px; font-weight: 400; font-style: normal;"

/*
 * The paste page: a case key fills #dst (a rich host), #po (a plaintext-only
 * one) or #ta and places the caret; F5 reports the field and the input events,
 * F8 whether a script ran and what that could run is left in #dst and in a
 * parse of what it writes, F9 the events alone.
 */
static const char paste_page_html[] =
	"<!doctype html><html><head><meta charset=utf-8>"
	"<style>body{margin:0;font:16px/20px monospace}</style></head><body>"
	"<div id=dst contenteditable></div><div id=po contenteditable=plaintext-only></div><textarea id=ta></textarea>"
	"<script>"
	"var marked=0,events=[],cancel='',field;"
	"var dst=document.getElementById('dst'),po=document.getElementById('po'),ta=document.getElementById('ta');"
	"function caret(node,offset){getSelection().collapse(node,offset);}"
	"function first(e){while(e.firstChild)e=e.firstChild;return e;}"
	"function choose(html,from,start,to,end){field=dst;dst.innerHTML=html;dst.focus();"
	"  getSelection().setBaseAndExtent(first(document.getElementById(from)),start,first(document.getElementById(to)),end);}"
	"function set(html,id,offset){field=dst;dst.innerHTML=html;dst.focus();var e=id?document.getElementById(id):dst;var t=first(e);caret(t,offset);}"
	"var cases={"
	"  mid:function(){set('<div id=a>abcd</div>','a',2);},"
	"  end:function(){set('<div id=a>abcd</div>','a',4);},"
	"  start:function(){set('<div id=a>abcd</div>','a',0);},"
	"  bold:function(){set('<p><b id=q>abcd</b></p>','q',2);},"
	"  empty:function(){set('<p id=a><br></p>','a',0);},"
	"  part:function(){choose('<div id=a>abcdef</div>','a',2,'a',4);},"
	"  whole:function(){choose('<div id=a>abcdef</div>','a',0,'a',6);},"
	"  across:function(){choose('<p id=a>abc</p><p id=q>def</p>','a',1,'q',2);},"
	"  boldPart:function(){choose('<p>ab<b id=q>cd</b>ef</p>','q',0,'q',2);},"
	"  refusePart:function(){choose('<div id=a>abcdef</div>','a',2,'a',4);cancel='beforeinput';},"
	"  item:function(){set('<ul><li id=a>abcd</li></ul>','a',2);},"
	"  refuseInput:function(){set('<div id=a>abcd</div>','a',2);cancel='beforeinput';},"
	"  refusePaste:function(){set('<div id=a>abcd</div>','a',2);cancel='paste';},"
	"  plain:function(){field=po;po.textContent='abcd';po.focus();caret(po.firstChild,2);},"
	"  area:function(){field=ta;ta.value='abcd';ta.focus();ta.setSelectionRange(2,2);}"
	"};"
	"function audit(root,found){var all=root.querySelectorAll('*'),i,j,e,a,v;"
	"  for(i=0;i<all.length;i++){e=all[i];"
	"    if(/^(script|style|object|embed|template|noscript|meta|base|link)$/i.test(e.localName)||e.localName.indexOf('-')>=0)found.push(e.localName);"
	"    for(j=0;j<e.attributes.length;j++){a=e.attributes[j];v=a.value.toLowerCase().replace(/[\\x00-\\x20]/g,'');"
	"      if(/^on|^is$|^srcdoc$/i.test(a.name))found.push(a.name);"
	"      if(/^(href|src|action|formaction|xlink:href|srcset|poster|to|values)$/i.test(a.name)&&/^(javascript|vbscript|data:text)/.test(v))found.push(a.name+'='+v.slice(0,20));"
	"      if(a.name==='style'&&/url\\(|\\\\|behavior|binding|expression\\(/.test(v))found.push('style='+v.slice(0,40));}}"
	"  return found;}"
	"function report(){return (field===ta?ta.value:field.innerHTML)+' ~ '+events.join(' ');}"
	"var before='none',after='none',clip=null;"
	"function told(d){if(d===null||d==='none')return String(d);if(!(d instanceof DataTransfer))return 'other';"
	"  d.setData('text/plain','changed');return Array.from(d.types).join(',')+'|'+d.getData('text/plain')+'|'+d.getData('text/html');}"
	"function transfers(){return 'same='+(before===after)+' clip='+(clip===null?'null':clip===before?'shared':clip.types.length)+' b='+told(before)+' i='+told(after);}"
	"addEventListener('keydown',function(e){"
	"  if(e.key==='F5'){e.preventDefault();console.log(report());}"
	"  else if(e.key==='F9'){e.preventDefault();console.log(events.join(' '));}"
	"  else if(e.key==='F4'){e.preventDefault();console.log(dst.textContent.length);}"
	"  else if(e.key==='count'){e.preventDefault();console.log([['b','b'],['i','i'],['p','p'],['div','div'],['span','span'],['b-div',':scope b div'],['div-p',':scope div p'],['styled','[style]'],['h2','h2'],['li','li'],['td','td']]"
	"    .map(function(n){return n[0]+'='+dst.querySelectorAll(n[1]).length;}).join(' '));}"
	"  else if(e.key==='F7'){e.preventDefault();console.log(transfers());}"
	"  else if(e.key==='F8'){e.preventDefault();var found=audit(dst,[]);audit(new DOMParser().parseFromString(dst.innerHTML,'text/html').body,found);"
	"    console.log('marked='+marked+' bad='+found.join(','));}"
	"  else if(cases[e.key]){e.preventDefault();events=[];cancel='';marked=0;before='none';after='none';clip=null;cases[e.key]();}"
	"},true);"
	"addEventListener('beforeinput',function(e){before=e.dataTransfer;events.push('B:'+e.inputType+':'+e.data);if(cancel==='beforeinput')e.preventDefault();},true);"
	"addEventListener('input',function(e){after=e.dataTransfer;events.push('I:'+e.inputType+':'+e.data);},true);"
	"addEventListener('paste',function(e){clip=e.clipboardData;if(cancel==='paste')e.preventDefault();},true);"
	"</script></body></html>";

/* The events of a paste into a rich host, and of one into a plain field. */
#define RICH_EVENTS	" ~ B:insertFromPaste:null I:insertFromPaste:null"

/* The pastes. */
static const struct paste_case paste_cases[] = {
	{ "inline", "mid", "<b>bar</b>", 0U, "bar", 0, "<div id=\"a\">ab<b>bar</b>cd</div>" RICH_EVENTS },
	{ "inline-text", "mid", "foo<b>bar</b>baz", 0U, "foobarbaz", 0, "<div id=\"a\">abfoo<b>bar</b>bazcd</div>" RICH_EVENTS },
	{ "inline-out-of-format", "bold", "x<i>y</i>", 0U, "xy", 0, "<p><b id=\"q\">ab</b>x<i>y</i><b>cd</b></p>" RICH_EVENTS },
	{ "blocks-mid", "mid", "<p>1</p><p>2</p>", 0U, "1\n2", 0, "<div id=\"a\">ab1</div><div id=\"a\">2cd</div>" RICH_EVENTS },
	{ "blocks-end", "end", "<p>1</p><p>2</p>", 0U, "1\n2", 0, "<div id=\"a\">abcd1</div><p>2</p>" RICH_EVENTS },
	{ "blocks-start", "start", "<p>1</p><p>2</p>", 0U, "1\n2", 0, "<p>1</p><div id=\"a\">2abcd</div>" RICH_EVENTS },
	{ "one-paragraph", "mid", "<p>1</p>", 0U, "1", 0, "<div id=\"a\">ab1cd</div>" RICH_EVENTS },
	{ "heading", "mid", "<h1>1</h1>", 0U, "1", 0, "<div id=\"a\">ab</div><h1>1</h1><div id=\"a\">cd</div>" RICH_EVENTS },
	{ "list", "mid", "<ul><li>1</li></ul>", 0U, "1", 0, "<div id=\"a\">ab</div><ul><li>1</li></ul><div id=\"a\">cd</div>" RICH_EVENTS },
	{ "empty-paragraph", "empty", "<p>1</p><p>2</p>", 0U, "1\n2", 0, "<p>1</p><p>2</p>" RICH_EVENTS },
	{ "list-into-item", "item", "<ul><li>1</li><li>2</li></ul>", 0U, "1\n2", 0,
	  "<ul><li id=\"a\">ab</li><li>1</li><li>2</li><li>cd</li></ul>" RICH_EVENTS },
	{ "list-text-into-item", "item", "<ul>le<b>ad</b> more<li>1</li> <i>t</i>ail</ul>", 0U, "lead more\n1\ntail", 0,
	  "<ul><li id=\"a\">ab</li><li>le<b>ad</b> more</li><li>1</li><li><i>t</i>ail</li><li>cd</li></ul>" RICH_EVENTS },
	{ "list-in-list-into-item", "item", "<ul><li>1</li><ul><li>2</li></ul><li>3</li></ul>", 0U, "1\n2\n3", 0,
	  "<ul><li id=\"a\">ab</li><li>1</li><ul><li>2</li></ul><li>3</li><li>cd</li></ul>" RICH_EVENTS },
	{ "two-into-item", "item", "<p>1</p><p>2</p>", 0U, "1\n2", 0, "<ul><li id=\"a\">ab1<br>2cd</li></ul>" RICH_EVENTS },
	{ "three-into-item", "item", "<p>1</p><p>2</p><p>3</p>", 0U, "1\n2\n3", 0, "<ul><li id=\"a\">ab1<p>2</p>3cd</li></ul>" RICH_EVENTS },
	{ "heading-into-item", "item", "<h1>1</h1>", 0U, "1", 0, "<ul><li id=\"a\">ab<h1>1</h1>cd</li></ul>" RICH_EVENTS },
	{ "wrapped-document", "mid", "<b style=\"font-weight:normal\" id=g><p>1</p><p>2</p></b>", 0U, "1\n2", 0,
	  "<div id=\"a\">ab1</div><div id=\"a\">2cd</div>" RICH_EVENTS },
	{ "line-end", "mid", "<p>foo</p><br class=\"Apple-interchange-newline\">", 0U, "foo\n", 0,
	  "<div id=\"a\">abfoo</div><div id=\"a\">cd</div>" RICH_EVENTS },
	{ "links", "mid", "<a href=\"http://x/y\">l</a><a href=\"javascript:marked=1\">m</a>", 0U, "lm", 0,
	  "<div id=\"a\">ab<a href=\"http://x/y\">l</a><a>m</a>cd</div>" RICH_EVENTS },
	{ "refused-beforeinput", "refuseInput", "<b>x</b>", 0U, "x", 0, "<div id=\"a\">abcd</div> ~ B:insertFromPaste:null" },
	{ "refused-paste", "refusePaste", "<b>x</b>", 0U, "x", 0, "<div id=\"a\">abcd</div> ~ " },
	{ "plaintext-only", "plain", "<b>x</b>", 0U, "y", 0, "abycd ~ B:insertFromPaste:y I:insertFromPaste:y" },
	{ "textarea", "area", "<b>x</b>", 0U, "y", 0, "abycd ~ B:insertFromPaste:y I:insertFromPaste:y" },
	{ "textarea-html-only", "area", "<b>x</b>", 0U, NULL, 0, "abcd ~ " },
	{ "without-format", "mid", "<b>x</b>", 0U, "y", 1, "<div id=\"a\">abycd</div>" RICH_EVENTS },
	{ "nothing-left", "mid", "<script>marked=1</script>", 0U, "plain", 0, "<div id=\"a\">abplaincd</div>" RICH_EVENTS },
	{ "empty-elements", "mid", "<p></p>", 0U, "plain", 0, "<div id=\"a\">abplaincd</div>" RICH_EVENTS },
	{ "nothing-seen-over-part", "part", "<span></span>", 0U, NULL, 0, "<div id=\"a\">abef</div>" RICH_EVENTS },
	{ "nothing-seen-empty-text", "part", "<p></p>", 0U, "", 0, "<div id=\"a\">abef</div>" RICH_EVENTS },
	{ "nothing-seen-comment", "part", "<!-- c -->", 0U, NULL, 0, "<div id=\"a\">abef</div>" RICH_EVENTS },
	{ "nothing-seen-script", "part", "<script>marked=1</script>", 0U, NULL, 0, "<div id=\"a\">abef</div>" RICH_EVENTS },
	{ "nothing-seen-whole", "whole", "<b></b>", 0U, NULL, 0, "<div id=\"a\"><br></div>" RICH_EVENTS },
	{ "nothing-seen-across", "across", "<div></div>", 0U, NULL, 0, "<p id=\"a\">af</p>" RICH_EVENTS },
	{ "nothing-seen-bold", "boldPart", "<span></span>", 0U, NULL, 0, "<p>abef</p>" RICH_EVENTS },
	{ "nothing-seen-with-text", "part", "<span></span>", 0U, "zz", 0, "<div id=\"a\">abzzef</div>" RICH_EVENTS },
	{ "nothing-seen-at-caret", "mid", "<span></span>", 0U, NULL, 0, "<div id=\"a\">abcd</div> ~ B:insertFromPaste:null" },
	{ "nothing-seen-refused", "refusePart", "<span></span>", 0U, NULL, 0, "<div id=\"a\">abcdef</div> ~ B:insertFromPaste:null" },
	{ "text-only", "mid", NULL, 0U, "y", 0, "<div id=\"a\">abycd</div>" RICH_EVENTS },
	{ "raw-text-in-select", "mid", "<select><iframe></select><img src=x onerror=\"marked=1\"></iframe></select>", 0U, "", 0,
	  "<div id=\"a\">ab<select><iframe></iframe></select>cd</div>" RICH_EVENTS },
	{ "nested-wrappers", "mid", "<div style=\"color: red;\"><div style=\"color: blue;\"><p>x</p></div></div><p>y</p>", 0U, "x\ny", 0,
	  "<div id=\"a\">ab<span style=\"color: blue;\">x</span></div><div id=\"a\">ycd</div>" RICH_EVENTS },
	{ "important-wrapper", "mid", "<div style=\"color: red !important;\"><p style=\"color: blue;\">x</p><p>y</p></div><p>z</p>", 0U,
	  "x\ny\nz", 0,
	  "<div id=\"a\">ab<span style=\"color: blue;\">x</span></div><p style=\"color: red;\">y</p><div id=\"a\">zcd</div>" RICH_EVENTS }
};

/*
 * Small HTML that asks for very much work if the formatting around blocks is
 * copied into each of them, and attributes that would cost as much to copy.
 * Each keeps all its text (the field's four letters and the pasted ones), and
 * the elements it leaves tell the work done: where it would be too much, the
 * formatting or the wrapper is still around the blocks, once; where it is not,
 * it has been taken off.  The small inline blocks are within the limit on
 * copies, and the two wrappers are one on each side of the limit on characters.
 *
 * Past the limits on the HTML itself (its length, its start tags and elements,
 * the depth of its nesting, its attributes) it is not pasted and the plain
 * text ("zz") goes in instead; each limit is met at it and one past it.  The
 * sample document is well within them and keeps its form: its thirty spans,
 * and its headings, which take the normal weight of the wrapper around them
 * (the paragraphs have it anyway and drop it).  So is the table of the shape
 * a spreadsheet puts, 800 rows of 10 cells: its 8000 cells go in, with the
 * style of its column, of each row and of each row's first cell.  What
 * templates hold counts too, though none of it goes in.
 * The first and the last paragraph pasted join the halves of the field's.
 */
/* The elements of a field that took the plain text alone. */
#define PLAIN_ONLY	"b=0 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0"

static const struct amplifying_case amplifying_cases[] = {
	{ "inline-blocks", { { "<b><i>", 50U }, { "<div>x</div>", 1000U }, { "</i></b>", 50U } }, "1004",
	  "b=50 i=50 p=0 div=1001 span=0 b-div=1000 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "inline-blocks-deep", { { "<b><i>", 200U }, { "<div>x</div>", 5000U }, { "</i></b>", 200U } }, "6", PLAIN_ONLY },
	{ "styled-nest", { { "<div style=\"color:rgb(1,2,3)\">t", 150U }, { "<div style=\"color:rgb(4,5,6);font-weight:bold\">t", 150U },
	    { "<p>x</p>", 3000U } }, "6", PLAIN_ONLY },
	{ "long-attribute", { { "<b title=\"", 1U }, { "A", 20000U }, { "\">", 1U }, { "<div>x</div>", 2000U }, { "</b>", 1U } }, "2004",
	  "b=1 i=0 p=0 div=2001 span=0 b-div=2000 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "long-style", { { "<p style=\"", 1U }, { "color:red;", 30000U }, { "\">x</p>", 1U } }, "5",
	  "b=0 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "inline-blocks-small", { { "<b><i>", 2U }, { "<div>x</div>", 100U }, { "</i></b>", 2U } }, "104",
	  "b=200 i=200 p=0 div=100 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "wrapper-small", { { "<p>a</p><div style=\"font-family:'", 1U }, { "A", 100U }, { "'\">", 1U }, { "<p>x</p>", 300U },
	    { "</div><p>b</p>", 1U } }, "306",
	  "b=0 i=0 p=300 div=2 span=0 b-div=0 div-p=0 styled=300 h2=0 li=0 td=0" },
	{ "wrapper-long", { { "<p>a</p><div style=\"font-family:'", 1U }, { "A", 2000U }, { "'\">", 1U }, { "<p>x</p>", 300U },
	    { "</div><p>b</p>", 1U } }, "306",
	  "b=0 i=0 p=300 div=3 span=0 b-div=0 div-p=300 styled=1 h2=0 li=0 td=0" },
	{ "depth-at-limit", { { "<b>", 128U }, { "x", 1U } }, "5", "b=128 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "depth-over", { { "<b>", 129U }, { "x", 1U } }, "6", PLAIN_ONLY },
	{ "elements-at-limit", { { "<b>x</b>", 10000U } }, "10004", "b=10000 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "elements-over", { { "<b>x</b>", 10001U } }, "6", PLAIN_ONLY },
	{ "template-depth-at-limit", { { "<b>x</b><template>", 1U }, { "<i>", 127U }, { "</template>", 1U } }, "5",
	  "b=1 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "template-depth-over", { { "<b>x</b><template>", 1U }, { "<i>", 128U }, { "</template>", 1U } }, "6", PLAIN_ONLY },
	{ "length-at-limit", { { "<p title=\"", 1U }, { "A", 393199U }, { "\">x</p>", 1U } }, "5", "b=0 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0" },
	{ "length-over", { { "<p title=\"", 1U }, { "A", 393200U }, { "\">x</p>", 1U } }, "6", PLAIN_ONLY },
	{ "sample-document", { { "<b style=\"font-weight:normal\">", 1U },
	    { "<h2><span style=\"font-size:16pt\">h</span></h2><p><span style=\"color:rgb(1,0,0)\">a</span><span style=\"font-weight:700\">b</span></p>"
	      "<ul><li><p><span style=\"font-style:italic\">c</span></p></li></ul>"
	      "<div><table><tbody><tr><td><p><span style=\"color:rgb(0,0,1)\">d</span></p></td></tr></tbody></table></div>", 6U },
	    { "</b>", 1U } }, "34",
	  "b=0 i=0 p=18 div=2 span=30 b-div=0 div-p=0 styled=36 h2=6 li=6 td=6" },
	{ "sample-spreadsheet", { { "<table border=0 cellpadding=0 cellspacing=0 width=640><col width=64 span=10 style='width:48pt'>", 1U },
	    { "<tr height=20 style='height:15.0pt'><td class=xl65 align=right style='color:#c00000'>1</td>"
	      "<td class=xl65 align=right>1</td><td class=xl65 align=right>1</td><td class=xl65 align=right>1</td>"
	      "<td class=xl65 align=right>1</td><td class=xl65 align=right>1</td><td class=xl65 align=right>1</td>"
	      "<td class=xl65 align=right>1</td><td class=xl65 align=right>1</td><td class=xl65 align=right>1</td></tr>", 800U },
	    { "</table>", 1U } }, "8004",
	  "b=0 i=0 p=0 div=2 span=0 b-div=0 div-p=0 styled=1601 h2=0 li=0 td=8000" }
};

/*
 * The DataTransfer of the input events, read after them: the same object in
 * beforeinput and input, read only, not the paste event's clipboardData (which
 * is emptied), and none for plain text.
 */
static const struct paste_case transfer_cases[] = {
	{ "transfer-rich", "mid", "<b>bar</b>", 0U, "bar", 0, "same=true clip=0 b=text/plain,text/html|bar|<b>bar</b> i=text/plain,text/html|bar|<b>bar</b>" },
	{ "transfer-text", "mid", NULL, 0U, "y", 0, "same=true clip=0 b=text/plain|y| i=text/plain|y|" },
	{ "transfer-without-format", "mid", "<b>x</b>", 0U, "y", 1, "same=true clip=0 b=text/plain|y| i=text/plain|y|" },
	{ "transfer-refused", "refuseInput", "<b>x</b>", 0U, "x", 0, "same=false clip=0 b=text/plain,text/html|x|<b>x</b> i=none" },
	{ "transfer-plaintext-only", "plain", "<b>x</b>", 0U, "y", 0, "same=true clip=0 b=null i=null" },
	{ "transfer-textarea", "area", "<b>x</b>", 0U, "y", 0, "same=true clip=0 b=null i=null" }
};

/* A case with a NUL in an attribute's name. */
static const char nul_name_html[] = "o<img src=\"x\" on\0error=\"marked=1\">";

/* The dangerous HTML. */
static const struct safety_case safety_cases[] = {
	{ "script", "<script>top.marked=1</script>x", 0U },
	{ "onerror", "<img src=x onerror=\"top.marked=1\">", 0U },
	{ "upper-case", "<IMG SRC=x ONERROR=\"top.marked=1\">t", 0U },
	{ "nul-name", nul_name_html, sizeof(nul_name_html) - 1U },
	{ "svg-onload", "<svg onload=\"top.marked=1\"></svg>x", 0U },
	{ "srcdoc", "<iframe srcdoc=\"<script>top.marked=1</script>\"></iframe>", 0U },
	{ "broken-scheme", "<a href=\" java&#10;script:top.marked=1\">a</a>", 0U },
	{ "script-link", "<a href=\"javascript:top.marked=1\">j</a>", 0U },
	{ "data-link", "<a href=\"data:text/html,<script>top.marked=1</script>\">d</a>", 0U },
	{ "script-frame", "<iframe src=\"javascript:top.marked=1\"></iframe>", 0U },
	{ "data-frame", "<iframe src=\"data:text/html,<script>top.marked=1</script>\"></iframe>", 0U },
	{ "forms", "<form action=\"javascript:top.marked=1\"><button formaction=\"data:text/html,x\">b</button></form>", 0U },
	{ "plugins", "<object data=\"javascript:top.marked=1\"></object><embed src=\"javascript:top.marked=1\">o", 0U },
	{ "custom", "<x-evil onclick=\"top.marked=1\">t</x-evil><div is=\"x-evil\">u</div>", 0U },
	{ "style-rules", "<style>@import url(x.css);p{background:url(javascript:top.marked=1)}</style><p>s</p>", 0U },
	{ "style-attribute", "<span style=\"background:url(javascript:top.marked=1);behavior:url(#x);-moz-binding:url(y);color:red\">t</span>", 0U },
	{ "style-escape", "<span style=\"background:u\\72l(x.png)\">t</span>", 0U },
	{ "svg-link", "<svg><a xlink:href=\"javascript:top.marked=1\"><text>s</text></a></svg>", 0U },
	{ "svg-animate", "<svg><a><animate attributeName=\"href\" to=\"javascript:top.marked=1\"/><text>s</text></a></svg>", 0U },
	{ "svg-style", "<svg><style><img src=x onerror=\"top.marked=1\"></style></svg>z", 0U },
	{ "math-nesting", "<math><mtext><table><mglyph><style><img src=x onerror=\"top.marked=1\">", 0U },
	{ "noscript", "<noscript><p title=\"</noscript><img src=x onerror=top.marked=1>\">n</p></noscript>m", 0U },
	{ "template", "<template><template><img src=x onerror=\"top.marked=1\"></template></template>t", 0U },
	{ "template-mismatch", "<div><template><div></template><img src=x onerror=\"top.marked=1\">", 0U },
	{ "srcset", "<img srcset=\"x.png 1x\" onerror=\"top.marked=1\">s", 0U }
};

/* The copies and the cut. */
static const struct copy_case copy_cases[] = {
	{ "format", "format", "c",
	  { "<span style=\"" PLAIN_STYLE "\">foo</span><b style=\"", ">bar</b>", "font-weight: 700", "\">baz</span>" },
	  { "background-color", "text-decoration" },
	  "foobarbaz", NULL },
	{ "partial-format", "inside", "c",
	  { "<b id=\"q\" style=\"", ">ar</b>" }, { "barbaz" }, "ar", NULL },
	{ "partial-heading", "heading", "c",
	  { "<h2 id=\"h\" style=\"", ">bar</h2>" }, { "foo" }, "bar", NULL },
	{ "part-of-one-item", "oneItem", "c",
	  { ">bar</span>" }, { "<ul", "<li" }, "bar", NULL },
	{ "whole-item", "wholeItem", "c",
	  { "<ul style=\"", "<li id=\"p\">foo</li></ul>" }, { "q</li>" }, "foo", NULL },
	{ "two-cells", "cells", "c",
	  { "<table style=\"", "<tr><td id=\"p\">b</td><td id=\"r\">c</td></tr>" }, { NULL }, "b\tc", NULL },
	{ "one-cell", "oneCell", "c",
	  { ">bc</span>" }, { "<table", "<td" }, "bc", NULL },
	{ "unshown", "unshown", "c",
	  { ">a</span>", ">z</span>" }, { "SCR1", "STY1", "COM1", "NONE1", "HID1", "NOS1", "TPL1", "<script" }, NULL, NULL },
	{ "handlers", "handlers", "c",
	  { "<a href=\"http://x/y\" data-q=\"1&lt;2\" style=\"font-family: monospace; font-size: 16px; font-weight: 400; font-style: normal;\">l</a>" },
	  { "onclick", "nonce", "color:" }, "l", NULL },
	{ "picture", "picture", "c",
	  { "<img alt=\"q\" src=\"data:image/gif;base64,R0lGODlhAQABAAAAACw=\"" }, { NULL }, "", NULL },
	{ "caret", "caret", "c",
	  { NULL }, { NULL }, NULL, NULL },
	{ "cut", "cut", "x",
	  { ">b</span><b style=\"", ">cd</b><span style=\"", "\">e</span>" }, { NULL }, "bcde", "af" },
	{ "line-end", "lineEnd", "c",
	  { ">foo</p>", "<br class=\"Apple-interchange-newline\">" }, { "bar" }, NULL, NULL },
	{ "unslotted", "slotted", "c",
	  { "slot1" }, { "UNSLOTTED" }, NULL, NULL },
	{ "fallback", "media", "c",
	  { "<video", "<source src=", "<canvas", "<audio" }, { "NOVIDEO", "NOCANVAS", "NOAUDIO" }, NULL, NULL },
	{ "frame-url", "frame", "c",
	  { "<img src=\"rel.png\"" }, { "file:" }, NULL, NULL }
};

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	const char *result;
	void *stack_base;
	char *large;
	size_t index;
	int error;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires a scratch directory for temporary HTML pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-editing-paste-html-host-test BUILD_DIR\n");
		return 2;
	}

	/* Keeps what the library stores in the scratch directory. */
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* Initializes the POSIX thread hooks for libbrowser. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Creates the view with the mock clipboard. */
	error = create_view(stack_base, &view);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* The copies. */
	error = load_page(view, argv[1], "copy.html", copy_page_html);
	if (error != 0) {
		printf("FAIL: load copy.html (%d)\n", error);
		return 2;
	}
	for (index = 0; index < sizeof(copy_cases) / sizeof(copy_cases[0]); index++)
		run_copy_case(view, &copy_cases[index]);

	/* The pastes. */
	error = load_page(view, argv[1], "paste.html", paste_page_html);
	if (error != 0) {
		printf("FAIL: load paste.html (%d)\n", error);
		return 2;
	}
	for (index = 0; index < sizeof(paste_cases) / sizeof(paste_cases[0]); index++)
		run_paste_case(view, &paste_cases[index]);
	run_undo_case(view);
	for (index = 0; index < sizeof(transfer_cases) / sizeof(transfer_cases[0]); index++)
		run_transfer_case(view, &transfer_cases[index]);
	for (index = 0; index < sizeof(safety_cases) / sizeof(safety_cases[0]); index++)
		run_safety_case(view, &safety_cases[index]);
	run_round_trip(view);

	/* Large pastes: five thousand elements, a hundred thousand and a deep nesting, each element once. */
	large = paragraphs(LARGE_PARAGRAPHS);
	if (large != NULL)
		run_large_case(view, "large", large, "3754", "b=1250 i=1250 p=1248 div=2 span=1250 b-div=0 div-p=0 styled=1250 h2=0 li=0 td=0");
	free(large);
	large = paragraphs(HUGE_PARAGRAPHS);
	if (large != NULL)
		run_large_case(view, "huge", large, "6", PLAIN_ONLY);
	free(large);
	for (index = 0; index < sizeof(amplifying_cases) / sizeof(amplifying_cases[0]); index++)
		run_amplifying_case(view, &amplifying_cases[index]);
	run_attributed_case(view, "attributes-own-at-limit", 1U, 256U, 256U, "5",
	    "b=1 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0");
	run_attributed_case(view, "attributes-own-over", 1U, 257U, 257U, "6", PLAIN_ONLY);
	run_attributed_case(view, "attributes-at-limit", 157U, 256U, 64U, "161",
	    "b=157 i=0 p=0 div=1 span=0 b-div=0 div-p=0 styled=0 h2=0 li=0 td=0");
	run_attributed_case(view, "attributes-over", 157U, 256U, 65U, "6", PLAIN_ONLY);
	run_refused_case(view, "over-limit-no-text", "mid", "<div id=\"a\">abcd</div> ~ B:insertFromPaste:null");
	run_refused_case(view, "over-limit-over-part", "part", "<div id=\"a\">abcdef</div> ~ B:insertFromPaste:null");
	large = nested(NESTED_DEPTH);
	if (large != NULL)
		run_large_case(view, "nested", large, "6", PLAIN_ONLY);
	free(large);

	/* The view goes before the summary. */
	browser_view_destroy(view);
	kept_clear();

	/* Reports summary and exit status. */
	result = "FAIL";
	if (failures == 0)
		result = "PASS";

	/* The summary line. */
	printf("browser-editing-paste-html-host-test: %s (%u of %u failed)\n",
	       result,
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Captures a console line emitted by the test page. */
static void
console_cb(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	/* Only the text of the line is kept. */
	(void)context;
	(void)view;
	(void)level;

	/* Appends the line separated by newline when output is non-empty. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '\n';

	/* Cuts the line to the room left. */
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;

	/* The line itself. */
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Mock clipboard callback: a write is kept, and a read is answered with what is kept of the types asked. */
static int
clipboard_cb(
	void *context,
	struct browser_view *view,
	const struct browser_clipboard_request *request)
{
	struct browser_clipboard_item items[KEPT_MAX];
	const char *data;
	size_t index;
	size_t count;
	int differs;

	/* No context is needed. */
	(void)context;

	/* A write is kept whole, each form with a NUL after it. */
	if (request->operation == BROWSER_CLIPBOARD_WRITE) {
		kept_clear();
		writes++;
		for (index = 0; index < request->item_count && index < KEPT_MAX; index++) {
			snprintf(kept[index].type, sizeof(kept[index].type), "%s", request->items[index].type);
			kept[index].data = calloc(1, request->items[index].length + 1U);
			if (kept[index].data == NULL)
				return ENOMEM;
			memcpy(kept[index].data, request->items[index].data, request->items[index].length);
			kept[index].length = request->items[index].length;
			kept_count++;
		}
		(void)browser_view_clipboard_answer(view, request->id, 0, NULL, 0);
		return 0;
	}

	/* Only reads and writes are part of this test. */
	if (request->operation != BROWSER_CLIPBOARD_READ)
		return ENOTSUP;

	/* What is kept of the types the read asks for, in its order. */
	memset(items, 0, sizeof(items));
	count = 0;
	for (index = 0; index < request->item_count && count < KEPT_MAX; index++) {
		data = kept_data(request->items[index].type);
		if (data == NULL)
			continue;
		differs = strcmp(request->items[index].type, "");
		if (differs == 0)
			continue;
		items[count].type = request->items[index].type;
		items[count].data = data;
		items[count].length = strlen(data);
		count++;
	}
	(void)browser_view_clipboard_answer(view, request->id, count == 0 ? ENOENT : 0, items, count);
	return 0;
}

/* Finds the form of a type among what is kept, or NULL. */
static const char *
kept_data(
	const char *type)
{
	size_t index;
	int differs;

	/* Each form kept. */
	for (index = 0; index < kept_count; index++) {
		differs = strcmp(kept[index].type, type);
		if (differs == 0)
			return kept[index].data;
	}

	/* None of it. */
	return NULL;
}

/* Lets go of what is kept. */
static void
kept_clear(void)
{
	size_t index;

	/* The bytes of each form. */
	for (index = 0; index < kept_count; index++)
		free(kept[index].data);
	kept_count = 0;
}

/* Creates a focused headless browser view with the mock clipboard. */
static int
create_view(
	void *stack_base,
	struct browser_view **out)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	/* Configures fonts and callbacks. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The console and the clipboard. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;
	callbacks.clipboard = clipboard_cb;

	/* A view of 800 by 600, its fetches at once. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;

	/* Instantiates and focuses the view. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;

	/* The caller gets the view. */
	browser_view_focus(view, 1);
	*out = view;

	/* Succeeded: view is ready. */
	return 0;
}

/* Writes a UTF-8 HTML document to path. */
static int
write_file(
	const char *path,
	const char *content)
{
	FILE *file;
	size_t length;
	size_t wrote;

	/* Opens and writes the file. */
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;

	/* All of the text. */
	length = strlen(content);
	wrote = fwrite(content, 1, length, file);
	fclose(file);
	if (wrote != length)
		return EIO;

	/* Succeeded: file written. */
	return 0;
}

/* Writes an HTML page into dir, navigates to it, and settles layout. */
static int
load_page(
	struct browser_view *view,
	const char *dir,
	const char *name,
	const char *html)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	int error;

	/* Writes the page and opens it by file:// URL. */
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	error = write_file(path, html);
	if (error != 0)
		return error;

	/* The URL of the file written. */
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0)
		return error;

	/* Waits for the layout. */
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: page loaded and settled. */
	return 0;
}

/* Sends a key press and release and settles the view. */
static int
send_key(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text,
	uint32_t mods)
{
	int error;

	/* Dispatches keydown, keyup, and settles. */
	error = browser_view_key(view, key, code, text, 1, 0, mods);
	if (error != 0)
		return error;

	/* The release of the key. */
	error = browser_view_key(view, key, code, NULL, 0, 0, mods);
	if (error != 0)
		return error;

	/* Lets the page run. */
	error = browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	if (error != 0)
		return error;

	/* Succeeded: key delivered. */
	return 0;
}

/* Clears the console output before a case. */
static void
reset_capture(void)
{
	output_used = 0;
	output[0] = '\0';
}

/* Checks that a condition holds, telling what was there when it does not. */
static void
expect_true(
	const char *label,
	int truth,
	const char *got)
{
	/* One more check. */
	checks++;
	if (truth) {
		printf("PASS %s\n", label);
		return;
	}

	/* What there was is reported. */
	failures++;
	printf("FAIL %s: got [%s]\n", label, got);
}

/* Checks string equality and logs PASS/FAIL. */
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

	/* The difference is reported. */
	failures++;
	printf("FAIL %s: got [%s] expected [%s]\n", label, got, expected);
}

/* Sets the page up for a case, copies or cuts, and checks what was written and what the page reports. */
static void
run_copy_case(
	struct browser_view *view,
	const struct copy_case *wanted)
{
	char label[160];
	const char *html;
	const char *plain;
	const char *found;
	size_t index;
	unsigned before;

	/* The page's content and selection for the case. */
	reset_capture();
	kept_clear();
	before = writes;
	(void)send_key(view, wanted->key, wanted->key, NULL, 0U);
	(void)send_key(view, wanted->command, wanted->command[0] == 'x' ? "KeyX" : "KeyC", NULL, BROWSER_MOD_CTRL);
	html = kept_data("text/html");
	plain = kept_data("text/plain");

	/* A case that wants nothing wants no write at all. */
	if (wanted->plain == NULL && wanted->has[0] == NULL) {
		snprintf(label, sizeof(label), "%s-no-write", wanted->label);
		expect_true(label, writes == before, "a write");
		return;
	}

	/* The HTML is there, the richest form first. */
	snprintf(label, sizeof(label), "%s-html-written", wanted->label);
	expect_true(label, html != NULL && kept_count != 0 && strcmp(kept[0].type, "text/html") == 0, kept_count == 0 ? "no write" : kept[0].type);
	if (html == NULL)
		return;

	/* What it holds and what it does not. */
	for (index = 0; index < WANT_MAX && wanted->has[index] != NULL; index++) {
		found = strstr(html, wanted->has[index]);
		snprintf(label, sizeof(label), "%s-has-%zu", wanted->label, index);
		expect_true(label, found != NULL, html);
	}
	for (index = 0; index < WANT_MAX && wanted->lacks[index] != NULL; index++) {
		found = strstr(html, wanted->lacks[index]);
		snprintf(label, sizeof(label), "%s-lacks-%zu", wanted->label, index);
		expect_true(label, found == NULL, html);
	}

	/* The text beside it, where the case says it. */
	if (wanted->plain != NULL) {
		snprintf(label, sizeof(label), "%s-plain", wanted->label);
		expect_str(label, plain == NULL ? "" : plain, wanted->plain);
	}

	/* What the page holds after it. */
	if (wanted->report != NULL) {
		(void)send_key(view, "F5", "F5", NULL, 0U);
		snprintf(label, sizeof(label), "%s-page", wanted->label);
		expect_str(label, output, wanted->report);
	}
}

/* Puts the forms of a paste on the clipboard, as the last write would have. */
static int
put_clipboard(
	const char *html,
	size_t length,
	const char *plain)
{
	kept_clear();

	/* The HTML, which may hold a NUL. */
	if (html != NULL) {
		if (length == 0U)
			length = strlen(html);
		snprintf(kept[kept_count].type, sizeof(kept[0].type), "text/html");
		kept[kept_count].data = calloc(1, length + 1U);
		if (kept[kept_count].data == NULL)
			return ENOMEM;
		memcpy(kept[kept_count].data, html, length);
		kept[kept_count].length = length;
		kept_count++;
	}

	/* The text. */
	if (plain != NULL) {
		length = strlen(plain);
		snprintf(kept[kept_count].type, sizeof(kept[0].type), "text/plain");
		kept[kept_count].data = calloc(1, length + 1U);
		if (kept[kept_count].data == NULL)
			return ENOMEM;
		memcpy(kept[kept_count].data, plain, length);
		kept[kept_count].length = length;
		kept_count++;
	}

	/* Succeeded: a paste reads them. */
	return 0;
}

/* Sets the paste page up for a case, pastes, and checks the page's report. */
static void
run_paste_case(
	struct browser_view *view,
	const struct paste_case *wanted)
{
	int error;

	/* The page's content and caret, and the clipboard. */
	(void)send_key(view, wanted->key, wanted->key, NULL, 0U);
	error = put_clipboard(wanted->html, wanted->length, wanted->plain);
	if (error != 0)
		return;

	/* The paste. */
	if (wanted->shift)
		(void)send_key(view, "V", "KeyV", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	else
		(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);

	/* What the page holds and heard. */
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str(wanted->label, output, wanted->report);
}

/* Pastes as a paste case does, and checks what the page kept of the events' DataTransfer. */
static void
run_transfer_case(
	struct browser_view *view,
	const struct paste_case *wanted)
{
	int error;

	/* The page's content and caret, and the clipboard. */
	(void)send_key(view, wanted->key, wanted->key, NULL, 0U);
	error = put_clipboard(wanted->html, wanted->length, wanted->plain);
	if (error != 0)
		return;

	/* The paste. */
	if (wanted->shift)
		(void)send_key(view, "V", "KeyV", NULL, BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT);
	else
		(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);

	/* What the listeners kept. */
	reset_capture();
	(void)send_key(view, "F7", "F7", NULL, 0U);
	expect_str(wanted->label, output, wanted->report);
}

/* Pastes a dangerous HTML, lets the page run, and checks that nothing of it ran or could. */
static void
run_safety_case(
	struct browser_view *view,
	const struct safety_case *wanted)
{
	char label[160];
	int error;

	/* The paste into the middle of a line. */
	(void)send_key(view, "mid", "mid", NULL, 0U);
	error = put_clipboard(wanted->html, wanted->length, NULL);
	if (error != 0)
		return;
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);

	/* A frame or a picture loads after the paste. */
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	reset_capture();
	(void)send_key(view, "F8", "F8", NULL, 0U);
	snprintf(label, sizeof(label), "safety-%s", wanted->label);
	expect_str(label, output, "marked=0 bad=");
}

/* Copies a field and pastes it back into its end: the format stays and no style is added. */
static void
run_round_trip(
	struct browser_view *view)
{
	static const char page[] =
		"<!doctype html><meta charset=utf-8><style>body{margin:0;font:16px/20px monospace}</style>"
		"<div id=dst contenteditable>foo<b>bar</b></div><script>"
		"var dst=document.getElementById('dst');dst.focus();"
		"addEventListener('keydown',function(e){"
		"  if(e.key==='all'){e.preventDefault();getSelection().selectAllChildren(dst);}"
		"  else if(e.key==='end'){e.preventDefault();getSelection().collapse(dst.lastChild,dst.lastChild.childNodes.length);}"
		"  else if(e.key==='F5'){e.preventDefault();console.log(dst.innerHTML);}},true);"
		"</script>";
	const char *directory;
	int error;

	/* The page is written beside the others. */
	directory = getenv("XDG_DATA_HOME");
	error = load_page(view, directory, "round.html", page);
	if (error != 0)
		return;

	/* Copy everything, go to the end and paste. */
	(void)send_key(view, "all", "all", NULL, 0U);
	(void)send_key(view, "c", "KeyC", NULL, BROWSER_MOD_CTRL);
	(void)send_key(view, "end", "end", NULL, 0U);
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("round-trip", output, "foo<b>bar</b>foo<b>bar</b>");
}

/* Pastes a large HTML beside the plain text "zz" and checks the text's length and the elements the field holds; its time is printed. */
static void
run_large_case(
	struct browser_view *view,
	const char *label,
	const char *html,
	const char *length,
	const char *elements)
{
	struct timespec before;
	struct timespec after;
	char name[64];
	double elapsed;
	int error;

	/* A page fresh for each, so that one case's size does not slow the next. */
	error = load_page(view, getenv("XDG_DATA_HOME"), "large.html", paste_page_html);
	if (error != 0)
		return;
	(void)send_key(view, "mid", "mid", NULL, 0U);
	error = put_clipboard(html, 0U, "zz");
	if (error != 0)
		return;

	/* The paste, timed. */
	clock_gettime(CLOCK_MONOTONIC, &before);
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);
	clock_gettime(CLOCK_MONOTONIC, &after);
	elapsed = (double)(after.tv_sec - before.tv_sec) * 1000.0 + (double)(after.tv_nsec - before.tv_nsec) / 1000000.0;
	printf("%s paste: %.0f ms\n", label, elapsed);

	/* The field took it. */
	reset_capture();
	(void)send_key(view, "F9", "F9", NULL, 0U);
	snprintf(name, sizeof(name), "%s-pasted", label);
	expect_true(name, strstr(output, "I:insertFromPaste") != NULL, "no input");

	/* All the text of what was pasted, the HTML's or the plain one. */
	reset_capture();
	(void)send_key(view, "F4", "F4", NULL, 0U);
	snprintf(name, sizeof(name), "%s-text", label);
	expect_str(name, output, length);

	/* What the field holds: a copy or a wrapper too many shows in the counts. */
	reset_capture();
	(void)send_key(view, "count", "count", NULL, 0U);
	snprintf(name, sizeof(name), "%s-elements", label);
	expect_str(name, output, elements);
}

/* A string of paragraphs, each with three elements inside it; NULL when there is no memory. */
static char *
paragraphs(
	size_t count)
{
	static const char one[] = "<p><b>x</b><i>y</i><span style=\"color:red\">z</span></p>";
	char *text;
	size_t index;

	/* One copy after another. */
	text = malloc(count * (sizeof(one) - 1U) + 1U);
	if (text == NULL)
		return NULL;
	for (index = 0; index < count; index++)
		memcpy(text + index * (sizeof(one) - 1U), one, sizeof(one) - 1U);
	text[count * (sizeof(one) - 1U)] = '\0';

	/* Succeeded: the caller frees it. */
	return text;
}

/* The pieces, each repeated its count, one after another; NULL when there is no memory. */
static char *
repeated(
	const struct piece *pieces,
	size_t count)
{
	char *text;
	size_t length;
	size_t used;
	size_t index;
	size_t copy;
	size_t size;

	/* The room for all of them. */
	length = 0U;
	for (index = 0; index < count && pieces[index].text != NULL; index++)
		length += strlen(pieces[index].text) * pieces[index].count;
	text = malloc(length + 1U);
	if (text == NULL)
		return NULL;

	/* One copy after another. */
	used = 0U;
	for (index = 0; index < count && pieces[index].text != NULL; index++) {
		size = strlen(pieces[index].text);
		for (copy = 0; copy < pieces[index].count; copy++) {
			memcpy(text + used, pieces[index].text, size);
			used += size;
		}
	}
	text[used] = '\0';

	/* Succeeded: the caller frees it. */
	return text;
}

/* Pastes HTML made of pieces and checks the elements it leaves and that all its text arrived. */
static void
run_amplifying_case(
	struct browser_view *view,
	const struct amplifying_case *wanted)
{
	char *html;

	/* The HTML. */
	html = repeated(wanted->pieces, sizeof(wanted->pieces) / sizeof(wanted->pieces[0]));
	if (html == NULL)
		return;

	/* The paste, and what the field holds then. */
	run_large_case(view, wanted->label, html, wanted->length, wanted->elements);
	free(html);
}

/*
 * Pastes a number of b elements, each with attributes of its own names (the
 * last with another number of them), and checks what the field holds.
 */
static void
run_attributed_case(
	struct browser_view *view,
	const char *label,
	size_t elements,
	size_t attributes,
	size_t last,
	const char *length,
	const char *counts)
{
	char *html;
	size_t used;
	size_t room;
	size_t index;
	size_t name;
	size_t count;

	/* Room for each element's tags and its attributes. */
	room = elements * ((attributes > last ? attributes : last) * 8U + 16U) + 1U;
	html = malloc(room);
	if (html == NULL)
		return;

	/* One element after another. */
	used = 0U;
	for (index = 0; index < elements; index++) {
		count = index + 1U == elements ? last : attributes;
		used += (size_t)snprintf(html + used, room - used, "<b");
		for (name = 0; name < count; name++)
			used += (size_t)snprintf(html + used, room - used, " a%zu", name);
		used += (size_t)snprintf(html + used, room - used, ">x</b>");
	}

	/* The paste. */
	run_large_case(view, label, html, length, counts);
	free(html);
}

/*
 * Pastes HTML past a limit with no plain text beside it, at the caret or over
 * the selection the key makes: nothing goes in, what is selected stays, and
 * there is no input event.
 */
static void
run_refused_case(
	struct browser_view *view,
	const char *label,
	const char *key,
	const char *report)
{
	static const struct piece pieces[] = { { "<b>", 129U }, { "x", 1U } };
	char *html;
	int error;

	/* The HTML, nested one level past the limit. */
	html = repeated(pieces, sizeof(pieces) / sizeof(pieces[0]));
	if (html == NULL)
		return;

	/* A fresh page and the paste. */
	error = load_page(view, getenv("XDG_DATA_HOME"), "large.html", paste_page_html);
	if (error == 0)
		error = put_clipboard(html, 0U, NULL);
	free(html);
	if (error != 0)
		return;
	(void)send_key(view, key, key, NULL, 0U);
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);

	/* The field as it was. */
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str(label, output, report);
}

/* Undoes a paste of HTML with nothing to be seen over a selection, which brings the selected text back. */
static void
run_undo_case(
	struct browser_view *view)
{
	int error;

	/* The paste, which takes the selected text out. */
	(void)send_key(view, "part", "part", NULL, 0U);
	error = put_clipboard("<span></span>", 0U, NULL);
	if (error != 0)
		return;
	(void)send_key(view, "v", "KeyV", NULL, BROWSER_MOD_CTRL);

	/* The undo. */
	(void)send_key(view, "z", "KeyZ", NULL, BROWSER_MOD_CTRL);
	reset_capture();
	(void)send_key(view, "F5", "F5", NULL, 0U);
	expect_str("nothing-seen-undo", output,
	    "<div id=\"a\">abcdef</div>" RICH_EVENTS " B:historyUndo:null I:historyUndo:null");
}

/* Divs nested depth deep around a letter; NULL when there is no memory. */
static char *
nested(
	size_t depth)
{
	char *text;
	size_t index;

	/* The openings, then the letter. */
	text = malloc(depth * 5U + 2U);
	if (text == NULL)
		return NULL;
	for (index = 0; index < depth; index++)
		memcpy(text + index * 5U, "<div>", 5U);
	memcpy(text + depth * 5U, "x", 2U);

	/* Succeeded: the caller frees it. */
	return text;
}
