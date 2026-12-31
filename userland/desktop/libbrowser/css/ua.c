/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user agent's style sheet: the default look of HTML elements, written
 * for browser after the rendering section of the HTML Standard
 * (the first pass: display, margins, fonts, lists and links; and the form
 * controls' look, after Chromium's sheet).  noscript is not
 * rendered where scripting is enabled (the scripting media feature); a
 * document in a sandbox that does not allow scripts has it disabled.
 */

#include "css/internal.h"

/*
 * The sheet's text.  Elements that are not rendered are display: none;
 * the block elements, the headings and the lists get their usual margins.
 * Every rule is in the HTML namespace: the cascade applies the sheet to
 * HTML elements only, so [hidden], [popover], [dir] and the element names
 * do not reach SVG or MathML elements.
 */
const char css_user_agent_sheet[] =
	"html, address, blockquote, body, center, dialog, div, figure, figcaption, footer, form, header, hr,"
	" legend, listing, main, p, plaintext, pre, search, xmp, article, aside, h1, h2, h3, h4, h5, h6, hgroup,"
	" nav, section, dir, dd, dl, dt, menu, ol, ul, details, summary, fieldset, optgroup { display: block; }\n"
	"area, base, basefont, datalist, head, link, meta, noembed, noframes, param, rp, script, style,"
	" template, title { display: none; }\n"
	" slot { display: contents; }\n"
	"[hidden]:not([hidden=until-found i]) { display: none; }\n"
	"audio:not([controls]) { display: none !important; }\n"
	"[hidden=until-found i] { content-visibility: hidden; }\n"
	"dialog:not([open]) { display: none; }\n"
	"dialog { position: absolute; left: 0; right: 0; width: fit-content; height: fit-content; margin: auto; border: solid; padding: 1em;"
	" color: CanvasText; background-color: Canvas; }\n"
	"dialog:modal { position: fixed; top: 0; bottom: 0; overflow: auto; }\n"
	"[popover] { position: fixed; top: 0; right: 0; bottom: 0; left: 0; width: fit-content; height: fit-content; margin: auto; border: solid; padding: 0.25em;"
	" overflow: auto; color: CanvasText; background-color: Canvas; }\n"
	"[popover]:not(:popover-open):not(dialog[open]) { display: none; }\n"
	"dialog:popover-open { display: block; }\n"
	"dialog::backdrop, [popover]::backdrop { display: block; position: fixed; top: 0; right: 0; bottom: 0; left: 0; }\n"
	"dialog:modal::backdrop { background-color: rgba(0, 0, 0, 0.1); }\n"
	"[popover]:not(:modal)::backdrop { pointer-events: none !important; }\n"
	/* A fullscreen iframe shows its document alone; the root of a document with a fullscreen element does not scroll. */
	"iframe:fullscreen { border: none !important; padding: 0 !important; }\n"
	":root:-internal-fullscreen-ancestor { overflow: hidden !important; }\n"
	"li { display: list-item; }\n"
	"details > summary:first-of-type { display: list-item; list-style: disclosure-closed inside; }\n"
	"details[open] > summary:first-of-type { list-style-type: disclosure-open; }\n"
	"details::details-content { display: block; content-visibility: hidden; }\n"
	"details[open]::details-content { content-visibility: visible; }\n"
	"table { display: table; }\n"
	"tr { display: table-row; }\n"
	"td, th { display: table-cell; }\n"
	"thead, tbody, tfoot { display: table-row-group; }\n"
	"caption { display: table-caption; text-align: -webkit-center; }\n"
	"col { display: table-column; }\n"
	"colgroup { display: table-column-group; }\n"
	"table { border-spacing: 2px; border-collapse: separate; box-sizing: border-box; text-indent: 0; }\n"
	"thead, tbody, tfoot, tr, colgroup { border-color: inherit; }\n"
	"thead, tbody, tfoot { vertical-align: middle; }\n"
	"tr, td, th { vertical-align: inherit; }\n"
	/* A form that the parser leaves empty in a table takes no place (the HTML Standard's rendering section). */
	":is(table, thead, tbody, tfoot, tr) > form { display: none !important; }\n"
	"html { color: CanvasText; font-family: serif; font-size: medium; line-height: normal; }\n"
	":root { view-transition-name: root; }\n"
	"body { margin: 8px; }\n"
	"p, blockquote, figure, listing, plaintext, pre, xmp, dl { margin-block-start: 1em; margin-block-end: 1em; }\n"
	"blockquote, figure { margin-inline-start: 40px; margin-inline-end: 40px; }\n"
	"q::before { content: open-quote; }\n"
	"q::after { content: close-quote; }\n"
	"dd { margin-inline-start: 40px; }\n"
	"h1 { font-size: 2em; margin-block-start: 0.67em; margin-block-end: 0.67em; font-weight: bold; }\n"
	"h2 { font-size: 1.5em; margin-block-start: 0.83em; margin-block-end: 0.83em; font-weight: bold; }\n"
	"h3 { font-size: 1.17em; margin-block-start: 1em; margin-block-end: 1em; font-weight: bold; }\n"
	"h4 { font-size: 1em; margin-block-start: 1.33em; margin-block-end: 1.33em; font-weight: bold; }\n"
	"h5 { font-size: 0.83em; margin-block-start: 1.67em; margin-block-end: 1.67em; font-weight: bold; }\n"
	"h6 { font-size: 0.67em; margin-block-start: 2.33em; margin-block-end: 2.33em; font-weight: bold; }\n"
	"ul, ol, menu, dir { margin-block-start: 1em; margin-block-end: 1em; padding-inline-start: 40px; }\n"
	"ol { list-style-type: decimal; }\n"
	"ul ul, ol ul { list-style-type: circle; }\n"
	"ul ul ul, ol ul ul, ul ol ul, ol ol ul { list-style-type: square; }\n"
	"ul ul, ul ol, ol ol, ol ul { margin-block-start: 0; margin-block-end: 0; }\n"
	"b, strong { font-weight: bolder; }\n"
	"th { font-weight: bold; }\n"
	"i, em, cite, dfn, var, address { font-style: italic; }\n"
	"pre, code, kbd, samp, tt, listing, plaintext, xmp { font-family: monospace; }\n"
	"pre, listing, plaintext, xmp { white-space: pre; }\n"
	"small { font-size: smaller; }\n"
	"big { font-size: larger; }\n"
	"sub, sup { font-size: smaller; }\n"
	"sub { vertical-align: sub; }\n"
	"sup { vertical-align: super; }\n"
	"ruby, rt { text-indent: 0; }\n"
	"ruby { display: ruby; }\n"
	"rt { line-height: normal; text-emphasis: none; }\n"
	"ruby > rt { display: ruby-text; font-size: 50%; text-align: start; }\n"
	"a:link, a:visited { color: LinkText; text-decoration: underline; cursor: pointer; }\n"
	"u, ins { text-decoration: underline; }\n"
	"s, strike, del { text-decoration: line-through; }\n"
	"abbr[title], acronym[title] { text-decoration: dotted underline; }\n"
	"center { text-align: -webkit-center; }\n"
	"[dir=rtl i] { direction: rtl; }\n"
	"[dir=ltr i] { direction: ltr; }\n"
	"bdi, output, [dir] { unicode-bidi: isolate; }\n"
	"pre[dir=auto i], textarea[dir=auto i] { unicode-bidi: plaintext; }\n"
	"bdo, bdo[dir] { unicode-bidi: isolate-override; }\n"
	"[contenteditable] { overflow-wrap: break-word; }\n"
	"[contenteditable=plaintext-only i] { white-space: pre-wrap !important; }\n"
	"hr { color: gray; border-style: inset; border-width: 1px; margin-block-start: 0.5em; margin-block-end: 0.5em; margin-inline-start: auto; margin-inline-end: auto; overflow: hidden; unicode-bidi: isolate; }\n"
	"td, th { padding: 1px; }\n"
	"th { text-align: -internal-center; }\n"
	"mark { background-color: yellow; color: black; }\n"
	"fieldset { margin-inline-start: 2px; margin-inline-end: 2px; border: 2px groove threedface;"
	" padding: 0.35em 0.75em 0.625em; min-inline-size: min-content; }\n"
	"legend { padding-inline-start: 2px; padding-inline-end: 2px; }\n"
	"iframe { border: 2px inset; overflow: clip !important; overflow-clip-margin: content-box !important; }\n"
	"img, video, canvas, embed, object, input[type=image i] { overflow: clip; overflow-clip-margin: content-box; }\n"
	"video { object-fit: contain; }\n"
	"iframe[frameborder=\"0\"], iframe[frameborder=\"no\" i] { border: none; }\n"
	"@media (scripting) { noscript { display: none !important; } }\n"
	/* A progress bar and a meter are drawn by the boxes inside them, or a progress bar in the theme's look by the painting (as Chromium's sheet). */
	"meter, progress { display: inline-block; box-sizing: border-box; block-size: 1em; vertical-align: -0.2em; }\n"
	"progress { inline-size: 10em; }\n"
	"meter { inline-size: 5em; }\n"
	"progress::-webkit-progress-inner-element { display: block; box-sizing: inherit; inline-size: 100%; block-size: 100%; }\n"
	"progress::-webkit-progress-bar { display: block; box-sizing: border-box; inline-size: 100%; block-size: 100%; background-color: gray; }\n"
	"progress::-webkit-progress-value { display: block; box-sizing: border-box; background-color: green; }\n"
	"meter::-webkit-meter-inner-element { display: grid; grid-template-rows: 1fr [line1] 2fr [line2] 1fr; position: relative;"
	" box-sizing: inherit; inline-size: 100%; block-size: 100%; }\n"
	"meter::-webkit-meter-bar { display: block; position: absolute; grid-row: line1 / line2; align-self: unsafe center; overflow: hidden;"
	" box-sizing: border-box; inline-size: 100%; block-size: 100%; background: linear-gradient(#ddd, #eee 20%, #ccc 45%, #ccc 55%, #ddd); }\n"
	"meter::-webkit-meter-optimum-value { display: block; box-sizing: border-box;"
	" background: linear-gradient(#ad7, #cea 20%, #7a3 45%, #7a3 55%, #ad7); }\n"
	"meter::-webkit-meter-suboptimum-value { display: block; box-sizing: border-box;"
	" background: linear-gradient(#fe7, #ffc 20%, #db3 45%, #db3 55%, #fe7); }\n"
	"meter::-webkit-meter-even-less-good-value { display: block; box-sizing: border-box;"
	" background: linear-gradient(#f77, #fcc 20%, #d44 45%, #d44 55%, #f77); }\n"
	"meter::-webkit-meter-bar:-internal-native-look { background: light-dark(#efefef, #3b3b3b);"
	" border: thin solid light-dark(rgba(118, 118, 118, 0.3), #858585); border-radius: 20px; }\n"
	"meter::-webkit-meter-optimum-value:-internal-native-look { background: light-dark(#107c10, #74b374); }\n"
	"meter::-webkit-meter-suboptimum-value:-internal-native-look { background: light-dark(#ffb900, #f2c812); }\n"
	"meter::-webkit-meter-even-less-good-value:-internal-native-look { background: light-dark(#d83b01, #e98f6d); }\n"
	"marquee { display: inline-block; width: -webkit-fill-available; text-align: initial; overflow: hidden !important; }\n"
	"marquee:not([direction=up i], [direction=down i]) { white-space: nowrap; }\n"
	"input, textarea, select, button { margin: 0; font-size: 13.333333px; font-family: sans-serif;"
	" font-weight: normal; font-style: normal; color: FieldText; line-height: normal; text-align: start; text-transform: none; text-indent: 0; letter-spacing: normal; word-spacing: normal;"
	" display: inline-block; white-space: normal; }\n"
	"input { padding: 1px 2px; border: 2px inset light-dark(#767676, #858585); background-color: Field; cursor: text; }\n"
	"input[type=hidden] { display: none; cursor: default; }\n"
	"input[type=search] { box-sizing: border-box; }\n"
	"input[type=submit], input[type=button], input[type=reset], button {"
	" padding: 1px 6px; border: 2px outset ButtonBorder; background-color: ButtonFace; color: ButtonText; box-sizing: border-box;"
	" text-align: center; cursor: default; }\n"
	"input[type=image] { appearance: none; padding: 0; border: none; background-color: transparent; cursor: pointer; }\n"
	"input[type=submit], input[type=button], input[type=reset], input[type=image] {"
	" white-space: pre; }\n"
	"input[type=checkbox] { margin: 3px 3px 3px 4px; padding: 0; border: none; background-color: transparent;"
	" box-sizing: border-box; cursor: default; }\n"
	"input[type=radio] { margin: 3px 3px 0 5px; padding: 0; border: none; background-color: transparent;"
	" box-sizing: border-box; cursor: default; }\n"
	"input[type=range] { margin: 2px; padding: 0; border: none; cursor: default; color: #9d968e; }\n"
	"input[type=range]:disabled { background-color: transparent; color: #c5c5c5; }\n"
	"input[type=color] { width: 50px; height: 27px; padding: 1px 2px; border: 1px solid ButtonBorder;"
	" background-color: ButtonFace; box-sizing: border-box; cursor: default; }\n"
	"input[type=file] { padding: 0; border: none; background-color: transparent; }\n"
	"input[type=file]:disabled { color: light-dark(rgb(84, 84, 84), rgb(170, 170, 170)); }\n"
	"input[type=file], input[type=date], input[type=datetime-local],"
	" input[type=month], input[type=week], input[type=time] { cursor: default; }\n"
	"input[type=date], input[type=datetime-local], input[type=month], input[type=week], input[type=time] {"
	" padding: 0; padding-inline-start: 1px; font-family: monospace; }\n"
	"select { border: 1px solid light-dark(#767676, #858585); background-color: Field; box-sizing: border-box; cursor: default; }\n"
	"select:not([multiple]):is(:not([size]), [size=\"\"], [size=\"0\"], [size=\"1\"]) { background-color: ButtonFace; }\n"
	"label { cursor: default; }\n"
	"optgroup { font-weight: bolder; }\n"
	"option { font-weight: normal; display: block; padding-inline: 2px; padding-block: 0 1px; white-space: nowrap;"
	" min-block-size: 1.2em; }\n"
	"textarea { font-family: monospace; padding: 2px; border: 1px solid light-dark(#767676, #858585); background-color: Field;"
	" white-space: pre-wrap; overflow-wrap: break-word; overflow: auto; cursor: text; resize: auto; }\n"
	"input:disabled, textarea:disabled { cursor: default; color: light-dark(rgb(84, 84, 84), rgb(170, 170, 170));"
	" background-color: light-dark(rgba(239, 239, 239, 0.3), rgba(59, 59, 59, 0.3)); border-color: rgba(118, 118, 118, 0.3); }\n"
	"input[type=checkbox]:disabled, input[type=radio]:disabled, input[type=range]:disabled, input[type=file]:disabled,"
	" input[type=image]:disabled { background-color: transparent; }\n"
	"input[type=submit]:disabled, input[type=button]:disabled, input[type=reset]:disabled, input[type=color]:disabled, button:disabled {"
	" color: light-dark(rgba(16, 16, 16, 0.3), rgba(255, 255, 255, 0.3)); background-color: light-dark(rgba(239, 239, 239, 0.3), rgba(19, 1, 1, 0.3));"
	" border-color: light-dark(rgba(118, 118, 118, 0.3), rgba(195, 195, 195, 0.3)); }\n"
	"select:disabled { opacity: 0.7; color: light-dark(#808080, #aaaaaa); border-color: rgba(118, 118, 118, 0.3); }\n"
	"textarea[wrap=\"off\" i] { white-space: pre; overflow-wrap: normal; }\n"
	":root::view-transition { display: block; position: absolute; top: 0; right: 0; bottom: 0; left: 0; }\n"
	":root::view-transition-group(*) { display: block; position: absolute; top: 0; left: 0;"
	" animation-name: -ua-view-transition-group; animation-duration: 0.25s; animation-fill-mode: both; }\n"
	":root::view-transition-image-pair(*) { display: block; position: absolute; top: 0; right: 0; bottom: 0; left: 0;"
	" isolation: isolate; animation-duration: inherit; animation-fill-mode: inherit; animation-delay: inherit; animation-play-state: inherit; animation-timing-function: inherit;"
	" animation-iteration-count: inherit; animation-direction: inherit; }\n"
	":root::view-transition-old(*), :root::view-transition-new(*) { display: block; position: absolute; top: 0; left: 0;"
	" inline-size: 100%; block-size: auto; animation-duration: inherit; animation-fill-mode: inherit; animation-delay: inherit;"
	" animation-play-state: inherit; animation-timing-function: inherit; animation-iteration-count: inherit; animation-direction: inherit; }\n"
	":root::view-transition-old(*) { animation-name: -ua-view-transition-fade-out, -ua-mix-blend-mode-plus-lighter; }\n"
	":root::view-transition-new(*) { animation-name: -ua-view-transition-fade-in, -ua-mix-blend-mode-plus-lighter; }\n"
	":root::view-transition-old(*):only-child { animation-name: -ua-view-transition-fade-out; }\n"
	":root::view-transition-new(*):only-child { animation-name: -ua-view-transition-fade-in; }\n"
	/* They move and fade by the layout; the rules give them clocks, so that they run and end as any animation does. */
	"@keyframes -ua-view-transition-group { to { } }\n"
	"@keyframes -ua-view-transition-fade-out { to { } }\n"
	"@keyframes -ua-view-transition-fade-in { to { } }\n"
	"@keyframes -ua-mix-blend-mode-plus-lighter { to { } }\n";

