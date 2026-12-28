/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of Enter and Shift+Enter in an editing host
 * (contenteditable), and of the joining of lines by a deletion that reaches
 * across blocks: what becomes of the DOM, the selection and the events, by the
 * keys and by an input method's composition around them.
 *
 *   browser-editing-blocks-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-editing-blocks-host-test.sh,
 * which builds libbrowser first and passes it a directory for its pages.  The
 * expected DOM and selection follow what Chromium does with the same keys, or
 * the engine's own rule where it differs on purpose.  Prints one line per
 * failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long a page's tasks may take, in milliseconds of its clock. */
#define SETTLE_MS	1000.0

/* The room of the console lines of one case, and of one page. */
#define OUTPUT_MAX	8192
#define PAGE_MAX	16384

/* The head of a case of an editing host of the usual kind. */
#define HOST		"<div class=h contenteditable>"
#define END		"</div>"

/*
 * One case: the markup of the body, the script that places the selection once
 * the host has the focus, the actions ("key:Enter", "key:shift+Enter",
 * "key:x:x", "key:Backspace", "ime:TEXT", "commit:TEXT", joined by '|'), and
 * the state shown after them: the host's content, the selection and the events
 * heard.
 */
struct edit_case {
	const char *name;
	const char *body;
	const char *setup;
	const char *actions;
	const char *expected;
};

/*
 * The cases.  An event is written as b (beforeinput) or i (input), a letter of
 * its input type (P paragraph, L line break, t text, c composition, B and F
 * deletion) and, for beforeinput, the count of its target ranges.
 */
