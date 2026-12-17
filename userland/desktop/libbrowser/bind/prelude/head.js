// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The web platform pieces that are written in the page's own language.
// tools/gen-prelude.py joins the files of bind/prelude/ into bind/prelude-source.inc, the C string bind/prelude.c runs.
// It is a function of the natives (parseURL, setURL, scrollToFragment, fire, setHyperlinkFollower, nodeRect, colorScheme) and the global object.
(function (native, g) {
  'use strict';
  var parseURL = native.parseURL;
  function def(o, name, f) { Object.defineProperty(o, name, { value: f, writable: true, configurable: true, enumerable: false }); }
  function hidden(o, name, v) { Object.defineProperty(o, name, { value: v, writable: true, configurable: true, enumerable: false }); }
  function tag(C, name) { Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true }); }
  var KEY = {};

