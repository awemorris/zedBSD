/* Makes the frames of the page and what each loads.  Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib */

/* The markup of a frame's document, whose files are in a directory of its own. */
function contentOf(name) {
	var files = "file://@DIR@/" + name.replace(/ /g, "-") + "/";

	return "<link rel=stylesheet href='" + files + "sheet.css'>" +
	    "<link rel=stylesheet href='data:text/css,%23data{height:55px}'>" +
	    "<style>@import url('" + files + "import.css');" +
	    "@font-face { font-family: wide; src: url('" + files + "wide.ttf'); }" +
	    "#back { width: 1px; height: 1px; background: url('" + files + "back.svg'); }" +
	    "span { font: 40px wide, sans-serif; } i { font: 40px sans-serif; }</style>" +
	    "<div id=sheet></div><div id=import></div><div id=data></div><div id=back></div><span id=wide>iiiiiiii</span><br><i id=plain>iiiiiiii</i>" +
	    "<img id=picture src='" + files + "picture.svg'><audio id=sound preload=auto src='" + files + "sound.wav'></audio>" +
	    "<script src='" + files + "script.js'><\/script>" +
	    "<script>setTimeout(function () {" +
	    "var at = function (id) { return document.getElementById(id); };" +
	    "top.postMessage('" + name + ": sheet ' + (at('sheet').offsetHeight === 77) + ' import ' + (at('import').offsetHeight === 66) +" +
	    "' data ' + (at('data').offsetHeight === 55) + ' font ' + (at('wide').offsetWidth > at('plain').offsetWidth * 1.5) +" +
	    "' picture ' + (at('picture').naturalWidth === 7) + ' sound ' + (at('sound').readyState > 0) + ' script ' + (window.ran === 1), '*');" +
	    "}, 2000);<\/script>";
}

/* Adds a frame: one of an address, or (null) one whose document is the markup as a string. */
function frameOf(name, address, sandbox) {
	var frame = document.createElement("iframe");

	if (sandbox !== "")
		frame.setAttribute("sandbox", sandbox);
	if (address !== null)
		frame.src = address;
	else
		frame.srcdoc = contentOf(name);
	document.body.appendChild(frame);
}