static const struct edit_case cases[] = {
	{ "mid", HOST "<div id=a>abcd</div><div>ef</div>" END, "R(T('a'),2)", "key:Enter|key:x:x",
	  "<div id='a'>ab</div><div id='a'>xcd</div><div>ef</div>|'xcd'@1|bP1 iP bt1 it" },
	{ "start", HOST "<div id=a>abcd</div><div>ef</div>" END, "R(T('a'),0)", "key:Enter|key:x:x",
	  "<div id='a'><br></div><div id='a'>xabcd</div><div>ef</div>|'xabcd'@1|bP1 iP bt1 it" },
	{ "end", HOST "<div id=a>abcd</div><div>ef</div>" END, "R(T('a'),4)", "key:Enter|key:x:x|key:Enter|key:Enter|key:y:y",
	  "<div id='a'>abcd</div><div id='a'>x</div><div id='a'><br></div><div id='a'>y</div><div>ef</div>|'y'@1|bP1 iP bt1 it bP1 iP bP1 iP bt1 it" },
	{ "text", HOST "abcd" END, "R(h.firstChild,2)", "key:Enter",
	  "ab<div>cd</div>|'cd'@0|bP1 iP" },
	{ "empty", HOST END, "", "key:Enter|key:x:x",
	  "<div><br></div><div>x</div>|'x'@1|bP1 iP bt1 it" },
	{ "h1", HOST "<h1 id=a>abcd</h1>" END, "R(T('a'),2)", "key:Enter",
	  "<h1 id='a'>ab</h1><h1 id='a'>cd</h1>|'cd'@0|bP1 iP" },
	{ "h1end", HOST "<h1 id=a>abcd</h1>" END, "R(T('a'),4)", "key:Enter|key:x:x",
	  "<h1 id='a'>abcd</h1><div>x</div>|'x'@1|bP1 iP bt1 it" },
	{ "liexit", HOST "<ul><li id=a>abcd</li></ul>" END, "R(T('a'),4)", "key:Enter|key:Enter|key:x:x",
	  "<ul><li id='a'>abcd</li></ul><div>x</div>|'x'@1|bP1 iP bP1 iP bt1 it" },
	{ "limid", HOST "<ul><li>ab</li><li id=a><br></li><li>cd</li></ul>" END, "R(E('a'),0)", "key:Enter|key:x:x",
	  "<ul><li>ab</li></ul><div>x</div><ul><li>cd</li></ul>|'x'@1|bP1 iP bt1 it" },
	{ "linest", HOST "<ul><li>ab<ul><li id=a><br></li></ul></li></ul>" END, "R(E('a'),0)", "key:Enter|key:x:x",
	  "<ul><li>ab</li><li>x</li></ul>|'x'@1|bP1 iP bt1 it" },
	{ "lip", HOST "<ul><li><p id=a>abcd</p></li></ul>" END, "R(T('a'),4)", "key:Enter|key:Enter",
	  "<ul><li><p id='a'>abcd</p></li></ul><div><br></div>|DIV@0|bP1 iP bP1 iP" },
	{ "boldend", HOST "<div>ab<b id=a>cd</b></div>" END, "R(T('a'),2)", "key:Enter|key:x:x",
	  "<div>ab<b id='a'>cd</b></div><div><b>x</b></div>|'x'@1|bP1 iP bt1 it" },
	{ "nested", HOST "<div><b><i id=a>abcd</i></b></div>" END, "R(T('a'),2)", "key:Enter|key:x:x",
	  "<div><b><i id='a'>ab</i></b></div><div><b><i>xcd</i></b></div>|'xcd'@1|bP1 iP bt1 it" },
	{ "linkend", HOST "<div>ab<a href=# id=a>cd</a></div>" END, "R(T('a'),2)", "key:Enter|key:x:x",
	  "<div>ab<a href='#' id='a'>cd</a></div><div>x</div>|'x'@1|bP1 iP bt1 it" },
	{ "cell", HOST "<table><tr><td id=a>abcd</td><td>e</td></tr></table>" END, "R(T('a'),2)", "key:Enter",
	  "<table><tbody><tr><td id='a'>ab<br>cd</td><td>e</td></tr></tbody></table>|'cd'@0|bP1 iP" },
	{ "inline", "<span class=h contenteditable>abcd</span>", "R(h.firstChild,2)", "key:Enter|key:x:x",
	  "ab<br>xcd|'xcd'@1|bP1 iP bt1 it" },
	{ "selected", HOST "<div id=a>abcd</div>" END, "R(T('a'),1,T('a'),3)", "key:Enter",
	  "<div id='a'>a</div><div id='a'>d</div>|'d'@0|bP1 iP" },
	{ "selblock", HOST "<div id=a>abcd</div><div>ef</div>" END, "R(T('a'),0,T('a'),4)", "key:Enter|key:x:x",
	  "<div id='a'><br></div><div id='a'>x</div><div>ef</div>|'x'@1|bP1 iP bt1 it" },
	{ "linemid", HOST "<div id=a>abcd</div>" END, "R(T('a'),2)", "key:shift+Enter|key:x:x",
	  "<div id='a'>ab<br>xcd</div>|'xcd'@1|bL1 iL bt1 it" },
	{ "lineend", HOST "<div id=a>abcd</div>" END, "R(T('a'),4)", "key:shift+Enter|key:x:x",
	  "<div id='a'>abcd<br>x</div>|'x'@1|bL1 iL bt1 it" },
	{ "linestart", HOST "<div id=a>abcd</div>" END, "R(T('a'),0)", "key:shift+Enter|key:x:x",
	  "<div id='a'><br>xabcd</div>|'xabcd'@1|bL1 iL bt1 it" },
	{ "control", HOST "<div id=a>abcd</div>" END, "R(T('a'),2)", "key:ctrl+Enter",
	  "<div id='a'>abcd</div>|'abcd'@2|" },
	{ "plain", "<div class=h contenteditable=plaintext-only>abcd</div>", "R(h.firstChild,2)", "key:Enter|key:x:x",
	  "ab\\nxcd|'ab\\nxcd'@4|bL0 iL bt0 it" },
	{ "plainend", "<div class=h contenteditable=PlainText-Only>abcd</div>", "R(h.firstChild,4)", "key:Enter|key:x:x",
	  "abcd\\nx|'abcd\\nx'@6|bL0 iL bt0 it" },
	{ "plainspace", "<div class=h contenteditable=plaintext-only style='white-space:nowrap'>ab</div>",
	  "console.log(getComputedStyle(h).whiteSpace);R(h.firstChild,1)", "key:Enter",
	  "pre-wrap\n" "a\\nb|'a\\nb'@2|bL0 iL" },
	{ "refused", HOST "<div id=a>abcd</div>" END, "addEventListener('textInput',function(e){e.preventDefault()});R(T('a'),2)",
	  "key:Enter", "<div id='a'>abcd</div>|'abcd'@2|bP1" },
	{ "canceled", HOST "<div id=a>abcd</div>" END, "addEventListener('beforeinput',function(e){e.preventDefault()});R(T('a'),2)",
	  "key:shift+Enter", "<div id='a'>abcd</div>|'abcd'@2|bL1" },
	{ "composed", HOST "<p id=a>ab</p>" END, "R(T('a'),2)", "ime:\xe3\x81\x8b|key:Enter|key:x:x",
	  "<p id='a'>ab\xe3\x81\x8b</p><p id='a'>x</p>|'x'@1|bc1 ic bP1 iP bt1 it" },
	{ "committed", HOST "<p id=a>ab</p>" END, "R(T('a'),2)", "ime:\xe3\x81\x8b|commit:\xe3\x81\x8b|key:Enter|key:x:x",
	  "<p id='a'>ab\xe3\x81\x8b</p><p id='a'>x</p>|'x'@1|bc1 ic bc1 ic bP1 iP bt1 it" },
	{ "composeline", HOST "<p id=a>ab</p>" END, "R(T('a'),2)", "ime:\xe3\x81\x8b|key:shift+Enter|key:x:x",
	  "<p id='a'>ab\xe3\x81\x8b<br>x</p>|'x'@1|bc1 ic bL1 iL bt1 it" },
	{ "undone", HOST "<p id=a>ab</p>" END, "R(T('a'),2)", "key:Enter|ime:\xe3\x81\x8b|ime:|key:x:x",
	  "<p id='a'>ab</p><p id='a'>x</p>|'x'@1|bP1 iP bc1 ic bc1 ic bt1 it" },
	{ "undoneitem", HOST "<ul><li id=a>ab</li></ul>" END, "R(T('a'),2)", "key:Enter|ime:\xe3\x81\x8b|ime:|key:x:x",
	  "<ul><li id='a'>ab</li><li id='a'>x</li></ul>|'x'@1|bP1 iP bc1 ic bc1 ic bt1 it" },
	{ "undoneplain", "<div class=h contenteditable=plaintext-only>ab</div>", "R(h.firstChild,2)",
	  "key:Enter|ime:\xe3\x81\x8b|ime:|key:x:x", "ab\\nx|'ab\\nx'@4|bL0 iL bc0 ic bc0 ic bt0 it" },
	{ "callback", HOST "<p id=a>ab<x-move>M</x-move>cd</p>" END "<div id=out></div>",
	  "var moved=false;customElements.define('x-move',class extends HTMLElement{disconnectedCallback(){if(!moved){moved=true;document.getElementById('out').appendChild(this)}}});R(T('a'),2)",
	  "key:Enter", "<p id='a'>abcd</p><p id='a'><br></p>|P@0|bP1 iP" },

	/* Backspace at a block's start and Delete at its end join the lines. */
	{ "joinback", HOST "<p>ab</p><p id=a>cd</p>" END, "R(T('a'),0)", "key:Backspace|key:x:x",
	  "<p>abxcd</p>|'abxcd'@3|bB1 iB bt1 it" },
	{ "joinforward", HOST "<p id=a>ab</p><p>cd</p>" END, "R(T('a'),2)", "key:Delete",
	  "<p id='a'>abcd</p>|'abcd'@2|bF1 iF" },
	{ "joinempty", HOST "<p><br></p><p id=a>cd</p>" END, "R(T('a'),0)", "key:Backspace",
	  "<p>cd</p>|'cd'@0|bB1 iB" },
	{ "joinheading", HOST "<h1>ab</h1><p id=a>cd</p>" END, "R(T('a'),0)", "key:Backspace",
	  "<h1>abcd</h1>|'abcd'@2|bB1 iB" },
	{ "keepheading", HOST "<p><br></p><h1 id=a>cd</h1>" END, "R(T('a'),0)", "key:Backspace",
	  "<h1 id='a'>cd</h1>|'cd'@0|bB1 iB" },
	{ "joinitem", HOST "<ul><li>ab</li><li id=a>cd</li></ul>" END, "R(T('a'),0)", "key:Backspace",
	  "<ul><li>abcd</li></ul>|'abcd'@2|bB1 iB" },
	{ "joinintolist", HOST "<ul><li>ab</li></ul><p id=a>cd</p>" END, "R(T('a'),0)", "key:Backspace",
	  "<ul><li>abcd</li></ul>|'abcd'@2|bB1 iB" },
	{ "joinnested", HOST "<div>ab<div>cd</div></div><div id=a>ef</div>" END, "R(T('a'),0)", "key:Backspace",
	  "<div>ab<div>cdef</div></div>|'cdef'@2|bB1 iB" },
	{ "joinbare", HOST "ab<p id=a>cd</p>ef" END, "R(T('a'),0)", "key:Backspace",
	  "abcd<br>ef|'abcd'@2|bB1 iB" },
	{ "joinouter", HOST "<div>ab<p>cd</p>ef</div>" END, "R(h.firstChild.firstChild,2)", "key:Delete",
	  "<div>abcd<br>ef</div>|'abcd'@2|bF1 iF" },
	{ "joinpre", HOST "<p id=a>ab</p><pre id=b>cd\n\n</pre>" END, "R(T('b'),0)", "key:Backspace",
	  "<p id='a'>abcd</p><pre id='b'>\\n</pre>|'abcd'@2|bB1 iB" },
	{ "joininline", HOST "<p>ab</p><p><i id=a>cd<br>ef</i>gh</p>" END, "R(T('a'),0)", "key:Backspace",
	  "<p>ab<i id='a'>cd</i></p><p><i id='a'>ef</i>gh</p>|'ab'@2|bB1 iB" },
	{ "rule", HOST "<p>z</p><hr><p id=a>cd</p>" END, "R(T('a'),0)", "key:Backspace|key:Backspace",
	  "<p>zcd</p>|'zcd'@1|bB1 iB bB1 iB" },
	{ "keepbefore", HOST "<div><p>zz</p>abcd</div><p id=b>efgh</p>" END, "R(h.firstChild.lastChild,0,T('b'),2)",
	  "key:Backspace", "<div><p>zz</p></div><p id='b'>gh</p>|'gh'@0|bB1 iB" },
	{ "across", HOST "<p id=a>abcd</p><p id=b>efgh</p>" END, "R(T('a'),2,T('b'),2)", "key:x:x",
	  "<p id='a'>abxgh</p>|'abxgh'@3|bt1 it" },
	{ "acrossenter", HOST "<p id=a>abcd</p><p id=b>efgh</p>" END, "R(T('a'),2,T('b'),2)", "key:Enter|key:x:x",
	  "<p id='a'>ab</p><p id='a'>xgh</p>|'xgh'@1|bP1 iP bt1 it" },
	{ "celledge", HOST "<table><tr><td>ab</td><td id=a>cd</td></tr></table>" END, "R(T('a'),0)", "key:Backspace",
	  "<table><tbody><tr><td>ab</td><td id='a'>cd</td></tr></tbody></table>|'cd'@0|bB1" },
	{ "emptycells", HOST "<table><tr><td id=a></td><td></td></tr></table>" END, "R(E('a'),0)", "key:Backspace",
	  "<table><tbody><tr><td id='a'></td><td></td></tr></tbody></table>|TD@0|bB1" },
	{ "aftertable", HOST "<table><tr><td>ab</td></tr></table><p id=a><br></p>" END, "R(E('a'),0)", "key:Backspace",
	  "<table><tbody><tr><td>ab</td></tr></tbody></table>|'ab'@2|bB1 iB" },
	{ "islandedge", HOST "<div contenteditable=false>ab</div><p id=a>cd</p>" END, "R(T('a'),0)", "key:Backspace",
	  "<div contenteditable='false'>ab</div><p id='a'>cd</p>|'cd'@0|bB1" },
	{ "onlyblock", HOST "<p><br></p>" END, "R(h.firstChild,0)", "key:Backspace|key:x:x",
	  "x|'x'@1|bB1 iB bt1 it" },
	{ "onlyitem", HOST "<ul><li><br></li></ul>" END, "R(h.firstChild.firstChild,0)", "key:Backspace|key:x:x",
	  "<div>x</div>|'x'@1|bB1 iB bt1 it" },
	{ "composedjoin", HOST "<p>ab</p><p id=a>cd</p>" END, "R(T('a'),0)", "ime:\xe3\x81\x8b|key:Backspace|key:Backspace",
	  "<p>abcd</p>|'abcd'@2|bc1 ic bB1 iB bB1 iB" },
	{ "composedempty", HOST "<p>ab</p><p id=a><br></p>" END, "R(E('a'),0)", "ime:\xe3\x81\x8b|ime:|key:Backspace",
	  "<p>ab</p>|'ab'@2|bc1 ic bc1 ic bB1 iB" },

	/* A line of bare text among blocks keeps its place when it is emptied, and the caret after a picture stays there. */
	{ "bareline", HOST "a<div>b</div>" END, "R(h.firstChild,1)", "key:Backspace|key:Backspace",
	  "<br><div>b</div>|DIV@0|bB1 iB bB1" },
	{ "baretype", HOST "<div>a</div>b<div>c</div>" END, "R(h.childNodes[1],1)", "key:Backspace|key:x:x",
	  "<div>a</div>x<div>c</div>|'x'@1|bB1 iB bt1 it" },
	{ "barelast", HOST "<div>a</div>b" END, "R(h.lastChild,1)", "key:Backspace",
	  "<div>a</div><br>|DIV@1|bB1 iB" },
	{ "bareitem", HOST "<ul><li id=a>b<ul><li>c</li></ul></li></ul>" END, "R(T('a'),1)", "key:Backspace",
	  "<ul><li id='a'><br><ul><li>c</li></ul></li></ul>|LI@0|bB1 iB" },
	{ "bareenter", HOST "ab<div>b</div>" END, "R(h.firstChild,0,h.firstChild,2)", "key:Enter",
	  "<div><br></div><br><div>b</div>|DIV@1|bP1 iP" },
	{ "barecomposed", HOST "<br><div>b</div>" END, "R(h,0)", "ime:\xe3\x81\x8b|ime:",
	  "<br><div>b</div>|DIV@0|bc1 ic bc1 ic" },
	{ "bareacross", HOST "a<div id=b>b</div>" END, "R(h.firstChild,0,T('b'),0)", "key:Backspace",
	  "<div id='b'>b</div>|'b'@0|bB1 iB" },
	{ "picture", HOST "<img width=20 height=20><div>b</div>" END, "R(h,1)", "key:x:x",
	  "<img width='20' height='20'>x<div>b</div>|'x'@1|bt1 it" },
	{ "pictureback", HOST "<img width=20 height=20><div>b</div>" END, "R(h,1)", "key:Backspace",
	  "<div>b</div>|'b'@0|bB1 iB" },

	/* The spaces on both sides of an inline thing that goes are kept drawn. */
	{ "spacebold", HOST "<p>ab <b id=a>cd</b> ef</p>" END, "R(T('a'),0,T('a'),2)", "key:Backspace",
	  "<p>ab &nbsp;ef</p>|'ab '@3|bB1 iB" },
	{ "spacepicture", HOST "<p>ab   <img width=20 height=20>   cd</p>" END, "R(h.firstChild,2)", "key:Backspace|key:x:x",
	  "<p>ab x&nbsp;cd</p>|'ab x'@4|bB1 iB bt1 it" },
	{ "spacechip", HOST "<div>hi <span contenteditable=false>@jo</span></div>" END, "R(h.firstChild,2)", "key:Backspace|key:x:x",
	  "<div>hi x</div>|'hi x'@4|bB1 iB bt1 it" },
	{ "spacefront", HOST "<p><b id=a>ab</b> cd</p>" END, "R(T('a'),0,T('a'),2)", "key:Backspace",
	  "<p>&nbsp;cd</p>|'\xc2\xa0" "cd'@0|bB1 iB" },
	{ "spacekept", "<div class=h contenteditable style='white-space:pre-wrap'><p>ab  <img width=20 height=20>  cd</p></div>",
	  "R(h.firstChild,2)", "key:Backspace", "<p>ab    cd</p>|'ab  '@4|bB1 iB" },

	/* A blank bare line before a block goes alone, the block staying as it is. */
	{ "blankheading", HOST "ab<br><br><h1 id=a>cd</h1>" END, "R(T('a'),0)", "key:Backspace|key:x:x",
	  "ab<br><h1 id='a'>xcd</h1>|'xcd'@1|bB1 iB bt1 it" },
	{ "blankdelete", HOST "ab<br><br><ul><li>cd</li></ul>" END, "R(h,2)", "key:Delete",
	  "ab<br><ul><li>cd</li></ul>|'cd'@0|bF1 iF" },
	{ "blankjoin", HOST "ab<br><br><p id=a>cd<br>ef</p>" END, "R(T('a'),0)", "key:Backspace|key:Backspace",
	  "abcd<p id='a'>ef</p>|'abcd'@2|bB1 iB bB1 iB" },
	{ "blankpart", HOST "ab<br>xy<h1 id=a>cdef</h1>" END, "R(h.childNodes[2],0,T('a'),2)", "key:x:x",
	  "ab<br><h1 id='a'>xef</h1>|'xef'@1|bt1 it" },

	/* The caret beside a rule in a box of its own, and a table's box with no cells. */
	{ "rulebox", HOST "<p>ab</p><div><hr></div><img width=20 height=20>cd" END, "R(h,2)", "key:Backspace|key:x:x",
	  "<p>ab</p>x<img width='20' height='20'>cd|'x'@1|bB1 iB bt1 it" },
	{ "tablebox", HOST "<div style='display:table'>cd</div><p id=b>ef</p>" END, "R(T('b'),0)", "key:Backspace",
	  "<div style='display:table'>cdef</div>|'cdef'@2|bB1 iB" },

	{ "joincallback", HOST "<div id=a>ab</div><div id=b>cd<x-move>M</x-move></div>" END "<div id=out></div>",
	  "var moved=false;customElements.define('x-move',class extends HTMLElement{disconnectedCallback(){if(!moved){moved=true;document.getElementById('out').appendChild(this)}}});R(T('b'),0)",
	  "key:Backspace", "<div id='a'>abcd</div>|'abcd'@2|bB1 iB" },
};

