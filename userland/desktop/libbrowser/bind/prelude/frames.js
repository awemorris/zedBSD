// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- window.length: how many frames the document has (window[n], also as frames[n], is the global's own: bind/window.c)
  if (!Object.getOwnPropertyDescriptor(g, 'length')) {
    OBJECT_DEFINE_PROPERTY(g, 'length', { get: function () { return native.windowFrame(g); }, configurable: true, enumerable: true });
  }
