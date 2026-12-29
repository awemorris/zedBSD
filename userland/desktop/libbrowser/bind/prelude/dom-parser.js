// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- DOMParser: parseFromString makes a Document with no browsing context from text (the native does the parse).
  (function () {
    var parsers = new WeakSet();
    var TYPES = ['text/html', 'text/xml', 'application/xml', 'application/xhtml+xml', 'image/svg+xml'];
    class DOMParser {
      constructor() { parsers.add(this); }
      parseFromString(string, type) {
        var text;
        if (!parsers.has(this)) throw new TypeError('Illegal invocation');
        if (arguments.length < 2) throw new TypeError("Failed to execute 'parseFromString' on 'DOMParser': 2 arguments required, but only " + arguments.length + ' present.');
        text = String(string);
        type = String(type);
        if (TYPES.indexOf(type) < 0) throw new TypeError("Failed to execute 'parseFromString' on 'DOMParser': The provided value '" + type + "' is not a valid enum value of type SupportedType.");
        return native.parseDocument(native.trustedString(string, text, 'DOMParser parseFromString'), type, false);
      }
    }
    tag(DOMParser, 'DOMParser');
    def(g, 'DOMParser', DOMParser);
  })();

  // ---- XMLSerializer: serializeToString writes a node as XML (the native does the writing and checks the node).
  (function () {
    var serializers = new WeakSet();
    class XMLSerializer {
      constructor() { serializers.add(this); }
      serializeToString(node) {
        if (!serializers.has(this)) throw new TypeError('Illegal invocation');
        return native.serializeXml(node);
      }
    }
    tag(XMLSerializer, 'XMLSerializer');
    def(g, 'XMLSerializer', XMLSerializer);
  })();