/* The page of a case around its markup and its setup. */
static const char page_form[] =
	"<!doctype html><html><head><meta charset=utf-8><style>body{margin:0;font:16px/20px monospace}"
	" [contenteditable]{min-height:20px} p{margin:0} ul,ol,h1{margin:0;padding:0 0 0 20px;font:16px/20px monospace}</style></head><body>"
	"<script>var L=[];var NAMES={insertParagraph:'P',insertLineBreak:'L',insertText:'t',insertCompositionText:'c',"
	"deleteContentBackward:'B',deleteContentForward:'F'};"
	"['beforeinput','input'].forEach(function(n){addEventListener(n,function(e){"
	"L.push((n==='beforeinput'?'b':'i')+NAMES[e.inputType]+(n==='beforeinput'?e.getTargetRanges().length:''))},true)});"
	"function T(i){return document.getElementById(i).firstChild}function E(i){return document.getElementById(i)}"
	"function R(a,b,c,d){getSelection().setBaseAndExtent(a,b,c===undefined?a:c,d===undefined?b:d)}</script>"
	"%s<script>var h=document.querySelector('.h');"
	"function node(n,o){return n?(n.nodeType===3?\"'\"+n.data.replace(/\\n/g,'\\\\n')+\"'\":n.nodeName)+'@'+o:'null'}"
	"addEventListener('keydown',function(e){if(e.key==='F2'){e.preventDefault();e.stopImmediatePropagation();h.focus();%s}"
	"if(e.key==='F4'){e.preventDefault();e.stopImmediatePropagation();var s=getSelection();"
	"console.log(h.innerHTML.replace(/\"/g,\"'\").replace(/\\n/g,'\\\\n')+'|'+node(s.focusNode,s.focusOffset)+'|'+L.join(' '))}},true)"
	"</script></body></html>";