/* The rules of the user agent for the documents in quirks mode alone. */
const char css_user_agent_quirks_sheet[] =
	"input:not([type=image i]), textarea { box-sizing: border-box; }\n"
	"img[align=left i] { margin-right: 3px; }\n"
	"img[align=right i] { margin-left: 3px; }\n"
	"form { margin-block-end: 1em; }\n";

/*
 * The rules of the user agent that elements of every namespace take, SVG and
 * MathML too: a fullscreen element fills the viewport over a black backdrop
 * (the Fullscreen Standard's); the document element, which fills it already,
 * is left as it is.
 */
const char css_user_agent_any_sheet[] =
	":not(:root):fullscreen { position: fixed !important; top: 0 !important; right: 0 !important; bottom: 0 !important; left: 0 !important;"
	" margin: 0 !important; box-sizing: border-box !important; min-width: 0 !important; max-width: none !important; min-height: 0 !important;"
	" max-height: none !important; width: 100% !important; height: 100% !important; transform: none !important; object-fit: contain; }\n"
	":not(:root):fullscreen::backdrop { display: block; position: fixed; top: 0; right: 0; bottom: 0; left: 0; background-color: black; }\n";

/*
 * The rules of the user agent for the MathML elements alone (MathML Core):
 * every one of them is laid out as math at a font size that follows its
 * math-depth, the parts of fractions and scripts are smaller and compact,
 * what annotates a formula is not shown, and the table of a matrix is a table.
 */
