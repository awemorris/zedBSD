// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Language additions
  if (!Object.fromEntries) {
    hidden(Object, 'fromEntries', function fromEntries(entries) {
      var o = {}, e;
      for (e of entries) o[e[0]] = e[1];
      return o;
    });
  }
  if (!String.prototype.matchAll) {
    hidden(String.prototype, 'matchAll', function matchAll(re) {
      var s = String(this), r, out = [], m;
      if (typeof re === 'string') r = new RegExp(re, 'g');
      else {
        if (re instanceof RegExp && !re.global) throw new TypeError('String.prototype.matchAll needs a global RegExp, and this one has no g flag');
        r = new RegExp(re.source, re.flags); r.lastIndex = re.lastIndex;
      }
      while ((m = r.exec(s)) !== null) { out.push(m); if (m[0] === '') r.lastIndex++; }
      return out[Symbol.iterator]();
    });
  }
  if (!g.AggregateError) {
    class AggregateError extends Error {
      constructor(errors, message) {
        super(message);
        hidden(this, 'errors', Array.from(errors));
        hidden(this, 'name', 'AggregateError');
      }
    }
    hidden(g, 'AggregateError', AggregateError);
  }
  if (!Error.captureStackTrace) {
    hidden(Error, 'captureStackTrace', function captureStackTrace(o) {
      hidden(o, 'stack', String(o && o.name ? o.name + ': ' + o.message : o));
    });
  }

