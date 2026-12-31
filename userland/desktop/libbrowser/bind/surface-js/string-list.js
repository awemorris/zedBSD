// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // DOMStringList: a fixed list of strings, what location.ancestorOrigins gives (bind/environment.c).  The source names
  // no global and calls no method of a built-in prototype: it reads the text it is given character by character.
  var call = host.call;
  var create = host.create;
  var defineProperty = host.defineProperty;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());

  // The strings of a receiver, or a TypeError.
  function strings(receiver) {
    var list = call(weakMapGet, records, receiver);
    if (list === undefined) throw new TypeError('Illegal invocation');
    return list;
  }

  function missing(op) {
    return new TypeError(`Failed to execute '${op}' on 'DOMStringList': 1 argument required, but only 0 present.`);
  }

  // Makes the list of the lines of a text, each ended by LF, with a read-only property for each place.
  function make(text) {
    var object = create(host.prototype('DOMStringList'));
    var list = { __proto__: null, length: 0 };
    var line = '';
    var i;
    for (i = 0; i < text.length; i++) {
      if (text[i] !== '\n') {
        line = `${line}${text[i]}`;
        continue;
      }
      list[list.length] = line;
      defineProperty(object, list.length, { __proto__: null, value: line, enumerable: true, configurable: true, writable: false });
      list.length++;
      line = '';
    }
    call(weakMapSet, records, object, list);
    host.brand(object, 'DOMStringList');
    return object;
  }

  return {
    __make: make,
    DOMStringList: {
      get_length: function (receiver) { return strings(receiver).length; },
      item: function (receiver, index) {
        var list = strings(receiver);
        var place;
        if (arguments.length < 2) throw missing('item');
        place = index >>> 0;
        return place < list.length ? list[place] : null;
      },
      contains: function (receiver, value) {
        var list = strings(receiver);
        var wanted;
        var i;
        if (arguments.length < 2) throw missing('contains');
        wanted = `${value}`;
        for (i = 0; i < list.length; i++)
          if (list[i] === wanted) return true;
        return false;
      }
    }
  };
})