/* The console lines of the case running, and how much of them is filled. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* What went wrong so far, and of how many cases. */
static unsigned checks;
static unsigned failures;

static void console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int write_page(const char *path, const struct edit_case *item);
static int press(struct browser_view *view, const char *key, const char *text, unsigned modifiers);
static int act(struct browser_view *view, const char *action);
static void run_case(struct browser_view *view, const char *directory, const struct edit_case *item);

int
main(
	int argc,
	char **argv)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	struct browser_view *view;
	size_t index;
	int error;

	/* The directory of the pages. */
	if (argc < 2) {
		fprintf(stderr, "usage: browser-editing-blocks-host-test BUILD_DIR\n");
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* The threads the engine runs on, then the view. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: the view was not made (%d)\n", error);
		return 2;
	}
	browser_view_focus(view, 1);

	/* Each case on a page of its own. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		run_case(view, argv[1], &cases[index]);
	browser_view_destroy(view);

	/* The summary. */
	printf("%s: %u of %u failed\n", failures == 0 ? "PASS" : "FAIL", failures, checks);
	return failures != 0;
}

/* Keeps a console line of the page. */
static void
console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	(void)context;
	(void)view;
	(void)level;

	/* The line, with a newline before it when it is not the first. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '\n';
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Writes a case's page. */
static int
write_page(
	const char *path,
	const struct edit_case *item)
{
	static char page[PAGE_MAX];
	FILE *file;
	int length;

	/* The page around the markup and the setup. */
	length = snprintf(page, sizeof(page), page_form, item->body, item->setup);
	if (length < 0 || (size_t)length >= sizeof(page))
		return EINVAL;

	/* The file of it. */
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;
	fwrite(page, 1, (size_t)length, file);
	if (fclose(file) != 0)
		return errno;

	/* Succeeded: the page is written. */
	return 0;
}