const char css_user_agent_math_sheet[] =
	"* { font-size: math; display: block math; writing-mode: horizontal-tb !important; }\n"
	"math { direction: ltr; text-indent: 0; letter-spacing: normal; line-height: normal; word-spacing: normal; font-family: math;"
	" font-size: inherit; font-style: normal; font-weight: normal; display: inline math; math-style: compact; math-shift: normal; math-depth: 0; }\n"
	"math[display=block i] { display: block math; math-style: normal; }\n"
	"math[display=inline i] { display: inline math; math-style: compact; }\n"
	"[displaystyle=false i] { math-style: compact; }\n"
	"[displaystyle=true i] { math-style: normal; }\n"
	"semantics > :not(:first-child), maction > :not(:first-child) { display: none; }\n"
	"mfrac { padding-inline: 1px; }\n"
	"mfrac > * { math-depth: auto-add; math-style: compact; }\n"
	"msub > :not(:first-child), msup > :not(:first-child), msubsup > :not(:first-child), mmultiscripts > :not(:first-child),"
	" munder > :not(:first-child), mover > :not(:first-child), munderover > :not(:first-child) { math-depth: add(1); math-style: compact; }\n"
	"munder[accentunder=true i] > :nth-child(2), mover[accent=true i] > :nth-child(2), munderover[accentunder=true i] > :nth-child(2),"
	" munderover[accent=true i] > :nth-child(3) { font-size: inherit; }\n"
	"mroot > :not(:first-child) { math-depth: add(2); math-style: compact; }\n"
	"mfrac > :nth-child(2), msub > :nth-child(2), msubsup > :nth-child(2), mmultiscripts > :nth-child(even), msqrt, mroot { math-shift: compact; }\n"
	"mi { text-transform: math-auto; }\n"
	"mi[mathvariant=normal i] { text-transform: none; }\n"
	"merror { border: 1px solid red; background-color: lightyellow; }\n"
	"mphantom { visibility: hidden; }\n"
	"mtable { display: table; math-style: compact; }\n"
	"mtr { display: table-row; }\n"
	"mtd { display: table-cell; text-align: -webkit-center; padding: 0.5ex 0.4em; }\n";