/* Presses a key and lets it go. */
static int
press(
	struct browser_view *view,
	const char *key,
	const char *text,
	unsigned modifiers)
{
	int error;

	/* Down, with the text a key types, then up. */
	error = browser_view_key(view, key, key, text, 1, 0, modifiers);
	if (error != 0)
		return error;
	error = browser_view_key(view, key, key, "", 0, 0, modifiers);
	return error;
}

/* Does one action of a case. */
static int
act(
	struct browser_view *view,
	const char *action)
{
	const char *rest;
	const char *colon;
	char key[32];
	unsigned modifiers;
	int differs;

	/* A text an input method composes, or commits. */
	if (strncmp(action, "ime:", 4) == 0)
		return browser_view_compose(view, action + 4, -1, (int)strlen(action + 4));
	if (strncmp(action, "commit:", 7) == 0)
		return browser_view_commit_text(view, action + 7, 0, 0);

	/* A key, with the modifiers named before it and the text after it. */
	rest = action + 4;
	modifiers = 0;
	for (;;) {
		if (strncmp(rest, "ctrl+", 5) == 0) {
			modifiers |= BROWSER_MOD_CTRL;
			rest += 5;
		} else if (strncmp(rest, "shift+", 6) == 0) {
			modifiers |= BROWSER_MOD_SHIFT;
			rest += 6;
		} else {
			break;
		}
	}
	colon = strchr(rest, ':');
	if (colon == NULL)
		return press(view, rest, "", modifiers);
	snprintf(key, sizeof(key), "%.*s", (int)(colon - rest), rest);
	differs = strcmp(key, "Space");
	if (differs == 0)
		snprintf(key, sizeof(key), " ");
	return press(view, key, colon + 1, modifiers);
}

/* Loads a case's page, does its actions and compares the state it shows. */
static void
run_case(
	struct browser_view *view,
	const char *directory,
	const struct edit_case *item)
{
	char path[1024];
	char actions[512];
	char *action;
	char *next;
	int error;

	/* The page. */
	checks++;
	snprintf(path, sizeof(path), "%s/%s.html", directory, item->name);
	error = write_page(path, item);
	if (error == 0) {
		char url[1100];

		snprintf(url, sizeof(url), "file://%s", path);
		error = browser_view_load(view, url);
	}
	if (error != 0) {
		printf("FAIL %s: not loaded (%d)\n", item->name, error);
		failures++;
		return;
	}
	browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	output_used = 0;
	output[0] = '\0';

	/* The selection, the actions, then the state. */
	error = press(view, "F2", "", 0);
	snprintf(actions, sizeof(actions), "%s", item->actions);
	for (action = actions; error == 0 && action != NULL; action = next) {
		next = strchr(action, '|');
		if (next != NULL)
			*next++ = '\0';
		error = act(view, action);
		browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
	}
	if (error == 0)
		error = press(view, "F4", "", 0);
	if (error != 0) {
		printf("FAIL %s: an action was not taken (%d)\n", item->name, error);
		failures++;
		return;
	}

	/* What was expected. */
	if (strcmp(output, item->expected) != 0) {
		printf("FAIL %s:\n  got      %s\n  expected %s\n", item->name, output, item->expected);
		failures++;
	}
}
