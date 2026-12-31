// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Makes, once for an owner (a sheet, an @media rule), its MediaList: read() gives the text it lists and write(text) sets it.
  var mediaListOf = null;
  // Parses a CSS descriptor block into [name, value, important] entries (shared with fonts.js).
  var fontDescriptors = null;
  // Strips CSS comments outside strings and escapes (shared with fonts.js).
  var fontStripComments = null;
  // The @import rule each sheet given by a rule.styleSheet came from (sheet to rule), for its ownerRule and media.
  var importRules = new SAFE_WEAK_MAP();
  // The detached style elements backing constructed CSSStyleSheet instances (sheet to holder element).
  var constructedHolders = new SAFE_WEAK_MAP();
  // Parsed @property descriptors for CSSPropertyRule instances (rule to [name, syntax, inherits, initialValue] or null).
  var propertyRuleData = new SAFE_WEAK_MAP();
  // The descriptors of CSSViewTransitionRule instances (rule to [navigation, frozen types, types given]).
  var viewTransitionData = new SAFE_WEAK_MAP();

  // ---- CSSOM rule objects.  The engine keeps each top-level rule of a sheet as source text (native.ruleInfo, native.ruleReplace);
  // the objects here are parsed from that text, and any change to one is written back as the rule's canonical text.
  if (typeof document !== 'undefined' && typeof g.CSSStyleSheet === 'function' && !g.CSSPositionTryRule) (function () {
    var RK = {};
    var SheetProto = g.CSSStyleSheet.prototype;
    var nativeRules = Object.getOwnPropertyDescriptor(SheetProto, 'cssRules');
    if (!nativeRules || !nativeRules.get) return;
    var nativeInsert = SheetProto.insertRule;
    var STR_SLICE = UNCURRY(String.prototype.slice);
    var STR_LOWER = UNCURRY(String.prototype.toLowerCase);
    var STR_TRIM = UNCURRY(String.prototype.trim);
    var STR_CHAR_CODE_AT = UNCURRY(String.prototype.charCodeAt);
    var STR_FROM_CHAR_CODE = String.fromCharCode;
    var ARR_PUSH = UNCURRY(Array.prototype.push), STRING_FROM_CODE_POINT = String.fromCodePoint;
    var ARR_JOIN = UNCURRY(Array.prototype.join);
    var ARR_SPLICE = UNCURRY(Array.prototype.splice);
    var ARR_VALUES = Array.prototype.values;
    var OBJECT_FREEZE = Object.freeze;
    var RE_EXEC = UNCURRY(RegExp.prototype.exec);
    var RE_TEST = UNCURRY(RegExp.prototype.test);
    var CSS_DECL_PROTO = g.CSSStyleDeclaration ? g.CSSStyleDeclaration.prototype : null;
    var NATIVE_DECL_SET_PROP = CSS_DECL_PROTO && typeof CSS_DECL_PROTO.setProperty === 'function' ? UNCURRY(CSS_DECL_PROTO.setProperty) : null;
    var NATIVE_DECL_GET_PROP = CSS_DECL_PROTO && typeof CSS_DECL_PROTO.getPropertyValue === 'function' ? UNCURRY(CSS_DECL_PROTO.getPropertyValue) : null;
    var NATIVE_DECL_REMOVE_PROP = CSS_DECL_PROTO && typeof CSS_DECL_PROTO.removeProperty === 'function' ? UNCURRY(CSS_DECL_PROTO.removeProperty) : null;
    var NATIVE_DECL_GET_PRIO = CSS_DECL_PROTO && typeof CSS_DECL_PROTO.getPropertyPriority === 'function' ? UNCURRY(CSS_DECL_PROTO.getPropertyPriority) : null;
    var NATIVE_DECL_ITEM = CSS_DECL_PROTO && typeof CSS_DECL_PROTO.item === 'function' ? UNCURRY(CSS_DECL_PROTO.item) : null;
    var NATIVE_DECL_CSSTEXT_DESC = CSS_DECL_PROTO ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(CSS_DECL_PROTO, 'cssText') : null;
    var NATIVE_DECL_CSSTEXT_GET = NATIVE_DECL_CSSTEXT_DESC && NATIVE_DECL_CSSTEXT_DESC.get ? UNCURRY(NATIVE_DECL_CSSTEXT_DESC.get) : null;
    var NATIVE_DECL_CSSTEXT_SET = NATIVE_DECL_CSSTEXT_DESC && NATIVE_DECL_CSSTEXT_DESC.set ? UNCURRY(NATIVE_DECL_CSSTEXT_DESC.set) : null;
    var NATIVE_DECL_LENGTH_DESC = CSS_DECL_PROTO ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(CSS_DECL_PROTO, 'length') : null;
    var NATIVE_DECL_LENGTH_GET = NATIVE_DECL_LENGTH_DESC && NATIVE_DECL_LENGTH_DESC.get ? UNCURRY(NATIVE_DECL_LENGTH_DESC.get) : null;
    var NATIVE_EL_MATCHES = g.Element && typeof g.Element.prototype.matches === 'function' ? UNCURRY(g.Element.prototype.matches) : null;
    var PAGE_ONLY_DESCS = { __proto__: null, size: 1, 'page-orientation': 1 };
    var PAGE_SIZE_KEYWORDS = {
      __proto__: null,
      a5: 1, a4: 1, a3: 1, b5: 1, b4: 1, 'jis-b5': 1, 'jis-b4': 1, letter: 1, legal: 1, ledger: 1
    };
    var MARGIN_AT = {
      __proto__: null,
      'top-left-corner': 1, 'top-left': 1, 'top-center': 1, 'top-right': 1, 'top-right-corner': 1,
      'bottom-left-corner': 1, 'bottom-left': 1, 'bottom-center': 1, 'bottom-right': 1, 'bottom-right-corner': 1,
      'left-top': 1, 'left-middle': 1, 'left-bottom': 1,
      'right-top': 1, 'right-middle': 1, 'right-bottom': 1
    };
    var NESTED_AT = { __proto__: null, media: 1, supports: 1, container: 1, scope: 1, 'starting-style': 1 };
    var BLOCK_AT = {
      __proto__: null,
      media: 1, supports: 1, container: 1, scope: 1, 'starting-style': 1, layer: 1,
      'font-face': 1, keyframes: 1, '-webkit-keyframes': 1, page: 1, property: 1,
      'counter-style': 1, 'position-try': 1, 'view-transition': 1,
      'font-palette-values': 1, 'font-feature-values': 1
    };
    var DOC_CREATE_ELEMENT = g.Document && typeof g.Document.prototype.createElement === 'function' ? UNCURRY(g.Document.prototype.createElement) : null;
    var EL_STYLE_DESC = g.HTMLElement ? REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.HTMLElement.prototype, 'style') : null;
    var EL_STYLE_GET = EL_STYLE_DESC && EL_STYLE_DESC.get ? UNCURRY(EL_STYLE_DESC.get) : null;
    var FONT_FACE_DESCS = {
      __proto__: null,
      'font-family': 1, src: 1, 'font-style': 1, 'font-weight': 1,
      'font-stretch': 1, 'font-width': 1, 'font-display': 1, 'unicode-range': 1,
      'font-variant': 1, 'font-feature-settings': 1, 'font-variation-settings': 1,
      'ascent-override': 1, 'descent-override': 1, 'line-gap-override': 1, 'size-adjust': 1
    };
    var FONT_DISPLAY_KW = { __proto__: null, auto: 1, block: 1, swap: 1, fallback: 1, optional: 1 };
    var FONT_STRETCH_KW = {
      __proto__: null,
      auto: 1, normal: 1, 'ultra-condensed': 1, 'extra-condensed': 1, condensed: 1,
      'semi-condensed': 1, 'semi-expanded': 1, expanded: 1, 'extra-expanded': 1, 'ultra-expanded': 1
    };
    var FONT_STYLE_KW = { __proto__: null, auto: 1, normal: 1, italic: 1, oblique: 1 };
    var OBJECT_PASSTHROUGH = {
      __proto__: null,
      constructor: 1, toString: 1, valueOf: 1, hasOwnProperty: 1,
      isPrototypeOf: 1, propertyIsEnumerable: 1, toLocaleString: 1
    };
    var FONT_FORMAT_KW = { __proto__: null, woff: 1, woff2: 1, truetype: 1, opentype: 1, collection: 1 };
    var FONT_FORMAT_STR = {
      __proto__: null,
      woff: 1, woff2: 1, truetype: 1, opentype: 1, collection: 1,
      'woff-variations': 1, 'woff2-variations': 1, 'truetype-variations': 1, 'opentype-variations': 1
    };
    var FONT_TECH_KW = {
      __proto__: null,
      'features-opentype': 1, 'features-aat': 1,
      'color-colrv0': 1, 'color-colrv1': 1, 'color-sbix': 1, 'color-cbdt': 1,
      variations: 1, palettes: 1
    };

    // One CSS identifier, at lastIndex.
    var RE_IDENT = /(?:--|-?(?:[A-Za-z_\u0080-\uffff]|\\[0-9a-fA-F]{1,6}\s?|\\[^\n\r\f0-9a-fA-F]))(?:[A-Za-z0-9_\u0080-\uffff-]|\\[0-9a-fA-F]{1,6}\s?|\\[^\n\r\f0-9a-fA-F])*/y;
    // The text of a string or of a url(), its escapes as they are written, as a string in double quotes.
    function quoteCssString(s) {
      var out = '"', i, c;
      if (!RE_TEST(/["\\]/, s)) return '"' + s + '"';
      for (i = 0; i < s.length; i++) {
        c = s[i];
        if (c === '"') out += '\\';
        out += c;
        if (c === '\\' && i + 1 < s.length) out += s[++i];
      }
      return out + '"';
    }
    function parseQuotedOnly(s) {
      var q, end;
      if (s.length < 2 || (s[0] !== '"' && s[0] !== "'")) return null;
      q = s[0];
      end = skipString(s, 0);
      if (end !== s.length) return null;
      return STR_SLICE(s, 1, -1);
    }
    // The words of a family name in local() joined by single spaces; null when they are not identifiers, or are one
    // CSS-wide keyword or default alone.
    function localFamily(s) {
      var words = [], i = 0, m;
      while (i < s.length) {
        RE_IDENT.lastIndex = i;
        m = RE_EXEC(RE_IDENT, s);
        if (!m) return null;
        ARR_PUSH(words, m[0]);
        i = RE_IDENT.lastIndex;
        if (i < s.length && !RE_TEST(/\s/, s[i])) return null;
        while (i < s.length && RE_TEST(/\s/, s[i])) i++;
      }
      if (words.length === 0) return null;
      if (words.length === 1 && RE_TEST(/^(?:inherit|initial|unset|revert|revert-layer|default)$/i, words[0])) return null;
      return ARR_JOIN(words, ' ');
    }
    function normalizeFontSrc(value) {
      var out = [], pos = 0, len = value.length, comma, part, p, m, isUrl, close, inner, u, fmt, tech, fStr, fLow, tParts, ti, tPos, tComma, tItem, tLow, seg;
      while (pos <= len) {
        comma = scanTo(value, pos, ',');
        part = trim(comma < 0 ? STR_SLICE(value, pos) : STR_SLICE(value, pos, comma));
        pos = comma < 0 ? len + 1 : comma + 1;
        if (part === '') continue;
        p = 0;
        fmt = '';
        tech = '';
        m = RE_EXEC(/^(url|local)\(/i, part);
        if (!m) continue;
        close = balance(part, m[0].length - 1);
        if (close >= part.length || part[close] !== ')') continue;
        inner = trim(STR_SLICE(part, m[0].length, close));
        isUrl = STR_LOWER(m[1]) === 'url';
        if (isUrl) {
          u = parseQuotedOnly(inner);
          if (u === null) {
            if (!RE_TEST(/^(?:[^\s"'()\\]|\\[^\n\r\f])*$/, inner)) continue;
            u = inner;
          }
          seg = 'url(' + quoteCssString(u) + ')';
        } else {
          u = parseQuotedOnly(inner);
          if (u === null) u = localFamily(inner);
          if (u === null) continue;
          seg = 'local(' + quoteCssString(u) + ')';
        }
        p = close + 1;
        while (p < part.length && RE_TEST(/\s/, part[p])) p++;
        if (p < part.length && isUrl) {
          m = RE_EXEC(/^format\(/i, STR_SLICE(part, p));
          if (m) {
            close = balance(part, p + m[0].length - 1);
            if (close >= part.length || part[close] !== ')') continue;
            inner = trim(STR_SLICE(part, p + m[0].length, close));
            fStr = parseQuotedOnly(inner);
            if (fStr !== null) {
              fLow = STR_LOWER(fStr);
              if (!FONT_FORMAT_STR[fLow]) continue;
              fmt = ' format(' + quoteCssString(fStr) + ')';
            } else if (RE_TEST(/^[a-z0-9-]+$/i, inner)) {
              fLow = STR_LOWER(inner);
              if (!FONT_FORMAT_KW[fLow]) continue;
              fmt = ' format(' + quoteCssString(fLow) + ')';
            } else {
              continue;
            }
            p = close + 1;
            while (p < part.length && RE_TEST(/\s/, part[p])) p++;
          }
        }
        if (p < part.length && isUrl) {
          m = RE_EXEC(/^tech\(/i, STR_SLICE(part, p));
          if (m) {
            close = balance(part, p + m[0].length - 1);
            if (close >= part.length || part[close] !== ')') continue;
            inner = trim(STR_SLICE(part, p + m[0].length, close));
            if (inner === '') continue;
            tParts = [];
            tPos = 0;
            ti = 1;
            while (tPos <= inner.length) {
              tComma = scanTo(inner, tPos, ',');
              tItem = trim(tComma < 0 ? STR_SLICE(inner, tPos) : STR_SLICE(inner, tPos, tComma));
              tPos = tComma < 0 ? inner.length + 1 : tComma + 1;
              tLow = STR_LOWER(tItem);
              if (!RE_TEST(/^[a-z0-9-]+$/i, tItem) || !FONT_TECH_KW[tLow]) { ti = 0; break; }
              ARR_PUSH(tParts, tLow);
            }
            if (!ti || tParts.length === 0) continue;
            tech = ' tech(' + ARR_JOIN(tParts, ', ') + ')';
            p = close + 1;
            while (p < part.length && RE_TEST(/\s/, part[p])) p++;
          }
        }
        if (p < part.length) continue;
        ARR_PUSH(out, seg + fmt + tech);
      }
      return ARR_JOIN(out, ', ');
    }
    function fontFaceDecls(body) {
      var list = rawDecls(body), out = [], i, d, s, srcIdx = -1;
      for (i = 0; i < list.length; i++) {
        d = list[i];
        if (d[0] === 'src') {
          s = normalizeFontSrc(d[1]);
          if (s === '') continue;
          if (srcIdx >= 0) out[srcIdx] = ['src', s, d[2]];
          else { srcIdx = out.length; ARR_PUSH(out, ['src', s, d[2]]); }
        } else {
          ARR_PUSH(out, d);
        }
      }
      return out;
    }

    // --- Scanning of rule text
    function skipString(s, i) {
      var q = s[i];
      i++;
      while (i < s.length && s[i] !== q) { if (s[i] === '\\') i++; i++; }
      return i + 1;
    }
    function skipComment(s, i) { var e = STRING_INDEX_OF(s, '*/', i + 2); return e < 0 ? s.length : e + 2; }
    // The first index at or after i of one of the stop characters outside strings, comments, escapes and brackets; -1 when there is none.
    function scanTo(s, i, stops) {
      var depth = 0, c;
      while (i < s.length) {
        c = s[i];
        if (c === '\\') { i += 2; continue; }
        if (c === '"' || c === "'") { i = skipString(s, i); continue; }
        if (c === '/' && s[i + 1] === '*') { i = skipComment(s, i); continue; }
        if (c === '(' || c === '[') depth++;
        else if (c === ')' || c === ']') { if (depth) depth--; }
        else if (!depth && STRING_INDEX_OF(stops, c) >= 0) return i;
        i++;
      }
      return -1;
    }
    // The index of the brace that closes the one at i (the end of the text when it is not closed).
    function matchBlock(s, i) {
      var depth = 0, c;
      while (i < s.length) {
        c = s[i];
        if (c === '\\') { i += 2; continue; }
        if (c === '"' || c === "'") { i = skipString(s, i); continue; }
        if (c === '/' && s[i + 1] === '*') { i = skipComment(s, i); continue; }
        if (c === '{') depth++;
        else if (c === '}') { depth--; if (!depth) return i; }
        i++;
      }
      return s.length;
    }
    function trim(s) { return STR_TRIM(s); }
    function collapse(s) { return trim(s.replace(/\s+/g, ' ')); }
    // A media or container prelude with the parentheses its end leaves open closed, so that it can stand before a block; null when it cannot.
    function closedMedia(t) {
      var c = t, n;
      for (n = 0; n < 40; n++) {
        if (scanTo(c + ';', 0, '{};') === c.length) return c;
        c += ')';
      }
      return null;
    }
    // Advances i past whitespace and CSS comments.
    function skipSpaceAndComments(s, i) {
      while (i < s.length) {
        if (RE_TEST(/\s/, s[i])) { i++; continue; }
        if (s[i] === '/' && s[i + 1] === '*') { i = skipComment(s, i); continue; }
        break;
      }
      return i;
    }
    // Scans a declaration value (respecting strings, comments, escapes, (), [] and {}) to the next top-level ';' or end of s.
    function scanDeclEnd(s, i) {
      var stack = [], c, top;
      while (i < s.length) {
        c = s[i];
        if (c === '\\') { i += 2; continue; }
        if (c === '"' || c === "'") { i = skipString(s, i); continue; }
        if (c === '/' && s[i + 1] === '*') { i = skipComment(s, i); continue; }
        if (c === '(') ARR_PUSH(stack, ')');
        else if (c === '[') ARR_PUSH(stack, ']');
        else if (c === '{') ARR_PUSH(stack, '}');
        else if (c === ')' || c === ']' || c === '}') {
          top = stack.length > 0 ? stack[stack.length - 1] : '';
          if (top === c) stack.length--;
        } else if (stack.length === 0 && c === ';') {
          return i;
        }
        i++;
      }
      return s.length;
    }
    // Tells whether s[i..j] begins a custom property declaration (--name:).
    function isCustomDeclStart(s, i, j) {
      var head = trim(withoutComments(STR_SLICE(s, i, j)));
      return RE_TEST(/^--(?:[-A-Za-z0-9_]|[^\x00-\x7f]|\\[\s\S])*[ \t\n\r\f]*:/, head);
    }
    // Tells whether s[i..j] is a standard property name and ':' whose value is one whole '{...}' block up to ';' or end; returns that end or -1.
    function wholeCurlyDeclEnd(s, i, j) {
      var head = trim(withoutComments(STR_SLICE(s, i, j))), end, after, impStart, impEnd;
      if (!RE_TEST(/^-?(?:[A-Za-z_]|[^\x00-\x7f]|\\[\s\S])(?:[-A-Za-z0-9_]|[^\x00-\x7f]|\\[\s\S])*[ \t\n\r\f]*:$/, head)) return -1;
      end = matchBlock(s, j);
      after = end < s.length ? end + 1 : s.length;
      after = skipSpaceAndComments(s, after);
      if (after < s.length && s[after] === '!') {
        impStart = skipSpaceAndComments(s, after + 1);
        impEnd = impStart + 9;
        if (impEnd <= s.length && STR_LOWER(STR_SLICE(s, impStart, impEnd)) === 'important' &&
            (impEnd >= s.length || !RE_TEST(/^(?:[-A-Za-z0-9_\\]|[^\x00-\x7f])/, s[impEnd])))
          after = skipSpaceAndComments(s, impEnd);
      }
      if (after >= s.length) return s.length;
      if (s[after] === ';') return after;
      return -1;
    }
    // The items of a block: declaration runs and nested rules, in order.
    function parseItems(body, allowDecls) {
      var items = [], i = 0, n = body.length, j, end, run = null;
      function flush() { if (run !== null) { ARR_PUSH(items, { decls: run }); run = null; } }
      while (i < n) {
        while (i < n) {
          if (body[i] === ';' || RE_TEST(/\s/, body[i])) { i++; continue; }
          if (body[i] === '/' && body[i + 1] === '*') { i = skipComment(body, i); continue; }
          break;
        }
        if (i >= n) break;
        if (body[i] === '}') { i++; continue; }
        j = scanTo(body, i, '{;}');
        if (j < 0) {
          if (body[i] === '@') {
            flush();
            ARR_PUSH(items, { rule: STR_SLICE(body, i) });
          } else {
            run = (run === null ? '' : run + ';') + STR_SLICE(body, i);
          }
          break;
        }
        if (body[j] === '{') {
          if (allowDecls && body[i] !== '@' && isCustomDeclStart(body, i, j)) {
            end = scanDeclEnd(body, i);
            run = (run === null ? '' : run + ';') + STR_SLICE(body, i, end);
            i = end < n ? end + 1 : n;
          } else if (allowDecls && body[i] !== '@' && (end = wholeCurlyDeclEnd(body, i, j)) >= 0) {
            run = (run === null ? '' : run + ';') + STR_SLICE(body, i, end);
            i = end < n ? end + 1 : n;
          } else {
            flush();
            end = matchBlock(body, j);
            ARR_PUSH(items, { rule: STR_SLICE(body, i, end + 1) });
            i = end + 1;
          }
        } else if (body[j] === ';' && body[i] === '@') {
          flush();
          ARR_PUSH(items, { rule: STR_SLICE(body, i, j + 1) });
          i = j + 1;
        } else if (body[j] === '}') {
          i = j + 1;
        } else {
          run = (run === null ? '' : run + ';') + STR_SLICE(body, i, j);
          i = j + 1;
        }
      }
      flush();
      return items;
    }
    // The pieces of a rule's source: its at-keyword (lower case, without the @), prelude and body.
    function parseRule(src) {
      var at = null, i = 0, j, end, m, body = null;
      src = trim(src);
      if (src[0] === '@') {
        m = /^@([-\w\\]+)/.exec(src);
        at = m ? m[1].toLowerCase() : '';
        i = m ? m[0].length : 1;
      }
      j = scanTo(src, i, '{;');
      // An @media, @container, @import, @namespace, or @property prelude is kept without collapsing whitespace so escapes and
      // spaces stay intact.
      var keep = at === 'media' || at === 'container' || at === 'import' || at === 'namespace' || at === 'property' ? trim : collapse;
      if (j < 0) return { at: at, prelude: keep(src.slice(i)), body: null };
      if (src[j] === '{') {
        end = matchBlock(src, j);
        body = src.slice(j + 1, end);
      }
      return { at: at, prelude: keep(src.slice(i, j)), body: body };
    }
    // Declarations as written: [name, value, important] (for the kinds whose descriptors the engine's element style does not know).
    function rawDecls(text) {
      var out = [], i = 0, j, c, d, name, value, imp, m, isCustom, curly;
      while (i < text.length) {
        j = scanDeclEnd(text, i);
        c = STR_SLICE(text, i, j);
        i = j + 1;
        d = scanTo(c, 0, ':');
        if (d < 0) continue;
        name = trim(STR_SLICE(c, 0, d));
        value = trim(STR_SLICE(c, d + 1));
        imp = false;
        m = RE_EXEC(/\s*!\s*important$/i, value);
        if (m) { imp = true; value = trim(STR_SLICE(value, 0, m.index)); }
        if (!name || value === '') continue;
        isCustom = RE_TEST(/^--/, name);
        if (!isCustom && STR_LOWER(name) !== 'initial-value') {
          curly = scanTo(value, 0, '{');
          if (curly >= 0 && (curly !== 0 || matchBlock(value, 0) < value.length - 1)) continue;
        }
        ARR_PUSH(out, [isCustom ? name : STR_LOWER(name), value, imp]);
      }
      return out;
    }
    fontDescriptors = rawDecls;
    function rawText(list) {
      var out = '', i, d;
      for (i = 0; i < list.length; i++) {
        d = list[i];
        if (i > 0) out += ' ';
        out += d[0] + ': ' + d[1] + (d[2] ? ' !important' : '') + ';';
      }
      return out;
    }
    // The text without its comments.
    function withoutComments(s) {
      var out = '', i = 0, start;
      if (STRING_INDEX_OF(s, '/*') < 0) return s;
      while (i < s.length) {
        start = i;
        if (s[i] === '/' && s[i + 1] === '*') { i = skipComment(s, i); continue; }
        if (s[i] === '\\') i += 2;
        else if (s[i] === '"' || s[i] === "'") i = skipString(s, i);
        else i++;
        out += STR_SLICE(s, start, i);
      }
      return out;
    }
    fontStripComments = withoutComments;
    // Returns the index immediately after a CSS <ident-token> starting at s[i], or -1.
    function scanIdentEnd(s, i) {
      var n = s.length, j = i, c;
      if (j >= n) return -1;
      c = s[j];
      if (c === '-') {
        j++;
        if (j >= n) return -1;
        c = s[j];
        if (c !== '-' && !RE_TEST(/^(?:[A-Za-z_]|[^\x00-\x7f])/, c) &&
            !(c === '\\' && j + 1 < n && s[j + 1] !== '\n' && s[j + 1] !== '\r' && s[j + 1] !== '\f'))
          return -1;
      } else if (!RE_TEST(/^(?:[A-Za-z_]|[^\x00-\x7f])/, c) &&
          !(c === '\\' && j + 1 < n && s[j + 1] !== '\n' && s[j + 1] !== '\r' && s[j + 1] !== '\f')) {
        return -1;
      }
      while (j < n) {
        c = s[j];
        if (c === '\\') {
          if (j + 1 >= n || s[j + 1] === '\n' || s[j + 1] === '\r' || s[j + 1] === '\f') break;
          j += 2;
          continue;
        }
        if (RE_TEST(/^(?:[-A-Za-z0-9_]|[^\x00-\x7f])/, c)) { j++; continue; }
        break;
      }
      return j;
    }
    // A selector list in the canonical spacing, for a rule of sheet.
    function selector(s, sheet) {
      var out = '', i = 0, c, prev, last, atStart, strippedNs = false, afterNs, identEnd;
      s = collapse(withoutComments(s));
      while (i < s.length) {
        c = s[i];
        if (c === '"' || c === "'") { var e = skipString(s, i); out += s.slice(i, e); i = e; continue; }
        if (c === '(' || c === '[') {
          var close = c === '(' ? ')' : ']', depth = 1, k = i + 1;
          while (k < s.length && depth) {
            if (s[k] === '"' || s[k] === "'") { k = skipString(s, k); continue; }
            if (s[k] === c) depth++;
            else if (s[k] === close) depth--;
            k++;
          }
          var inner = s.slice(i + 1, k - 1);
          out += c + (c === '(' ? selectorInner(inner, out, sheet) : attributeName(trim(inner))) + close;
          i = k;
          continue;
        }
        if (c === ',') { out = out.replace(/\s+$/, '') + ', '; strippedNs = false; i++; while (s[i] === ' ') i++; continue; }
        if (c === '\\') { out += s.slice(i, i + 2); i += 2; continue; }
        if (c === '>' || c === '+' || c === '~') {
          prev = out.replace(/\s+$/, '');
          out = prev + (prev === '' || /\($/.test(prev) ? '' : ' ') + c + ' ';
          strippedNs = false;
          i++;
          while (s[i] === ' ') i++;
          continue;
        }
        if (c === '*') {
          last = out.length > 0 ? out[out.length - 1] : '';
          atStart = last === '' || last === ' ' || last === ',' || last === '(' || last === '>' || last === '+' || last === '~' || RE_TEST(/\s/, last);
          // *| says nothing more than no prefix, unless the sheet declares a default namespace.
          if (atStart && !strippedNs && s[i + 1] === '|' && sheetNamespaces(sheet)[''] === undefined) {
            afterNs = i + 2;
            if ((afterNs < s.length && s[afterNs] === '*' && s[afterNs + 1] !== '|') ||
                ((identEnd = scanIdentEnd(s, afterNs)) > afterNs && s[identEnd] !== '|')) {
              strippedNs = true;
              i += 2;
              continue;
            }
          }
          if (atStart && i + 1 < s.length && (s[i + 1] === ':' || s[i + 1] === '.' || s[i + 1] === '#' || s[i + 1] === '[')) {
            i++;
            continue;
          }
        }
        if (c === ' ') strippedNs = false;
        out += c;
        i++;
      }
      return trim(out);
    }
    // What stands between [ and ], with | before a name of no namespace left out, as it says nothing there.
    function attributeName(inner) {
      return inner[0] === '|' && inner[1] !== '=' ? STR_SLICE(inner, 1) : inner;
    }
    // Whether a selector part contains an unquoted nesting selector '&' outside attribute brackets.
    function hasNestingAmp(s) {
      var i = 0, c, bracket = 0;
      while (i < s.length) {
        c = s[i];
        if (c === '\\') { i += 2; continue; }
        if (c === '"' || c === "'") { i = skipString(s, i); continue; }
        if (c === '[') { bracket++; i++; continue; }
        if (c === ']') { if (bracket > 0) bracket--; i++; continue; }
        if (bracket === 0 && c === '&') return true;
        i++;
      }
      return false;
    }
    // Replaces unquoted '&' outside attribute brackets with ':is(*)' so the engine's selector parser can validate a nested selector.
    function replaceNestingAmp(s) {
      var out = '', i = 0, c, e, bracket = 0;
      while (i < s.length) {
        c = s[i];
        if (c === '\\') { out += STR_SLICE(s, i, i + 2); i += 2; continue; }
        if (c === '"' || c === "'") { e = skipString(s, i); out += STR_SLICE(s, i, e); i = e; continue; }
        if (c === '[') bracket++;
        else if (c === ']' && bracket > 0) bracket--;
        out += bracket === 0 && c === '&' ? ':is(*)' : c;
        i++;
      }
      return out;
    }
    // A copy of a selector for Element.matches to judge, which knows no @namespace: each declared prefix becomes *|, which is
    // read the same way, and an undeclared one is left for the engine to refuse.  Strings and comments stay as they are.
    function probeNamespaces(s, declared) {
      var out = '', i = 0, end, m, c;
      while (i < s.length) {
        c = s[i];
        m = null;
        end = i + 1;
        if (c === '"' || c === "'") end = skipString(s, i);
        else if (c === '/' && s[i + 1] === '*') end = skipComment(s, i);
        else {
          RE_IDENT.lastIndex = i;
          m = RE_EXEC(RE_IDENT, s);
          if (m) end = i + m[0].length;
        }
        // |= is an attribute operator and || a combinator, neither of which follows a prefix.
        if (m && s[end] === '|' && s[end + 1] !== '=' && s[end + 1] !== '|' && declared[unescapeCss(m[0])] !== undefined) out += '*';
        else out += STR_SLICE(s, i, end);
        i = end;
      }
      return out;
    }
    // Validates a selector string of a rule of sheet using the engine's own selector parser.
    function validSelector(sel, inStyle, sheet) {
      var test = trim(sel);
      if (test === '') return false;
      if (!inStyle && isCustomDeclStart(test, 0, test.length)) return false;
      if (inStyle) test = replaceNestingAmp(relative(selector(test, sheet), { _kind: 'style', _parent: null }));
      if (STRING_INDEX_OF(test, '|') >= 0) test = probeNamespaces(test, sheetNamespaces(sheet));
      if (!scratchProbe) scratchProbe = DOC_CREATE_ELEMENT ? DOC_CREATE_ELEMENT(document, 'div') : document.createElement('div');
      try {
        if (NATIVE_EL_MATCHES) NATIVE_EL_MATCHES(scratchProbe, test);
        else scratchProbe.matches(test);
        return true;
      } catch (e) {
        return false;
      }
    }
    // A nested rule's relative selectors are shown with their implicit nesting selector.
    function relative(text, parent) {
      var out = [], pos = 0, comma, part, leading;
      while (parent && parent._kind !== 'style' && parent._kind !== 'scope') parent = parent._parent;
      if (!parent || parent._kind === 'scope') return text;
      while (pos <= text.length) {
        comma = scanTo(text, pos, ',');
        part = trim(comma < 0 ? STR_SLICE(text, pos) : STR_SLICE(text, pos, comma));
        pos = comma < 0 ? text.length + 1 : comma + 1;
        leading = part !== '' && (part[0] === '>' || part[0] === '+' || part[0] === '~');
        ARR_PUSH(out, part === '' || (!leading && hasNestingAmp(part)) ? part : '& ' + part);
      }
      return ARR_JOIN(out, ', ');
    }
    // Inside parentheses: a selector list for the functional pseudo-classes, the text as written for an argument like 2n+1 or a name.
    function selectorInner(inner, before, sheet) {
      var m = /:([-\w]+)$/.exec(before);
      var fn = m ? m[1].toLowerCase() : '';
      if (fn === 'is' || fn === 'where' || fn === 'not' || fn === 'has' || fn === 'matches' || fn === 'host' || fn === 'host-context' || fn === 'global' || fn === 'local') return selector(inner, sheet);
      if (fn === 'nth-child' || fn === 'nth-last-child') {
        var o = /^(.*?)\s+of\s+(.*)$/i.exec(inner);
        if (o) return trim(o[1]) + ' of ' + selector(o[2], sheet);
      }
      return trim(inner);
    }

    // --- @import preludes
    // The first index at or after i that is not white space or a comment.
    function spaces(s, i) {
      for (;;) {
        while (i < s.length && STRING_INDEX_OF(' \t\n\r\f', s[i]) >= 0) i++;
        if (s[i] !== '/' || s[i + 1] !== '*') return i;
        i = skipComment(s, i);
      }
    }
    // The text a string or url() written with escapes stands for.
    function unescapeCss(s) {
      var HEX = '0123456789abcdefABCDEF', out = '', i = 0, c, n, code, digit;
      while (i < s.length) {
        c = s[i++];
        if (c !== '\\') { out += c; continue; }
        if (i >= s.length) break;
        c = s[i];
        if (c === '\n' || c === '\f') { i++; continue; }
        if (c === '\r') { i += s[i + 1] === '\n' ? 2 : 1; continue; }
        if (STRING_INDEX_OF(HEX, c) < 0) { out += c; i++; continue; }
        code = 0;
        for (n = 0; n < 6 && i < s.length; n++, i++) {
          digit = STRING_INDEX_OF(HEX, s[i]);
          if (digit < 0) break;
          code = code * 16 + (digit < 16 ? digit : digit - 6);
        }
        // One white space character ends a hex escape.
        if (s[i] === '\r' && s[i + 1] === '\n') i += 2;
        else if (i < s.length && STRING_INDEX_OF(' \t\n\r\f', s[i]) >= 0) i++;
        if (code === 0 || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) code = 0xfffd;
        if (code > 0xffff) {
          code -= 0x10000;
          out += STR_FROM_CHAR_CODE(0xd800 + (code >> 10), 0xdc00 + (code & 1023));
        } else out += STR_FROM_CHAR_CODE(code);
      }
      return out;
    }
    var LAYER_NAME = /^(?:--|-?(?:[A-Za-z_]|[^\x00-\x7f]|\\[\s\S]))(?:[-A-Za-z0-9_]|[^\x00-\x7f]|\\[\s\S])*(?:\.(?:--|-?(?:[A-Za-z_]|[^\x00-\x7f]|\\[\s\S]))(?:[-A-Za-z0-9_]|[^\x00-\x7f]|\\[\s\S])*)*$/;
    // An @import's prelude in its parts: the URL as written (its escapes kept), the layer (null: none; '': anonymous), the text
    // of supports() (null: none) and the media query list after them.  A layer() that holds no name is left in the media list.
    function importParts(prelude) {
      var s = prelude, i, end, url = '', layer = null, supports = null, name, inner, quoted;
      i = spaces(s, 0);
      if (s[i] === '"' || s[i] === "'") {
        end = skipString(s, i);
        url = STR_SLICE(s, i + 1, end - 1);
        i = end;
      } else if (STR_LOWER(STR_SLICE(s, i, i + 4)) === 'url(') {
        end = balance(s, i + 3);
        inner = trim(STR_SLICE(s, i + 4, end));
        quoted = parseQuotedOnly(inner);
        url = quoted !== null ? quoted : inner;
        i = end + 1;
      }
      i = spaces(s, i);
      if (STR_LOWER(STR_SLICE(s, i, i + 6)) === 'layer(') {
        end = balance(s, i + 5);
        name = trim(STR_SLICE(s, i + 6, end));
        if (RE_TEST(LAYER_NAME, name)) { layer = name; i = end + 1; }
      } else if (STR_LOWER(STR_SLICE(s, i, i + 5)) === 'layer' && (i + 5 === s.length || STRING_INDEX_OF(' \t\n\r\f/', s[i + 5]) >= 0)) {
        layer = '';
        i += 5;
      }
      i = spaces(s, i);
      if (STR_LOWER(STR_SLICE(s, i, i + 9)) === 'supports(') {
        end = balance(s, i + 8);
        supports = trim(STR_SLICE(s, i + 9, end));
        i = end + 1;
      }
      return { __proto__: null, url: url, layer: layer, supports: supports, media: trim(STR_SLICE(s, spaces(s, i))) };
    }

    // --- @namespace
    // An @namespace's prelude in its parts, their escapes read: the prefix ('' for the default namespace) and the URI; null for
    // a prelude that declares nothing.
    function namespaceParts(prelude) {
      var s = prelude, i, end, m, prefix = '', url, inner;
      i = spaces(s, 0);
      RE_IDENT.lastIndex = i;
      m = RE_EXEC(RE_IDENT, s);
      // A name before the URI is the prefix; the name url before a parenthesis is the URI's.
      if (m && s[i + m[0].length] !== '(') {
        prefix = unescapeCss(m[0]);
        i = spaces(s, i + m[0].length);
      }
      if (s[i] === '"' || s[i] === "'") {
        end = skipString(s, i);
        url = STR_SLICE(s, i + 1, end - 1);
        i = end;
      } else if (STR_LOWER(STR_SLICE(s, i, i + 4)) === 'url(') {
        end = balance(s, i + 3);
        inner = trim(STR_SLICE(s, i + 4, end));
        url = inner[0] === '"' || inner[0] === "'" ? parseQuotedOnly(inner) : inner;
        if (url === null) return null;
        i = end + 1;
      } else return null;
      if (spaces(s, i) < s.length) return null;
      return { __proto__: null, prefix: prefix, uri: unescapeCss(url) };
    }
    // The namespaces the @namespace rules a sheet begins with declare, by prefix ('' for the default).
    function sheetNamespaces(sheet) {
      var found = { __proto__: null }, n, i, info, p, parts;
      if (!sheet) return found;
      n = lengthOf(sheet);
      for (i = 0; i < n; i++) {
        info = native.ruleInfo(sheet, i);
        if (info === undefined) break;
        p = parseInfo(info);
        // @import rules and @layer statements may stand among them; any other rule ends them.
        if (p.type === 3 || (p.type === 100 && p.src[p.src.length - 1] === ';')) continue;
        if (p.type !== 10) break;
        parts = namespaceParts(parseRule(p.src).prelude);
        if (parts !== null) found[parts.prefix] = parts.uri;
      }
      return found;
    }
    // The rule text of parts with the media list media.
    function importText(parts, media) {
      var text = '@import url(' + quoteCssString(parts.url) + ')';
      if (parts.layer !== null) text += parts.layer === '' ? ' layer' : ' layer(' + parts.layer + ')';
      if (parts.supports !== null) text += ' supports(' + parts.supports + ')';
      if (media !== '') text += ' ' + media;
      return text + ';';
    }

    // --- Rule objects
    // rule when it is a rule object of kind, for the members that only those have.
    function ruleOfKind(rule, kind) {
      if (!rule || typeof rule !== 'object' || rule._kind !== kind) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return rule;
    }
    // A page selector as CSSOM writes it (empty, or a page name followed by the pseudo-classes :first, :left, :right and :blank);
    // null when the text is none.
    function pageSelector(text) {
      var t = trim(text), i = 0, end, name = '', out = '', word;
      if (t === '') return '';
      if (t[0] !== ':') {
        end = scanIdentEnd(t, 0);
        if (end < 0) return null;
        name = STR_SLICE(t, 0, end);
        if (STR_LOWER(unescapeCss(name)) === 'auto') return null;
        i = end;
      }
      while (i < t.length) {
        if (t[i] !== ':') return null;
        end = scanIdentEnd(t, i + 1);
        if (end < 0) return null;
        word = STR_LOWER(STR_SLICE(t, i + 1, end));
        if (word !== 'first' && word !== 'left' && word !== 'right' && word !== 'blank') return null;
        out += ':' + word;
        i = end;
      }
      return name + out;
    }
    var TYPES = { style: 1, import: 3, media: 4, 'font-face': 5, page: 6, keyframes: 7, '-webkit-keyframes': 7, keyframe: 8, namespace: 10, 'counter-style': 11, supports: 12, 'font-feature-values': 14 };
    function throwIllegal(k) { if (k !== RK) throw new TypeError('Illegal constructor'); }
    class CSSRule {
      constructor(k = undefined) { throwIllegal(k); }
      get type() { return TYPES[this._kind] || (MARGIN_AT[this._kind] ? 9 : 0); }
      get cssText() { return this._text(); }
      set cssText(v) { }
      // A rule taken out of its list has neither, and the rules inside it have no sheet any more (_gone: taken out).
      get parentRule() { return this._gone ? null : this._parent || null; }
      get parentStyleSheet() {
        for (var p = this; p; p = p._parent) if (p._gone) return null;
        return this._sheet || null;
      }
    }
    ['STYLE_RULE:1', 'CHARSET_RULE:2', 'IMPORT_RULE:3', 'MEDIA_RULE:4', 'FONT_FACE_RULE:5', 'PAGE_RULE:6', 'MARGIN_RULE:9', 'NAMESPACE_RULE:10',
      'KEYFRAMES_RULE:7', 'KEYFRAME_RULE:8', 'COUNTER_STYLE_RULE:11', 'FONT_FEATURE_VALUES_RULE:14', 'SUPPORTS_RULE:12'].forEach(function (p) {
      var kv = p.split(':');
      OBJECT_DEFINE_PROPERTY(CSSRule, kv[0], { value: +kv[1], enumerable: true });
      OBJECT_DEFINE_PROPERTY(CSSRule.prototype, kv[0], { value: +kv[1], enumerable: true });
    });
    tag(CSSRule, 'CSSRule');

    // What each list made below lists, for the members of CSSRuleList.prototype.
    var listData = new SAFE_WEAK_MAP();
    var LIST_PROTO = g.CSSRuleList ? g.CSSRuleList.prototype : null;
    if (LIST_PROTO) {
      var nativeListLength = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(LIST_PROTO, 'length');
      OBJECT_DEFINE_PROPERTY(LIST_PROTO, 'item', { __proto__: null, value: ({ item(index) {
        var data = WEAK_MAP_GET(listData, this), i;
        if (!data) throw new SAFE_TYPE_ERROR('Illegal invocation');
        if (arguments.length < 1)
          throw new SAFE_TYPE_ERROR("Failed to execute 'item' on 'CSSRuleList': 1 argument required, but only 0 present.");
        i = index >>> 0;
        return i < data.size() ? data.at(i) : null;
      } }).item, writable: true, enumerable: true, configurable: true });
      OBJECT_DEFINE_PROPERTY(LIST_PROTO, 'length', { __proto__: null, get: function () {
        var data = WEAK_MAP_GET(listData, this);
        if (data) return data.size();
        if (!nativeListLength || !nativeListLength.get) throw new SAFE_TYPE_ERROR('Illegal invocation');
        return REFLECT_APPLY(nativeListLength.get, this, []);
      }, enumerable: true, configurable: true });
    }

    // The rules inside a rule or a sheet, as a live list: size() is the number of rules now, at(i) the rule at an index.
    function makeList(size, at) {
      var target = OBJECT_CREATE(LIST_PROTO || Object.prototype), list;
      function isIndex(k) { return typeof k === 'string' && /^(0|[1-9][0-9]*)$/.test(k); }
      list = new SAFE_PROXY(target, {
        __proto__: null,
        get: function (t, k, r) {
          if (k === 'length') return size();
          if (isIndex(k)) return +k < size() ? at(+k) : undefined;
          return REFLECT_GET(t, k, r);
        },
        has: function (t, k) { return isIndex(k) ? +k < size() : REFLECT_HAS(t, k); },
        getOwnPropertyDescriptor: function (t, k) {
          if (isIndex(k) && +k < size()) return { __proto__: null, value: at(+k), writable: false, enumerable: true, configurable: true };
          return REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(t, k);
        },
        ownKeys: function (t) {
          var keys = [], i, n = size();
          for (i = 0; i < n; i++) keys.push(String(i));
          return keys.concat(REFLECT_OWN_KEYS(t));
        },
        set: function (t, k, v, r) { return isIndex(k) ? false : REFLECT_SET(t, k, v, r); }
      });
      WEAK_MAP_SET(listData, list, { __proto__: null, size: size, at: at });
      return list;
    }
    // The list of an array of rule objects (a rule's own).
    function arrayList(rule) {
      return makeList(function () { return rule._children.length; }, function (i) { return rule._children[i]; });
    }

    // The declarations of a rule are kept in an element's style (the engine validates and writes them); a change is written back.
    // The element is made when the declarations are first read or changed (a long sheet's rules are mostly only listed).
    function scratchStyle(rule, text) {
      hidden(rule, '_declText', text);
    }
    function scratchOf(rule) {
      var el;
      if (!rule._scratch) {
        el = document.createElement('div');
        el.style.cssText = rule._declText || '';
        hidden(rule, '_scratch', el);
      }
      return rule._scratch;
    }
    function declProxy(rule) {
      var st = scratchOf(rule).style;
      return new SAFE_PROXY(st, {
        __proto__: null,
        get: function (t, k) {
          if (k === 'parentRule') return rule;
          var v = REFLECT_GET(t, k, t);
          if (typeof v === 'function' && k !== 'constructor') {
            return function () {
              var r = REFLECT_APPLY(v, t, arguments);
              if (k === 'setProperty' || k === 'removeProperty') rule._commit();
              return r;
            };
          }
          return v;
        },
        set: function (t, k, v) { var ok = REFLECT_SET(t, k, v, t); rule._commit(); return ok; }
      });
    }

    class CSSGroupingRule extends CSSRule {
      get cssRules() {
        if (!this._list) hidden(this, '_list', arrayList(this));
        return this._list;
      }
      insertRule(text, index = undefined) {
        var n = this._children.length, inStyle = false, inScope = false, p = this, r, j, end, rule;
        index = index === undefined ? 0 : index >>> 0;
        if (index > n) throw new SAFE_DOM_EXCEPTION('The index is outside the rule list.', 'IndexSizeError');
        text = trim(SAFE_STRING(text));
        if (text === '' || text[0] === '}') throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
        while (p) { if (p._kind === 'style') inStyle = true; else if (p._kind === 'scope') inScope = true; p = p._parent; }
        if (this._kind === 'page') {
          if (text[0] !== '@')
            throw new SAFE_DOM_EXCEPTION("Failed to execute 'insertRule' on 'CSSGroupingRule': the rule '" + text + "' is invalid and cannot be parsed.", 'SyntaxError');
          j = scanTo(text, 0, '{;}');
          if (j < 0 || text[j] !== '{')
            throw new SAFE_DOM_EXCEPTION("Failed to execute 'insertRule' on 'CSSGroupingRule': the rule '" + text + "' is invalid and cannot be parsed.", 'SyntaxError');
          end = matchBlock(text, j);
          if (end < text.length && trim(withoutComments(STR_SLICE(text, end + 1))) !== '')
            throw new SAFE_DOM_EXCEPTION("Failed to execute 'insertRule' on 'CSSGroupingRule': the rule '" + text + "' is invalid and cannot be parsed.", 'SyntaxError');
          r = parseRule(text);
          if (!MARGIN_AT[r.at] || trim(withoutComments(r.prelude)) !== '' || r.body === null)
            throw new SAFE_DOM_EXCEPTION("Failed to execute 'insertRule' on 'CSSGroupingRule': the rule '" + text + "' is invalid and cannot be parsed.", 'SyntaxError');
          rule = makeRule(text, this._sheet, this);
          ARR_SPLICE(this._children, index, 0, rule);
          this._commit();
          return index;
        }
        if (text[0] === '@') {
          j = scanTo(text, 0, '{;}');
          if (j >= 0 && text[j] === '}') throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
          if (j >= 0 && text[j] === '{') {
            end = matchBlock(text, j);
            if (end < text.length && trim(withoutComments(STR_SLICE(text, end + 1))) !== '')
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
          } else if (j >= 0 && text[j] === ';') {
            if (trim(STR_SLICE(text, j + 1)) !== '')
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
          }
          r = parseRule(text);
          if (r.at === 'import' || r.at === 'namespace')
            throw new SAFE_DOM_EXCEPTION('Cannot insert this rule here.', 'HierarchyRequestError');
          if (inStyle) {
            if (NESTED_AT[r.at]) {
              if (r.body === null) throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
            } else if (r.at === 'layer' && r.body === null) {
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
            } else if (BLOCK_AT[r.at]) {
              throw new SAFE_DOM_EXCEPTION('Cannot insert this rule here.', 'HierarchyRequestError');
            } else {
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
            }
          } else {
            if (!(r.at === 'layer' && r.body === null) && (!BLOCK_AT[r.at] || r.body === null))
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
          }
          rule = makeRule(text, this._sheet, this);
          if (droppedRule(rule)) throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
        } else {
          j = scanTo(text, 0, '{;}');
          if (j >= 0 && text[j] === '{') {
            end = matchBlock(text, j);
            if (end < text.length && trim(withoutComments(STR_SLICE(text, end + 1))) !== '')
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
            if (!validSelector(STR_SLICE(text, 0, j), inStyle || inScope, this._sheet))
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
            rule = makeRule(text, this._sheet, this);
          } else {
            if (!(inStyle || inScope) || scanTo(text, 0, '}') >= 0)
              throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
            rule = makeDecls(text, this._sheet, this);
            if (declsText(rule) === '') throw new SAFE_DOM_EXCEPTION('The input is not one supported CSS rule.', 'SyntaxError');
          }
        }
        ARR_SPLICE(this._children, index, 0, rule);
        this._commit();
        return index;
      }
      deleteRule(index) {
        index = index >>> 0;
        if (index >= this._children.length) throw new DOMException('The index is outside the rule list.', 'IndexSizeError');
        hidden(this._children[index], '_gone', true);
        this._children.splice(index, 1);
        this._commit();
      }
    }
    tag(CSSGroupingRule, 'CSSGroupingRule');
    class CSSConditionRule extends CSSGroupingRule {
      get conditionText() { return this._prelude; }
    }
    tag(CSSConditionRule, 'CSSConditionRule');
    class CSSStyleRule extends CSSGroupingRule {
      get selectorText() { return this._prelude; }
      set selectorText(v) {
        var old = this._prelude, p = this._parent, inStyle = false, inScope = false, next;
        while (p) { if (p._kind === 'style') inStyle = true; else if (p._kind === 'scope') inScope = true; p = p._parent; }
        next = relative(selector(SAFE_STRING(v), this._sheet), this._parent);
        if (this._parent && !validSelector(next, inStyle || inScope, this._sheet)) return;
        this._prelude = next;
        if (!this._commit()) this._prelude = old;
      }
      get style() { if (!this._proxy) hidden(this, '_proxy', declProxy(this)); return this._proxy; }
      set style(v) { this.style.cssText = String(v); }
      get styleMap() { return native.ruleStyleMap(this, scratchOf); }
    }
    tag(CSSStyleRule, 'CSSStyleRule');
    class CSSNestedDeclarations extends CSSRule {
      get style() { if (!this._proxy) hidden(this, '_proxy', declProxy(this)); return this._proxy; }
      set style(v) { this.style.cssText = SAFE_STRING(v); }
    }
    tag(CSSNestedDeclarations, 'CSSNestedDeclarations');
    class CSSMediaRule extends CSSConditionRule {
      get conditionText() { return this.media.mediaText; }
      get media() {
        var rule = this;
        return mediaListOf(rule, function () { return rule._prelude; }, function (v) {
          var old = rule._prelude, t = collapse(v);
          // A text that would end the rule's prelude is no media query list.
          rule._prelude = closedMedia(t) !== null ? t : 'not all';
          if (!rule._commit()) rule._prelude = old;
        });
      }
      set media(v) { this.media.mediaText = v; }
    }
    tag(CSSMediaRule, 'CSSMediaRule');
    class CSSSupportsRule extends CSSConditionRule { }
    tag(CSSSupportsRule, 'CSSSupportsRule');
    // The queries of an @container prelude, each its name and its condition as CSSOM serializes them; null for one that drops the rule.
    function containerQueries(prelude) {
      var flat = native.containerQueries(prelude), out = [], i;
      if (flat === null) return null;
      for (i = 0; i + 1 < flat.length; i += 2) out.push([flat[i], flat[i + 1]]);
      return out;
    }
    // Serializes a CSS identifier per CSSOM.
    function serializeCssIdent(s) {
      var out = '', i, c, ch;
      for (i = 0; i < s.length; i++) {
        c = s.charCodeAt(i);
        ch = s.charAt(i);
        if (c === 0) out += '\uFFFD';
        else if ((c >= 0x01 && c <= 0x1F) || c === 0x7F) out += '\\' + c.toString(16) + ' ';
        else if ((i === 0 && c >= 0x30 && c <= 0x39) || (i === 1 && c >= 0x30 && c <= 0x39 && s.charCodeAt(0) === 0x2D)) out += '\\' + c.toString(16) + ' ';
        else if (i === 0 && s.length === 1 && c === 0x2D) out += '\\-';
        else if (c >= 0x80 || c === 0x2D || c === 0x5F || (c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A)) out += ch;
        else out += '\\' + ch;
      }
      return out;
    }
    // Serializes a CSS string per CSSOM.
    function serializeCssString(s) {
      var out = '"', i, c, ch;
      for (i = 0; i < s.length; i++) {
        c = s.charCodeAt(i);
        ch = s.charAt(i);
        if (c === 0) out += '\uFFFD';
        else if ((c >= 0x01 && c <= 0x1F) || c === 0x7F) out += '\\' + c.toString(16) + ' ';
        else if (c === 0x22 || c === 0x5C) out += '\\' + ch;
        else out += ch;
      }
      return out + '"';
    }
    // Whether a rule inside another one is no rule: a group without a block, an @container whose condition is not valid, an @starting-style or @view-transition with a prelude, or an invalid @property.
    function droppedRule(rule) {
      return rule._bare === true ||
        (rule._kind === 'container' && native.containerQueries(rule._prelude) === null) ||
        (rule._kind === 'starting-style' && trim(withoutComments(rule._prelude)) !== '') ||
        (rule._kind === 'property' && rule._prop === null) ||
        (rule._kind === 'view-transition' && trim(withoutComments(rule._prelude)) !== '');
    }
    class CSSContainerRule extends CSSConditionRule {
      get conditionText() {
        return (containerQueries(this._prelude) || []).map(function (q) { return q[0] !== '' && q[1] !== '' ? q[0] + ' ' + q[1] : q[0] + q[1]; }).join(', ');
      }
      get containerName() { var q = containerQueries(this._prelude) || []; return q.length === 1 ? q[0][0] : ''; }
      get containerQuery() { var q = containerQueries(this._prelude) || []; return q.length === 1 ? q[0][1] : ''; }
      // The same frozen list while the prelude is the same.
      get conditions() {
        var rule = ruleOfKind(this, 'container'), queries, list, i;
        if (rule._conditionsFor === rule._prelude) return rule._conditions;
        queries = containerQueries(rule._prelude) || [];
        list = [];
        for (i = 0; i < queries.length; i++) ARR_PUSH(list, { name: queries[i][0], query: queries[i][1] });
        hidden(rule, '_conditions', OBJECT_FREEZE(list));
        hidden(rule, '_conditionsFor', rule._prelude);
        return rule._conditions;
      }
    }
    tag(CSSContainerRule, 'CSSContainerRule');
    class CSSScopeRule extends CSSGroupingRule {
      get start() { return this._scope[0]; }
      get end() { return this._scope[1]; }
    }
    tag(CSSScopeRule, 'CSSScopeRule');
    class CSSLayerBlockRule extends CSSGroupingRule {
      get name() { return this._prelude; }
    }
    tag(CSSLayerBlockRule, 'CSSLayerBlockRule');
    class CSSLayerStatementRule extends CSSRule {
      get nameList() { return this._prelude.split(',').map(trim); }
    }
    tag(CSSLayerStatementRule, 'CSSLayerStatementRule');
    class CSSStartingStyleRule extends CSSGroupingRule { }
    tag(CSSStartingStyleRule, 'CSSStartingStyleRule');
    class CSSFontFaceRule extends CSSRule {
      get style() { return descsOf(this); }
    }
    delete CSSFontFaceRule.prototype.constructor;
    OBJECT_DEFINE_PROPERTY(CSSFontFaceRule.prototype, 'constructor', { __proto__: null, value: CSSFontFaceRule, writable: true, enumerable: false, configurable: true });
    tag(CSSFontFaceRule, 'CSSFontFaceRule');
    // Checks that rule is a genuine CSSPropertyRule instance and returns its parsed descriptor array.
    function propertyDataOf(rule) {
      var data = rule && typeof rule === 'object' ? WEAK_MAP_GET(propertyRuleData, rule) : undefined;
      if (data === undefined) throw new TypeError('Illegal invocation');
      return data;
    }
    class CSSPropertyRule extends CSSRule {
      get name() { var d = propertyDataOf(this); return d ? d[0] : this._prelude; }
      get syntax() { var d = propertyDataOf(this); return d ? d[1] : ''; }
      get inherits() { var d = propertyDataOf(this); return d ? d[2] : false; }
      get initialValue() { var d = propertyDataOf(this); return d ? d[3] : null; }
    }
    tag(CSSPropertyRule, 'CSSPropertyRule');
    class CSSCounterStyleRule extends CSSRule {
      get name() { return this._prelude; }
    }
    tag(CSSCounterStyleRule, 'CSSCounterStyleRule');
    class CSSPageRule extends CSSGroupingRule {
      get selectorText() { return this._prelude; }
      set selectorText(v) {
        var rule = ruleOfKind(this, 'page'), next = pageSelector(SAFE_STRING(v)), old = rule._prelude;
        if (next === null) return;
        rule._prelude = next;
        if (!rule._commit()) rule._prelude = old;
      }
      get style() { return descsOf(this); }
      set style(v) { ruleOfKind(this, 'page'); this.style.cssText = SAFE_STRING(v); }
    }
    delete CSSPageRule.prototype.constructor;
    OBJECT_DEFINE_PROPERTY(CSSPageRule.prototype, 'constructor', { __proto__: null, value: CSSPageRule, writable: true, enumerable: false, configurable: true });
    tag(CSSPageRule, 'CSSPageRule');
    class CSSMarginRule extends CSSRule {
      get name() { return this._kind; }
      get style() { if (!this._proxy) hidden(this, '_proxy', declProxy(this)); return this._proxy; }
      set style(v) { this.style.cssText = String(v); }
    }
    tag(CSSMarginRule, 'CSSMarginRule');
    class CSSNamespaceRule extends CSSRule {
      get prefix() { var parts = namespaceParts(ruleOfKind(this, 'namespace')._prelude); return parts !== null ? parts.prefix : ''; }
      get namespaceURI() { var parts = namespaceParts(ruleOfKind(this, 'namespace')._prelude); return parts !== null ? parts.uri : ''; }
    }
    tag(CSSNamespaceRule, 'CSSNamespaceRule');
    class CSSImportRule extends CSSRule {
      get href() { return unescapeCss(importParts(this._prelude).url); }
      get media() {
        var rule = this;
        return mediaListOf(rule, function () { return importParts(rule._prelude).media; }, function (v) {
          var t, text;
          // A text that would end the rule is no media query list.
          t = closedMedia(collapse(v));
          // The list as the engine reads it; one that would read as the rule's layer or supports() matches nothing instead.
          t = t === null ? 'not all' : ARR_JOIN(native.mediaQueries(t), ', ');
          if (RE_TEST(/^(?:layer(?![-\w\\]|[^\x00-\x7f])|supports\()/i, t)) t = 'not all';
          text = importText(importParts(rule._prelude), t);
          if (rule._id === undefined || native.importRewrite(rule._sheet, rule._id, text)) rule._prelude = STR_SLICE(text, 8, -1);
        });
      }
      set media(v) { this.media.mediaText = v; }
      // The sheet the rule names, once it has arrived; the engine decides whether it may be read.
      get styleSheet() {
        var child;
        if (!this._sheet || this._id === undefined) return null;
        child = native.importSheet(this._sheet, this._id);
        if (!child) return null;
        if (MAP_GET(sheetMap(this._sheet), this._id) === this) WEAK_MAP_SET(importRules, child, this);
        return child;
      }
      get layerName() { return importParts(this._prelude).layer; }
      get supportsText() { return importParts(this._prelude).supports; }
    }
    tag(CSSImportRule, 'CSSImportRule');
    // A percentage as a keyframe selector writes one.
    var KEY_PERCENT = /^[+-]?(?:\d+(?:\.\d+)?|\.\d+)(?:e[+-]?\d+)?%$/;
    // The list of keyframe selectors (from, to, a percentage from 0% to 100%, or with the scroll timelines on a timeline range
    // name and any percentage, separated by commas) as percentages, a named one after its name, joined by ", "; null when
    // one of them is no selector (https://drafts.csswg.org/scroll-animations-1/#named-range-keyframes).
    function keyList(text) {
      var rest = withoutComments(text), out = '', pos = 0, comma, item, low, n, named, space, name, percent;
      var ranged = typeof native.timelinesEnabled === 'function' && native.timelinesEnabled();
      do {
        comma = STRING_INDEX_OF(rest, ',', pos);
        item = trim(comma < 0 ? STR_SLICE(rest, pos) : STR_SLICE(rest, pos, comma));
        pos = comma + 1;
        low = STR_LOWER(item);
        named = ranged ? RE_EXEC(/^(cover|contain|entry-crossing|exit-crossing|entry|exit|scroll)[ \t\n\r\f]+/, low) : null;
        if (named !== null) {
          name = named[1];
          percent = STR_SLICE(low, named[0].length);
          if (!RE_TEST(KEY_PERCENT, percent)) return null;
          out += (out === '' ? '' : ', ') + name + ' ' + SAFE_STRING(+STR_SLICE(percent, 0, -1)) + '%';
          continue;
        }
        if (low === 'from') n = 0;
        else if (low === 'to') n = 100;
        else {
          if (!RE_TEST(KEY_PERCENT, low)) return null;
          n = +STR_SLICE(item, 0, -1);
          if (!(n >= 0 && n <= 100)) return null;
        }
        out += (out === '' ? '' : ', ') + SAFE_STRING(n) + '%';
      } while (comma >= 0);
      return out;
    }
    // The name of an @keyframes prelude, an identifier or a string, without its escapes.
    function keyframesName(prelude) {
      var t = trim(withoutComments(prelude));
      if (parseQuotedOnly(t) !== null) t = parseQuotedOnly(t);
      return unescapeCss(t);
    }
    // The keyframes are also the rule's own indexed members, set again whenever their number changes.
    function syncIndexes(rule) {
      var i, old = rule._indexed || 0;
      for (i = 0; i < old; i++) REFLECT_DELETE_PROPERTY(rule, SAFE_STRING(i));
      for (i = 0; i < rule._children.length; i++) {
        OBJECT_DEFINE_PROPERTY(rule, SAFE_STRING(i), { __proto__: null, value: rule._children[i], writable: false, enumerable: true, configurable: true });
      }
      hidden(rule, '_indexed', rule._children.length);
    }
    function keyframesOf(rule) {
      if (!rule || typeof rule !== 'object' || (rule._kind !== 'keyframes' && rule._kind !== '-webkit-keyframes'))
        throw new SAFE_TYPE_ERROR('Illegal invocation');
      return rule;
    }
    // The index of the last keyframe whose offsets are the ones key lists, in the same order; -1 when there is none.
    function findKeyframe(rule, key) {
      var list = keyList(key), i;
      if (list === null) return -1;
      for (i = rule._children.length - 1; i >= 0; i--) if (rule._children[i]._prelude === list) return i;
      return -1;
    }
    function keyArgument(name, count) {
      if (count < 1)
        throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on 'CSSKeyframesRule': 1 argument required, but only 0 present.");
    }
    class CSSKeyframesRule extends CSSRule {
      get name() { return keyframesOf(this)._prelude; }
      set name(v) {
        var rule = keyframesOf(this), old = rule._prelude;
        rule._prelude = SAFE_STRING(v);
        if (!rule._commit()) rule._prelude = old;
      }
      get cssRules() {
        var rule = keyframesOf(this);
        if (!rule._list) hidden(rule, '_list', arrayList(rule));
        return rule._list;
      }
      appendRule(text) {
        var rule = keyframesOf(this), r, j, end;
        keyArgument('appendRule', arguments.length);
        text = trim(SAFE_STRING(text));
        r = parseRule(text);
        j = scanTo(text, 0, '{;}');
        if (r.at !== null || r.body === null || j < 0 || text[j] !== '{') return;
        end = matchBlock(text, j);
        if (end < text.length && trim(withoutComments(STR_SLICE(text, end + 1))) !== '') return;
        if (keyList(r.prelude) === null) return;
        ARR_PUSH(rule._children, makeKeyframe(text, rule._sheet, rule));
        syncIndexes(rule);
        rule._commit();
      }
      deleteRule(select) {
        var rule = keyframesOf(this), i;
        keyArgument('deleteRule', arguments.length);
        i = findKeyframe(rule, SAFE_STRING(select));
        if (i < 0) return;
        hidden(rule._children[i], '_gone', true);
        ARR_SPLICE(rule._children, i, 1);
        syncIndexes(rule);
        rule._commit();
      }
      findRule(select) {
        var rule = keyframesOf(this), i;
        keyArgument('findRule', arguments.length);
        i = findKeyframe(rule, SAFE_STRING(select));
        return i < 0 ? null : rule._children[i];
      }
      get length() { return keyframesOf(this)._children.length; }
    }
    OBJECT_DEFINE_PROPERTY(CSSKeyframesRule.prototype, Symbol.iterator, { __proto__: null, value: ARR_VALUES, writable: true, configurable: true });
    tag(CSSKeyframesRule, 'CSSKeyframesRule');
    class CSSKeyframeRule extends CSSRule {
      get keyText() { return ruleOfKind(this, 'keyframe')._prelude; }
      set keyText(v) {
        var rule = ruleOfKind(this, 'keyframe'), text = SAFE_STRING(v), next = keyList(text), old = rule._prelude;
        if (next === null) {
          throw new SAFE_DOM_EXCEPTION("Failed to set the 'keyText' property on 'CSSKeyframeRule': The key '" + text +
            "' is invalid and cannot be parsed", 'SyntaxError');
        }
        rule._prelude = next;
        if (!rule._commit()) rule._prelude = old;
      }
      get style() { if (!this._proxy) hidden(this, '_proxy', declProxy(this)); return this._proxy; }
      set style(v) { ruleOfKind(this, 'keyframe'); this.style.cssText = SAFE_STRING(v); }
    }
    tag(CSSKeyframeRule, 'CSSKeyframeRule');
    // The descriptors of a genuine CSSViewTransitionRule.
    function viewTransitionDataOf(rule) {
      var data = rule && typeof rule === 'object' ? WEAK_MAP_GET(viewTransitionData, rule) : undefined;
      if (data === undefined) throw new TypeError('Illegal invocation');
      return data;
    }
    class CSSViewTransitionRule extends CSSRule {
      get navigation() { return viewTransitionDataOf(this)[0]; }
      get types() { return viewTransitionDataOf(this)[1]; }
    }
    tag(CSSViewTransitionRule, 'CSSViewTransitionRule');
    // Reads the descriptors of an @view-transition rule's body with the engine's grammar.
    function readViewTransition(r) {
      var data = r.body === null || typeof native.viewTransitionRule !== 'function' ? null : native.viewTransitionRule(r.prelude, r.body);
      var types = data !== null && data[1] !== null ? data[1] : [];
      return [data === null ? '' : data[0], OBJECT_FREEZE(types), data !== null && data[1] !== null];
    }
    // The text of an @view-transition rule: the descriptors it gives.
    function viewTransitionText(data) {
      var text = '@view-transition { ', types = data[1], list = [], i;
      if (data[0] !== '') text += 'navigation: ' + data[0] + '; ';
      if (data[2]) {
        for (i = 0; i < types.length; i++) ARR_PUSH(list, serializeCssIdent(types[i]));
        text += 'types: ' + (types.length === 0 ? 'none' : list.join(' ')) + '; ';
      }
      return text + '}';
    }

    // CSSPositionTryRule's declarations: only the properties a position fallback can change.
    var TRY_PROPS = ['margin', 'margin-top', 'margin-right', 'margin-bottom', 'margin-left', 'margin-block', 'margin-block-start', 'margin-block-end',
      'margin-inline', 'margin-inline-start', 'margin-inline-end', 'inset', 'top', 'left', 'right', 'bottom', 'inset-block', 'inset-block-start',
      'inset-block-end', 'inset-inline', 'inset-inline-start', 'inset-inline-end', 'width', 'height', 'min-width', 'max-width', 'min-height', 'max-height',
      'block-size', 'min-block-size', 'max-block-size', 'inline-size', 'min-inline-size', 'max-inline-size', 'place-self', 'align-self', 'justify-self',
      'position-anchor', 'position-area'];
    var scratchProbe = null;
    function validValue(name, value) {
      if (RE_TEST(/^(unset|initial|inherit|revert|revert-layer)$/i, value)) return STR_LOWER(value);
      if (!scratchProbe) scratchProbe = DOC_CREATE_ELEMENT ? DOC_CREATE_ELEMENT(document, 'div') : document.createElement('div');
      var st = EL_STYLE_GET ? EL_STYLE_GET(scratchProbe) : scratchProbe.style;
      if (NATIVE_DECL_CSSTEXT_SET && NATIVE_DECL_SET_PROP && NATIVE_DECL_GET_PROP) {
        NATIVE_DECL_CSSTEXT_SET(st, '');
        NATIVE_DECL_SET_PROP(st, name, value);
        var out = NATIVE_DECL_GET_PROP(st, name);
        NATIVE_DECL_CSSTEXT_SET(st, '');
        return out;
      }
      st.cssText = '';
      st.setProperty(name, value);
      var fallback = st.getPropertyValue(name);
      st.cssText = '';
      return fallback;
    }
    var TRY_PROPS_MAP = { __proto__: null };
    for (var tpi = 0; tpi < TRY_PROPS.length; tpi++) TRY_PROPS_MAP[TRY_PROPS[tpi]] = 1;
    function newStyleDecl() {
      var el = DOC_CREATE_ELEMENT ? DOC_CREATE_ELEMENT(document, 'div') : document.createElement('div');
      return EL_STYLE_GET ? EL_STYLE_GET(el) : el.style;
    }
    // Takes the declarations of text that a position-try rule may have (a function of its own: a script sees no member for it).
    function fillTryDescriptors(descriptors, text) {
      var decls = rawDecls(text), i, d;
      for (i = 0; i < decls.length; i++) {
        d = decls[i];
        if (!TRY_PROPS_MAP[d[0]] || d[2]) continue;
        if (NATIVE_DECL_SET_PROP) NATIVE_DECL_SET_PROP(descriptors._st, d[0], d[1]);
        else descriptors._st.setProperty(d[0], d[1]);
      }
    }
    class CSSPositionTryDescriptors {
      constructor(k = undefined, rule) {
        throwIllegal(k);
        coverNativeNames();
        hidden(this, '_rule', rule);
        hidden(this, '_st', newStyleDecl());
      }
      get parentRule() { return this._rule; }
      get length() { return NATIVE_DECL_LENGTH_GET ? NATIVE_DECL_LENGTH_GET(this._st) : this._st.length; }
      item(i) { return NATIVE_DECL_ITEM ? NATIVE_DECL_ITEM(this._st, i >>> 0) : this._st.item(i >>> 0); }
      getPropertyValue(name) {
        name = STR_LOWER(SAFE_STRING(name));
        if (!TRY_PROPS_MAP[name]) return '';
        return NATIVE_DECL_GET_PROP ? NATIVE_DECL_GET_PROP(this._st, name) : this._st.getPropertyValue(name);
      }
      getPropertyPriority(name) {
        name = STR_LOWER(SAFE_STRING(name));
        if (!TRY_PROPS_MAP[name]) return '';
        return NATIVE_DECL_GET_PRIO ? NATIVE_DECL_GET_PRIO(this._st, name) : this._st.getPropertyPriority(name);
      }
      setProperty(name, value, priority = undefined) {
        name = STR_LOWER(SAFE_STRING(name));
        if (!TRY_PROPS_MAP[name]) return;
        value = trim(SAFE_STRING(value === undefined ? '' : value));
        if (value === '') { this.removeProperty(name); return; }
        priority = priority !== undefined && STR_LOWER(SAFE_STRING(priority)) === 'important' ? 'important' : '';
        if (NATIVE_DECL_SET_PROP) NATIVE_DECL_SET_PROP(this._st, name, value, priority);
        else this._st.setProperty(name, value, priority);
        this._rule._commit();
      }
      removeProperty(name) {
        var old;
        name = STR_LOWER(SAFE_STRING(name));
        if (!TRY_PROPS_MAP[name]) return '';
        old = NATIVE_DECL_REMOVE_PROP ? NATIVE_DECL_REMOVE_PROP(this._st, name) : this._st.removeProperty(name);
        this._rule._commit();
        return old;
      }
      get cssText() { return NATIVE_DECL_CSSTEXT_GET ? NATIVE_DECL_CSSTEXT_GET(this._st) : this._st.cssText; }
      set cssText(text) {
        if (NATIVE_DECL_CSSTEXT_SET) NATIVE_DECL_CSSTEXT_SET(this._st, '');
        else this._st.cssText = '';
        fillTryDescriptors(this, SAFE_STRING(text));
        this._rule._commit();
      }
    }
    if (CSS_DECL_PROTO) {
      OBJECT_SET_PROTOTYPE_OF(CSSPositionTryDescriptors.prototype, CSS_DECL_PROTO);
      OBJECT_SET_PROTOTYPE_OF(CSSPositionTryDescriptors, g.CSSStyleDeclaration);
    }
    // The engine's accessors of the other properties do not take these objects: such a name is a plain property here. Done when the first one is made.
    var nativeCovered = !CSS_DECL_PROTO;
    function coverNativeNames() {
      var proto = CSSPositionTryDescriptors.prototype, names, i;
      if (nativeCovered) return;
      nativeCovered = true;
      names = REFLECT_OWN_KEYS(CSS_DECL_PROTO);
      for (i = 0; i < names.length; i++) {
        if (typeof names[i] === 'string' && !REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, names[i]))
          OBJECT_DEFINE_PROPERTY(proto, names[i], { __proto__: null, value: undefined, writable: true, enumerable: true, configurable: true });
      }
    }
    tag(CSSPositionTryDescriptors, 'CSSPositionTryDescriptors');
    // The camel-cased names of TRY_PROPS, in the same order.
    var TRY_CAMEL = ['margin', 'marginTop', 'marginRight', 'marginBottom', 'marginLeft', 'marginBlock', 'marginBlockStart', 'marginBlockEnd', 'marginInline',
      'marginInlineStart', 'marginInlineEnd', 'inset', 'top', 'left', 'right', 'bottom', 'insetBlock', 'insetBlockStart', 'insetBlockEnd',
      'insetInline', 'insetInlineStart', 'insetInlineEnd', 'width', 'height', 'minWidth', 'maxWidth', 'minHeight', 'maxHeight', 'blockSize',
      'minBlockSize', 'maxBlockSize', 'inlineSize', 'minInlineSize', 'maxInlineSize', 'placeSelf', 'alignSelf', 'justifySelf', 'positionAnchor',
      'positionArea'];
    // The accessors of one name of a property (each name has its own getter and setter, named after it).
    function tryAccessor(name, p) {
      OBJECT_DEFINE_PROPERTY(CSSPositionTryDescriptors.prototype, name, { __proto__: null,
        get: function () { return this.getPropertyValue(p); },
        set: function (v) { this.setProperty(p, v); },
        enumerable: true, configurable: true
      });
    }
    TRY_PROPS.forEach(function (p, i) {
      tryAccessor(p, p);
      if (TRY_CAMEL[i] !== p) tryAccessor(TRY_CAMEL[i], p);
    });
    class CSSPositionTryRule extends CSSRule {
      get name() { return this._prelude; }
      get style() { return this._tryDecls; }
      set style(v) { ruleOfKind(this, 'position-try')._tryDecls.cssText = SAFE_STRING(v); }
    }
    tag(CSSPositionTryRule, 'CSSPositionTryRule');

    // Converts a camelCase IDL attribute name to kebab-case without calling prototype replace.
    function camelToKebab(k) {
      var out = '', i, code;
      for (i = 0; i < k.length; i++) {
        code = STR_CHAR_CODE_AT(k, i);
        if (code >= 65 && code <= 90) out += '-' + STR_FROM_CHAR_CODE(code + 32);
        else out += k[i];
      }
      return out;
    }
    // Splits a string on ASCII whitespace without calling prototype split.
    function splitSpaces(s) {
      var out = [], i = 0, start, c;
      while (i < s.length) {
        while (i < s.length && (s[i] === ' ' || s[i] === '\t' || s[i] === '\n' || s[i] === '\r' || s[i] === '\f')) i++;
        if (i >= s.length) break;
        start = i;
        while (i < s.length && s[i] !== ' ' && s[i] !== '\t' && s[i] !== '\n' && s[i] !== '\r' && s[i] !== '\f') i++;
        ARR_PUSH(out, STR_SLICE(s, start, i));
      }
      return out;
    }
    // Validates and normalizes one @font-face descriptor value; returns null if invalid.
    function normalizeFontFaceDesc(name, value) {
      var low, parts, i, n1, n2, p1, p2, pos, comma, seg, m;
      value = trim(value);
      if (value === '' || scanTo(value, 0, ';{}') >= 0) return null;
      if (name === 'src') {
        seg = normalizeFontSrc(value);
        return seg === '' ? null : seg;
      }
      if (name === 'font-family') {
        if (parseQuotedOnly(value) !== null) return value;
        if (RE_TEST(/^[a-zA-Z_\u0080-\uffff-][a-zA-Z0-9_\u0080-\uffff-]*(?:\s+[a-zA-Z_\u0080-\uffff-][a-zA-Z0-9_\u0080-\uffff-]*)*$/, value)) return value;
        return null;
      }
      if (name === 'font-weight') {
        low = STR_LOWER(value);
        if (low === 'auto' || low === 'normal' || low === 'bold') return low;
        parts = splitSpaces(value);
        if (parts.length < 1 || parts.length > 2) return null;
        if (!RE_TEST(/^(?:\d+(?:\.\d+)?|\.\d+)$/, parts[0])) return null;
        n1 = +parts[0];
        if (!(n1 >= 1 && n1 <= 1000)) return null;
        if (parts.length === 1) return parts[0];
        if (!RE_TEST(/^(?:\d+(?:\.\d+)?|\.\d+)$/, parts[1])) return null;
        n2 = +parts[1];
        if (!(n2 >= 1 && n2 <= 1000)) return null;
        return parts[0] + ' ' + parts[1];
      }
      if (name === 'font-display') {
        low = STR_LOWER(value);
        return FONT_DISPLAY_KW[low] ? low : null;
      }
      if (name === 'font-style') {
        parts = splitSpaces(value);
        if (parts.length === 1) {
          low = STR_LOWER(parts[0]);
          return FONT_STYLE_KW[low] ? low : null;
        }
        if (parts.length >= 2 && parts.length <= 3 && STR_LOWER(parts[0]) === 'oblique') {
          for (i = 1; i < parts.length; i++) {
            if (!RE_TEST(/^[+-]?(?:\d+(?:\.\d+)?|\.\d+)(?:deg|grad|rad|turn)$/i, parts[i])) return null;
          }
          return 'oblique ' + (parts.length === 2 ? parts[1] : parts[1] + ' ' + parts[2]);
        }
        return null;
      }
      if (name === 'font-stretch' || name === 'font-width') {
        low = STR_LOWER(value);
        if (FONT_STRETCH_KW[low]) return low;
        parts = splitSpaces(value);
        if (parts.length < 1 || parts.length > 2) return null;
        for (i = 0; i < parts.length; i++) {
          if (!RE_TEST(/^(?:\d+(?:\.\d+)?|\.\d+)%$/, parts[i])) return null;
        }
        return parts.length === 1 ? parts[0] : parts[0] + ' ' + parts[1];
      }
      if (name === 'unicode-range') {
        parts = [];
        pos = 0;
        while (pos <= value.length) {
          comma = scanTo(value, pos, ',');
          seg = trim(comma < 0 ? STR_SLICE(value, pos) : STR_SLICE(value, pos, comma));
          pos = comma < 0 ? value.length + 1 : comma + 1;
          if (!RE_TEST(/^U\+(?:[0-9a-fA-F]{1,6}(?:-[0-9a-fA-F]{1,6})?|[0-9a-fA-F]{0,5}\?{1,6})$/i, seg)) return null;
          ARR_PUSH(parts, seg);
        }
        return parts.length ? ARR_JOIN(parts, ', ') : null;
      }
      if (name === 'ascent-override' || name === 'descent-override' || name === 'line-gap-override') {
        low = STR_LOWER(value);
        if (low === 'normal') return 'normal';
        return RE_TEST(/^(?:\d+(?:\.\d+)?|\.\d+)%$/, value) ? value : null;
      }
      if (name === 'size-adjust') {
        return RE_TEST(/^(?:\d+(?:\.\d+)?|\.\d+)%$/, value) ? value : null;
      }
      return value;
    }
    // Tells whether a string key is a canonical non-negative array index.
    function isIndexKey(k) {
      var i, code;
      if (k.length === 0) return false;
      if (k.length > 1 && k[0] === '0') return false;
      for (i = 0; i < k.length; i++) {
        code = STR_CHAR_CODE_AT(k, i);
        if (code < 48 || code > 57) return false;
      }
      return true;
    }

    function normalizePageSize(val) {
      var parts = trim(withoutComments(val)).split(/\s+/), a, b;
      if (parts.length === 1) {
        a = STR_LOWER(parts[0]);
        if (a === 'auto' || a === 'portrait' || a === 'landscape' || PAGE_SIZE_KEYWORDS[a]) return a;
        return parts[0];
      }
      if (parts.length === 2) {
        a = STR_LOWER(parts[0]);
        b = STR_LOWER(parts[1]);
        if (PAGE_SIZE_KEYWORDS[a] && (b === 'portrait' || b === 'landscape'))
          return b === 'portrait' ? a : a + ' landscape';
        if ((a === 'portrait' || a === 'landscape') && PAGE_SIZE_KEYWORDS[b])
          return a === 'portrait' ? b : b + ' landscape';
        return parts[0] + ' ' + parts[1];
      }
      return val;
    }
    // Page declarations: standard CSS properties backed by a native CSSStyleDeclaration (for shorthand expansion/serialization)
    // plus @page-only descriptors (size, page-orientation) kept in a side list.
    function pageInit(rule) {
      var st, extra, i, d, j, found, val;
      if (rule._pageSt) return;
      st = newStyleDecl();
      extra = [];
      for (i = 0; i < rule._rawList.length; i++) {
        d = rule._rawList[i];
        if (PAGE_ONLY_DESCS[d[0]]) {
          val = d[0] === 'size' ? normalizePageSize(d[1]) : d[1];
          found = false;
          for (j = 0; j < extra.length; j++) {
            if (extra[j][0] === d[0]) { extra[j] = [d[0], val, d[2]]; found = true; break; }
          }
          if (!found) ARR_PUSH(extra, [d[0], val, d[2]]);
        } else if (NATIVE_DECL_SET_PROP) {
          NATIVE_DECL_SET_PROP(st, d[0], d[1], d[2] ? 'important' : '');
        } else {
          st.setProperty(d[0], d[1], d[2] ? 'important' : '');
        }
      }
      hidden(rule, '_pageSt', st);
      hidden(rule, '_pageExtra', extra);
    }
    function pageCssText(rule) {
      var a, b;
      pageInit(rule);
      a = NATIVE_DECL_CSSTEXT_GET ? NATIVE_DECL_CSSTEXT_GET(rule._pageSt) : rule._pageSt.cssText;
      b = rawText(rule._pageExtra);
      if (a && b) return a + ' ' + b;
      return a || b;
    }
    function pageDescsOf(rule) {
      if (!rule._descObj) {
        pageInit(rule);
        var st = rule._pageSt;
        var extra = rule._pageExtra;
        var obj = OBJECT_CREATE(CSS_DECL_PROTO || Object.prototype);
        function stLen() { return NATIVE_DECL_LENGTH_GET ? NATIVE_DECL_LENGTH_GET(st) : st.length; }
        function getPropertyValue(n) {
          var v, i;
          n = STR_LOWER(SAFE_STRING(n));
          if (!PAGE_ONLY_DESCS[n]) {
            v = NATIVE_DECL_GET_PROP ? NATIVE_DECL_GET_PROP(st, n) : st.getPropertyValue(n);
            if (v !== '') return v;
          }
          for (i = 0; i < extra.length; i++) if (extra[i][0] === n) return extra[i][1];
          return '';
        }
        function getPropertyPriority(n) {
          var p, i;
          n = STR_LOWER(SAFE_STRING(n));
          if (!PAGE_ONLY_DESCS[n]) {
            p = NATIVE_DECL_GET_PRIO ? NATIVE_DECL_GET_PRIO(st, n) : st.getPropertyPriority(n);
            if (p !== '') return p;
          }
          for (i = 0; i < extra.length; i++) if (extra[i][0] === n) return extra[i][2] ? 'important' : '';
          return '';
        }
        function item(n) {
          var idx = n >>> 0, sl = stLen();
          if (idx < sl) return NATIVE_DECL_ITEM ? NATIVE_DECL_ITEM(st, idx) : st.item(idx);
          idx -= sl;
          return idx < extra.length ? extra[idx][0] : '';
        }
        function removeProperty(n) {
          var old, i;
          n = STR_LOWER(SAFE_STRING(n));
          if (!PAGE_ONLY_DESCS[n]) {
            old = NATIVE_DECL_REMOVE_PROP ? NATIVE_DECL_REMOVE_PROP(st, n) : st.removeProperty(n);
            if (old !== '') { rule._commit(); return old; }
          }
          for (i = 0; i < extra.length; i++) {
            if (extra[i][0] === n) {
              old = extra[i][1];
              ARR_SPLICE(extra, i, 1);
              rule._commit();
              return old;
            }
          }
          return '';
        }
        function setProperty(n, val, priority) {
          var v, imp, i;
          n = STR_LOWER(SAFE_STRING(n));
          v = trim(SAFE_STRING(val === undefined ? '' : val));
          imp = priority !== undefined && STR_LOWER(SAFE_STRING(priority)) === 'important';
          if (v === '') { removeProperty(n); return; }
          if (PAGE_ONLY_DESCS[n]) {
            if (n === 'size') v = normalizePageSize(v);
            for (i = 0; i < extra.length; i++) {
              if (extra[i][0] === n) { extra[i][1] = v; extra[i][2] = imp; rule._commit(); return; }
            }
            ARR_PUSH(extra, [n, v, imp]);
            rule._commit();
            return;
          }
          if (NATIVE_DECL_SET_PROP) NATIVE_DECL_SET_PROP(st, n, v, imp ? 'important' : '');
          else st.setProperty(n, v, imp ? 'important' : '');
          rule._commit();
        }
        function setCssText(val) {
          var decls = rawDecls(SAFE_STRING(val)), i, j, d, found;
          if (NATIVE_DECL_CSSTEXT_SET) NATIVE_DECL_CSSTEXT_SET(st, '');
          else st.cssText = '';
          extra.length = 0;
          for (i = 0; i < decls.length; i++) {
            d = decls[i];
            if (PAGE_ONLY_DESCS[d[0]]) {
              if (d[0] === 'size') d = [d[0], normalizePageSize(d[1]), d[2]];
              found = false;
              for (j = 0; j < extra.length; j++) {
                if (extra[j][0] === d[0]) { extra[j] = d; found = true; break; }
              }
              if (!found) ARR_PUSH(extra, d);
            } else if (NATIVE_DECL_SET_PROP) {
              NATIVE_DECL_SET_PROP(st, d[0], d[1], d[2] ? 'important' : '');
            } else {
              st.setProperty(d[0], d[1], d[2] ? 'important' : '');
            }
          }
          rule._commit();
        }
        hidden(rule, '_descObj', new SAFE_PROXY(obj, {
          __proto__: null,
          get: function (t, k, r) {
            var idx, sl;
            if (k === 'length') return stLen() + extra.length;
            if (k === 'cssText') return pageCssText(rule);
            if (k === 'parentRule') return rule;
            if (k === 'getPropertyValue') return getPropertyValue;
            if (k === 'getPropertyPriority') return getPropertyPriority;
            if (k === 'setProperty') return setProperty;
            if (k === 'removeProperty') return removeProperty;
            if (k === 'item') return item;
            if (typeof k === 'string') {
              if (isIndexKey(k)) {
                idx = k >>> 0;
                sl = stLen();
                if (idx < sl) return NATIVE_DECL_ITEM ? NATIVE_DECL_ITEM(st, idx) : st.item(idx);
                idx -= sl;
                return idx < extra.length ? extra[idx][0] : undefined;
              }
              if (k === '__proto__' || OBJECT_PASSTHROUGH[k]) return REFLECT_GET(t, k, r);
              return getPropertyValue(camelToKebab(k));
            }
            return REFLECT_GET(t, k, r);
          },
          set: function (t, k, v) {
            if (k === 'cssText') { setCssText(v); return true; }
            if (typeof k === 'string' && k !== 'length' && k !== 'parentRule' &&
                k !== 'getPropertyValue' && k !== 'getPropertyPriority' &&
                k !== 'setProperty' && k !== 'removeProperty' && k !== 'item' &&
                !isIndexKey(k) && k !== '__proto__' && !OBJECT_PASSTHROUGH[k]) {
              setProperty(camelToKebab(k), v, '');
              return true;
            }
            return true;
          }
        }));
      }
      return rule._descObj;
    }

    // Descriptor blocks as written (font-face, property, counter-style, page).
    function descsOf(rule) {
      if (rule._kind === 'page') return pageDescsOf(rule);
      if (!rule._descObj) {
        var list = rule._rawList;
        var isFontFace = rule._kind === 'font-face';
        var obj = OBJECT_CREATE(CSS_DECL_PROTO || Object.prototype);
        function getPropertyValue(n) {
          var i;
          n = STR_LOWER(SAFE_STRING(n));
          for (i = 0; i < list.length; i++) if (list[i][0] === n) return list[i][1];
          return '';
        }
        function getPropertyPriority(n) {
          var i;
          n = STR_LOWER(SAFE_STRING(n));
          for (i = 0; i < list.length; i++) if (list[i][0] === n) return list[i][2] ? 'important' : '';
          return '';
        }
        function item(n) {
          var idx = n >>> 0;
          return idx < list.length ? list[idx][0] : '';
        }
        function removeProperty(n) {
          var i, old;
          n = STR_LOWER(SAFE_STRING(n));
          for (i = 0; i < list.length; i++) {
            if (list[i][0] === n) {
              old = list[i][1];
              ARR_SPLICE(list, i, 1);
              rule._commit();
              return old;
            }
          }
          return '';
        }
        function setProperty(n, val, priority) {
          var i, v, imp, norm;
          n = STR_LOWER(SAFE_STRING(n));
          v = trim(SAFE_STRING(val === undefined ? '' : val));
          imp = priority !== undefined && STR_LOWER(SAFE_STRING(priority)) === 'important';
          if (v === '') { removeProperty(n); return; }
          if (isFontFace) {
            if (FONT_FACE_DESCS[n]) {
              norm = normalizeFontFaceDesc(n, v);
              if (norm === null) return;
              v = norm;
            } else {
              v = validValue(n, v);
              if (v === '') return;
            }
          }
          for (i = 0; i < list.length; i++) {
            if (list[i][0] === n) {
              list[i][1] = v;
              list[i][2] = imp;
              rule._commit();
              return;
            }
          }
          ARR_PUSH(list, [n, v, imp]);
          rule._commit();
        }
        function setCssText(val) {
          var decls = rawDecls(SAFE_STRING(val)), i, j, d, norm, found;
          list.length = 0;
          for (i = 0; i < decls.length; i++) {
            d = decls[i];
            if (isFontFace) {
              if (!FONT_FACE_DESCS[d[0]]) continue;
              norm = normalizeFontFaceDesc(d[0], d[1]);
              if (norm === null) continue;
              d = [d[0], norm, d[2]];
            }
            found = false;
            for (j = 0; j < list.length; j++) {
              if (list[j][0] === d[0]) { list[j] = d; found = true; break; }
            }
            if (!found) ARR_PUSH(list, d);
          }
          rule._commit();
        }
        hidden(rule, '_descObj', new SAFE_PROXY(obj, {
          __proto__: null,
          get: function (t, k, r) {
            var idx;
            if (k === 'length') return list.length;
            if (k === 'cssText') return rawText(list);
            if (k === 'parentRule') return rule;
            if (k === 'getPropertyValue') return getPropertyValue;
            if (k === 'getPropertyPriority') return getPropertyPriority;
            if (k === 'setProperty') return setProperty;
            if (k === 'removeProperty') return removeProperty;
            if (k === 'item') return item;
            if (typeof k === 'string') {
              if (isIndexKey(k)) {
                idx = k >>> 0;
                return idx < list.length ? list[idx][0] : undefined;
              }
              if (k === '__proto__' || OBJECT_PASSTHROUGH[k]) return REFLECT_GET(t, k, r);
              return getPropertyValue(camelToKebab(k));
            }
            return REFLECT_GET(t, k, r);
          },
          set: function (t, k, v) {
            if (k === 'cssText') { setCssText(v); return true; }
            if (typeof k === 'string' && k !== 'length' && k !== 'parentRule' &&
                k !== 'getPropertyValue' && k !== 'getPropertyPriority' &&
                k !== 'setProperty' && k !== 'removeProperty' && k !== 'item' &&
                !isIndexKey(k) && k !== '__proto__' && !OBJECT_PASSTHROUGH[k]) {
              setProperty(camelToKebab(k), v, '');
              return true;
            }
            return true;
          }
        }));
      }
      return rule._descObj;
    }
    function findDesc(rule, name) { for (var i = 0; i < rule._rawList.length; i++) if (rule._rawList[i][0] === name) return rule._rawList[i][1]; return ''; }
    function unquote(s) { return /^(["']).*\1$/.test(s) ? s.slice(1, -1) : s; }

    // --- Parsing a rule's text into an object
    function pickClass(r, inStyle) {
      var at = r.at;
      if (at === null) return CSSStyleRule;
      switch (at) {
        case 'media': return CSSMediaRule;
        case 'supports': return CSSSupportsRule;
        case 'container': return CSSContainerRule;
        case 'scope': return CSSScopeRule;
        case 'layer': return r.body === null ? CSSLayerStatementRule : CSSLayerBlockRule;
        case 'starting-style': return CSSStartingStyleRule;
        case 'position-try': return CSSPositionTryRule;
        case 'font-face': return CSSFontFaceRule;
        case 'property': return CSSPropertyRule;
        case 'counter-style': return CSSCounterStyleRule;
        case 'page': return CSSPageRule;
        case 'namespace': return CSSNamespaceRule;
        case 'import': return CSSImportRule;
        case 'keyframes': case '-webkit-keyframes': return CSSKeyframesRule;
        case 'view-transition': return CSSViewTransitionRule;
        default: return MARGIN_AT[at] ? CSSMarginRule : CSSRule;
      }
    }
    function newRule(C) { var r = new C(RK); return r; }

    // The rules of @font-palette-values and @font-feature-values are objects of the surface table's interfaces, whose members the
    // script group "fontrules" gives; here a sheet's text is read into what those members and the rule's text show.
    var FONT_AT = { __proto__: null, 'font-palette-values': 'CSSFontPaletteValuesRule', 'font-feature-values': 'CSSFontFeatureValuesRule' };
    // The blocks of @font-feature-values, in the order its text is written in.
    var FEATURE_BLOCKS = ['annotation', 'ornaments', 'stylistic', 'swash', 'character-variant', 'styleset'];
    // The families of a @font-feature-values prelude, a family of several words written as a string.
    function familyList(prelude) {
      var out = '', i = 0, j, f;
      while (i < prelude.length) {
        j = scanTo(prelude, i, ',');
        if (j < 0) j = prelude.length;
        f = trim(STR_SLICE(prelude, i, j));
        i = j + 1;
        if (f === '') continue;
        if (f[0] === "'" && STRING_INDEX_OF(f, '"') < 0 && STRING_INDEX_OF(f, '\\') < 0) f = '"' + STR_SLICE(f, 1, f.length - 1) + '"';
        else if (f[0] !== '"' && f[0] !== "'" && RE_TEST(/\s/, f)) f = '"' + f + '"';
        out += (out === '' ? '' : ', ') + f;
      }
      return out;
    }
    // A feature value's name with its escapes read.
    function unescapeName(s) {
      var out = '', i = 0, c, hex, code;
      while (i < s.length) {
        c = s[i++];
        if (c !== '\\' || i >= s.length) { out += c; continue; }
        hex = '';
        while (hex.length < 6 && i < s.length && RE_TEST(/^[0-9a-fA-F]$/, s[i])) hex += s[i++];
        if (hex === '') { out += s[i++]; continue; }
        if (i < s.length && RE_TEST(/^\s$/, s[i])) i++;
        code = parseInt(hex, 16);
        out += STRING_FROM_CODE_POINT(code > 0 && code <= 0x10ffff ? code : 0xfffd);
      }
      return out;
    }
    // A block's declarations into its list of [name, numbers], in the order the names were first given.  The names keep their case;
    // a declaration whose value is not non-negative integers is dropped.
    function featureDecls(text, list) {
      var i = 0, j, k, c, d, name, words, values, at;
      while (i < text.length) {
        j = scanTo(text, i, ';');
        if (j < 0) j = text.length;
        c = STR_SLICE(text, i, j);
        i = j + 1;
        d = scanTo(c, 0, ':');
        if (d < 0) continue;
        name = unescapeName(trim(STR_SLICE(c, 0, d)));
        words = collapse(STR_SLICE(c, d + 1));
        if (name === '' || !RE_TEST(/^\d+( \d+)*$/, words)) continue;
        values = [];
        k = 0;
        while (k < words.length) {
          at = STRING_INDEX_OF(STR_SLICE(words, k), ' ');
          at = at < 0 ? words.length : k + at;
          ARR_PUSH(values, +STR_SLICE(words, k, at) >>> 0);
          k = at + 1;
        }
        for (k = 0; k < list.length; k++) if (list[k][0] === name) break;
        list[k] = [name, values];
      }
    }
    function makeFontRule(r, sheet, parent, src) {
      var rule = OBJECT_CREATE(native.surfacePrototype(FONT_AT[r.at])), list, palette, features, items, block, read, colors, i, k;
      hidden(rule, '_kind', r.at);
      hidden(rule, '_sheet', sheet);
      hidden(rule, '_parent', parent || null);
      hidden(rule, '_src', trim(src));
      hidden(rule, '_commit', commit);
      hidden(rule, '_text', serialize);
      if (r.at === 'font-palette-values') {
        // The engine reads the rule: its name, its families, its base palette and its colours (as the body writes them).
        read = native.paletteRule(r.prelude, r.body === null ? '' : r.body);
        palette = { __proto__: null, 'font-family': '', 'base-palette': '', 'override-colors': '' };
        hidden(rule, '_prelude', read === null ? '' : read[0]);
        if (read !== null) {
          palette['font-family'] = read[1];
          palette['base-palette'] = read[2];
          list = read[3];
          colors = '';
          for (i = 0; i < list.length; i += 2) colors += (colors === '' ? '' : ', ') + list[i] + ' ' + (validValue('color', list[i + 1]) || list[i + 1]);
          palette['override-colors'] = colors;
        }
        hidden(rule, '_palette', palette);
      } else {
        hidden(rule, '_prelude', familyList(r.prelude));
        features = [[], [], [], [], [], []];
        hidden(rule, '_features', features);
        items = r.body === null ? [] : parseItems(r.body, false);
        for (i = 0; i < items.length; i++) {
          if (!items[i].rule) continue;
          block = parseRule(items[i].rule);
          for (k = 0; k < FEATURE_BLOCKS.length; k++) if (FEATURE_BLOCKS[k] === block.at) break;
          if (k < FEATURE_BLOCKS.length && block.body !== null) featureDecls(block.body, features[k]);
        }
      }
      return rule;
    }
    function fontRuleText(rule) {
      var body = '', i, j, k, d, list, entry, values;
      if (rule._kind === 'font-palette-values') {
        d = ['font-family', 'base-palette', 'override-colors'];
        for (i = 0; i < d.length; i++) if (rule._palette[d[i]] !== '') body += d[i] + ': ' + rule._palette[d[i]] + '; ';
      } else {
        for (i = 0; i < FEATURE_BLOCKS.length; i++) {
          list = rule._features[i];
          if (list.length === 0) continue;
          body += '@' + FEATURE_BLOCKS[i] + ' { ';
          for (j = 0; j < list.length; j++) {
            entry = list[j];
            values = entry[1];
            body += serializeCssIdent(entry[0]) + ':';
            for (k = 0; k < values.length; k++) body += ' ' + values[k];
            body += '; ';
          }
          body += '} ';
        }
      }
      return '@' + rule._kind + ' ' + (rule._kind === 'font-palette-values' ? serializeCssIdent(rule._prelude) : rule._prelude) + ' { ' + body + '}';
    }
    function scopePair(prelude, sheet) {
      var start = null, end = null, m, rest = prelude, close;
      if (rest[0] === '(') {
        close = scanTo(rest, 1, ')');
        // scanTo skips brackets, so the closing parenthesis is found by balance.
        close = balance(rest, 0);
        start = selector(rest.slice(1, close), sheet);
        rest = trim(rest.slice(close + 1));
      }
      m = /^to\s*\(/i.exec(rest);
      if (m) {
        close = balance(rest, m[0].length - 1);
        end = selector(rest.slice(m[0].length, close), sheet);
      }
      return [start, end];
    }
    function balance(s, open) {
      var depth = 0, i = open, c;
      while (i < s.length) {
        c = s[i];
        if (c === '\\') { i += 2; continue; }
        if (c === '"' || c === "'") { i = skipString(s, i); continue; }
        if (c === '(') depth++;
        else if (c === ')') { depth--; if (!depth) return i; }
        i++;
      }
      return s.length;
    }
    function makeRule(src, sheet, parent) {
      var r = parseRule(src);
      if (r.at !== null && FONT_AT[r.at] !== undefined) return makeFontRule(r, sheet, parent, src);
      var C = pickClass(r), rule = newRule(C), kind = r.at === null ? 'style' : r.at, items, i, own, seenRule, child;
      hidden(rule, '_kind', kind);
      hidden(rule, '_sheet', sheet);
      hidden(rule, '_parent', parent || null);
      hidden(rule, '_src', trim(src));
      hidden(rule, '_prelude', r.at === null ? relative(selector(r.prelude, sheet), parent) : r.prelude);
      hidden(rule, '_commit', commit);
      hidden(rule, '_text', serialize);
      if (C === CSSGroupingRule || C.prototype instanceof CSSGroupingRule) {
        hidden(rule, '_children', []);
        if (r.body === null) hidden(rule, '_bare', true);
        var inStyle = false, p = rule;
        while (p) { if (p._kind === 'style') inStyle = true; p = p._parent; }
        items = r.body === null ? [] : parseItems(r.body, inStyle || C === CSSScopeRule || C === CSSPageRule);
        seenRule = false;
        if (C === CSSScopeRule) {
          var sp = scopePair(r.prelude, sheet);
          // The end of a scope is relative to its root, not to the rule around it.
          if (inStyle && sp[0] !== null) sp[0] = relative(sp[0], parent);
          hidden(rule, '_scope', sp);
        }
        if (C === CSSPageRule) {
          hidden(rule, '_rawList', []);
          for (i = 0; i < items.length; i++) {
            if (items[i].rule) {
              child = makeRule(items[i].rule, sheet, rule);
              // A margin rule has a block and no prelude; another rule is dropped.
              if (MARGIN_AT[child._kind] && trim(withoutComments(child._prelude)) === '' && !child._bare) ARR_PUSH(rule._children, child);
            } else if (items[i].decls !== undefined) {
              var pdecls = rawDecls(items[i].decls), pi;
              for (pi = 0; pi < pdecls.length; pi++) ARR_PUSH(rule._rawList, pdecls[pi]);
            }
          }
        } else {
          for (i = 0; i < items.length; i++) {
            if (items[i].rule) {
              child = makeRule(items[i].rule, sheet, rule);
              if (inStyle) {
                if (child._kind !== 'style' && child._kind !== 'layer' && !NESTED_AT[child._kind]) continue;
                if (child._kind === 'layer' && child._children === undefined) continue;
                if (child._kind === 'style' && !validSelector(child._prelude, true, sheet)) continue;
              } else {
                if (child.constructor === CSSRule || MARGIN_AT[child._kind] || child._kind === 'import' || child._kind === 'namespace') continue;
                if (child._kind === 'style' && isCustomDeclStart(child._prelude, 0, child._prelude.length)) continue;
              }
              if (droppedRule(child)) continue;
              seenRule = true;
              ARR_PUSH(rule._children, child);
            } else if (C === CSSStyleRule && !seenRule) {
              own = own === undefined ? items[i].decls : own + ';' + items[i].decls;
              scratchStyle(rule, own);
            } else if (C === CSSStyleRule || C === CSSScopeRule || inStyle) {
              child = makeDecls(items[i].decls, sheet, rule);
              if (declsText(child) !== '') ARR_PUSH(rule._children, child);
            }
          }
          if (C === CSSStyleRule && rule._declText === undefined) scratchStyle(rule, '');
        }
      } else if (C === CSSMarginRule) {
        if (r.body === null) hidden(rule, '_bare', true);
        scratchStyle(rule, r.body === null ? '' : r.body);
      } else if (C === CSSPositionTryRule) {
        var d = new CSSPositionTryDescriptors(RK, rule);
        hidden(rule, '_tryDecls', d);
        if (r.body !== null) fillTryDescriptors(d, parseItems(r.body, true).filter(function (x) { return x.decls !== undefined; }).map(function (x) { return x.decls; }).join(';'));
      } else if (C === CSSKeyframesRule) {
        hidden(rule, '_prelude', keyframesName(r.prelude));
        hidden(rule, '_children', []);
        items = r.body === null ? [] : parseItems(r.body, false);
        for (i = 0; i < items.length; i++) {
          // A keyframe whose list of offsets is invalid is no rule.
          if (!items[i].rule) continue;
          child = makeKeyframe(items[i].rule, sheet, rule);
          if (child !== null) ARR_PUSH(rule._children, child);
        }
        syncIndexes(rule);
      } else if (C === CSSNamespaceRule || C === CSSImportRule || C === CSSLayerStatementRule || C === CSSRule) {
        // Kept as written.
      } else if (C === CSSFontFaceRule) {
        hidden(rule, '_rawList', r.body === null ? [] : fontFaceDecls(r.body));
      } else if (C === CSSPropertyRule) {
        var propData = r.body === null || typeof native.propertyRule !== 'function' ? null : native.propertyRule(r.prelude, r.body);
        hidden(rule, '_prop', propData);
        WEAK_MAP_SET(propertyRuleData, rule, propData);
      } else if (C === CSSViewTransitionRule) {
        WEAK_MAP_SET(viewTransitionData, rule, readViewTransition(r));
      } else {
        hidden(rule, '_rawList', r.body === null ? [] : rawDecls(r.body));
      }
      return rule;
    }
    function makeDecls(text, sheet, parent) {
      var rule = newRule(CSSNestedDeclarations);
      hidden(rule, '_kind', 'nested-declarations');
      hidden(rule, '_sheet', sheet);
      hidden(rule, '_parent', parent);
      hidden(rule, '_commit', commit);
      hidden(rule, '_text', serialize);
      hidden(rule, '_prelude', '');
      scratchStyle(rule, text);
      return rule;
    }
    // A keyframe's declarations without the !important ones, which a keyframe ignores (CSS Animations); the text as it is when it has none.
    function keyframeText(text) {
      var list = rawDecls(text);
      if (!list.some(function (d) { return d[2]; })) return text;
      return rawText(list.filter(function (d) { return !d[2]; }));
    }
    function makeKeyframe(src, sheet, parent) {
      var r = parseRule(src), rule = newRule(CSSKeyframeRule), offsets = keyList(r.prelude);
      if (offsets === null) return null;
      hidden(rule, '_kind', 'keyframe');
      hidden(rule, '_sheet', sheet);
      hidden(rule, '_parent', parent);
      hidden(rule, '_commit', commit);
      hidden(rule, '_text', serialize);
      hidden(rule, '_prelude', offsets);
      scratchStyle(rule, r.body === null ? '' : keyframeText(r.body));
      return rule;
    }

    // --- Serialization
    function declsText(rule) { return rule._declText !== undefined ? scratchOf(rule).style.cssText : ''; }
    function serialize() {
      var rule = this, kind = rule._kind, head, parts, i, inner, ct;
      switch (kind) {
        case 'nested-declarations': return declsText(rule);
        case 'style':
          if (rule._children.length > 0) {
            inner = '';
            if (declsText(rule) !== '') inner += '  ' + declsText(rule) + '\n';
            for (i = 0; i < rule._children.length; i++) {
              ct = rule._children[i].cssText;
              if (ct !== '') inner += '  ' + ct + '\n';
            }
            return rule._prelude + ' {\n' + inner + '}';
          }
          return rule._prelude + ' { ' + (declsText(rule) !== '' ? declsText(rule) + ' ' : '') + '}';
        case 'keyframe': return rule._prelude + ' { ' + (declsText(rule) !== '' ? declsText(rule) + ' ' : '') + '}';
        case 'position-try': return '@position-try ' + rule._prelude + ' { ' + (rule._tryDecls.cssText !== '' ? rule._tryDecls.cssText + ' ' : '') + '}';
        case 'page':
          parts = [];
          inner = pageCssText(rule);
          if (inner !== '') ARR_PUSH(parts, inner);
          for (i = 0; i < rule._children.length; i++) ARR_PUSH(parts, rule._children[i].cssText);
          inner = parts.join(' ');
          return '@page' + (rule._prelude ? ' ' + rule._prelude : '') + ' { ' + (inner !== '' ? inner + ' ' : '') + '}';
        case 'property':
          if (rule._prop) {
            return '@property ' + serializeCssIdent(rule._prop[0]) + ' { syntax: ' + serializeCssString(rule._prop[1]) + '; inherits: ' + (rule._prop[2] ? 'true' : 'false') + ';' + (rule._prop[3] !== null ? ' initial-value: ' + rule._prop[3] + ';' : '') + ' }';
          }
          return '@' + kind + (rule._prelude ? ' ' + rule._prelude : '') + ' { }';
        case 'view-transition': return viewTransitionText(viewTransitionDataOf(rule));
        case 'font-palette-values': case 'font-feature-values': return fontRuleText(rule);
        case 'font-face': case 'counter-style':
          return '@' + kind + (rule._prelude ? ' ' + rule._prelude : '') + ' { ' + (rule._rawList.length ? rawText(rule._rawList) + ' ' : '') + '}';
        case 'layer':
          if (rule._children === undefined) return '@layer ' + rule._prelude.split(',').map(trim).join(', ') + ';';
          // fall through
        case 'media': case 'supports': case 'container': case 'scope': case 'starting-style': case 'keyframes': case '-webkit-keyframes':
          head = '@' + kind;
          if (kind === 'media' || kind === 'container') {
            var queries = kind === 'media' ? rule.media.mediaText : rule.conditionText;
            if (queries !== '') head += ' ' + (closedMedia(queries) || 'not all');
          } else if (kind === 'scope') {
            head += (rule._scope[0] !== null ? ' (' + rule._scope[0] + ')' : '') + (rule._scope[1] !== null ? ' to (' + rule._scope[1] + ')' : '');
          } else if (kind === 'keyframes' || kind === '-webkit-keyframes') {
            head += ' ' + serializeCssIdent(rule._prelude);
          } else if (rule._prelude !== '') {
            head += ' ' + rule._prelude;
          }
          inner = '';
          for (i = 0; i < rule._children.length; i++) {
            ct = rule._children[i].cssText;
            if (ct !== '') inner += '  ' + ct + '\n';
          }
          // An @keyframes rule has a space before its line break.
          return head + (kind === 'keyframes' || kind === '-webkit-keyframes' ? ' { \n' : ' {\n') + inner + '}';
        case 'import': return importText(importParts(rule._prelude), rule.media.mediaText);
        case 'namespace':
          parts = namespaceParts(rule._prelude);
          if (parts === null) return rule._src;
          return '@namespace ' + (parts.prefix !== '' ? serializeCssIdent(parts.prefix) + ' ' : '') + 'url(' + serializeCssString(parts.uri) + ');';
        default:
          if (MARGIN_AT[kind]) return '@' + kind + ' { ' + (declsText(rule) !== '' ? declsText(rule) + ' ' : '') + '}';
          return rule._src;
      }
    }
    // Writes a changed rule back to the sheet; true when the engine accepted the text.
    function commit() {
      var top = this, map, idx, id;
      while (top._parent) top = top._parent;
      if (!top._sheet || top._id === undefined) return true;
      idx = indexOf(top._sheet, top._id);
      if (idx < 0) return true;
      try {
        id = native.ruleReplace(top._sheet, idx, top.cssText);
      } catch (e) {
        return false;
      }
      map = sheetMap(top._sheet);
      MAP_DELETE(map, top._id);
      top._id = id;
      MAP_SET(map, id, top);
      return true;
    }

    // --- The sheet's list
    var sheets = new WeakMap();
    function sheetMap(sheet) { var m = WEAK_MAP_GET(sheets, sheet); if (!m) { m = new SAFE_MAP(); WEAK_MAP_SET(sheets, sheet, m); } return m; }
    function lengthOf(sheet) { return REFLECT_APPLY(nativeRules.get, sheet, []).length; }
    function parseInfo(info) {
      var a = info.indexOf(' '), b = info.indexOf(' ', a + 1);
      return { id: +info.slice(0, a), type: +info.slice(a + 1, b), src: info.slice(b + 1) };
    }
    function indexOf(sheet, id) {
      var n = lengthOf(sheet), i, info;
      for (i = 0; i < n; i++) {
        info = native.ruleInfo(sheet, i);
        if (info !== undefined && parseInt(info, 10) === id) return i;
      }
      return -1;
    }
    function ruleAt(sheet, i) {
      var info = native.ruleInfo(sheet, i), p, map, rule;
      if (info === undefined) return undefined;
      p = parseInfo(info);
      map = sheetMap(sheet);
      rule = map.get(p.id);
      if (!rule) {
        rule = makeRule(p.src, sheet, null);
        hidden(rule, '_id', p.id);
        map.set(p.id, rule);
      }
      return rule;
    }
    var lists = new WeakMap();
    function sheetList(sheet) {
      var l = lists.get(sheet);
      if (!l) {
        l = makeList(function () { return lengthOf(sheet); }, function (i) { return ruleAt(sheet, i); });
        lists.set(sheet, l);
      }
      return l;
    }
    OBJECT_DEFINE_PROPERTY(SheetProto, 'cssRules', { get: function () { REFLECT_APPLY(nativeRules.get, this, []); return sheetList(this); }, enumerable: true, configurable: true });
    // The @import rule of a sheet rule.styleSheet gave, null for any other.
    var nativeOwnerRule = Object.getOwnPropertyDescriptor(SheetProto, 'ownerRule');
    OBJECT_DEFINE_PROPERTY(SheetProto, 'ownerRule', {
      get: function () { REFLECT_APPLY(nativeOwnerRule.get, this, []); return WEAK_MAP_GET(importRules, this) || null; },
      enumerable: true, configurable: true
    });
    OBJECT_DEFINE_PROPERTY(SheetProto, 'rules', {
      get: function () {
        try { REFLECT_APPLY(nativeRules.get, this, []); } catch (e) {
          if (e && e.name === 'SecurityError') throw new DOMException("Failed to read the 'rules' property from 'CSSStyleSheet': Cannot access rules", 'SecurityError');
          throw e;
        }
        return sheetList(this);
      },
      enumerable: true, configurable: true
    });
    // A rule that cannot be one is refused here (the engine's list keeps what it can parse).
    SheetProto.insertRule = function insertRule(rule, index = undefined) {
      var text = String(rule);
      var r = parseRule(text);
      if (WEAK_MAP_GET(constructedHolders, this) !== undefined && (r.at === 'import' || /^\s*@import\b/i.test(withoutComments(text))))
        throw new DOMException("Failed to execute 'insertRule' on 'CSSStyleSheet': @import rules are not allowed in constructed stylesheets.", 'SyntaxError');
      if (r.at === 'position-try' && !/^--[^\s,{}]+$/.test(r.prelude)) throw new DOMException('The input is not one supported CSS rule.', 'SyntaxError');
      return arguments.length > 1 ? REFLECT_APPLY(nativeInsert, this, [rule, index]) : REFLECT_APPLY(nativeInsert, this, [rule]);
    };
    def(SheetProto, 'insertRule', SheetProto.insertRule);
    // The object of a rule taken out, when a script has it, learns that it is in no sheet.
    var nativeDelete = SheetProto.deleteRule;
    var sheetDeleteRule = function deleteRule(index) {
      var map = sheets.get(this), info, id, rule;
      if (map && map.size > 0 && arguments.length > 0) {
        index = index >>> 0;
        info = index < lengthOf(this) ? native.ruleInfo(this, index) : undefined;
        if (info !== undefined) { id = parseInt(info, 10); rule = map.get(id); }
      }
      REFLECT_APPLY(nativeDelete, this, arguments.length > 0 ? [index] : []);
      if (rule) { hidden(rule, '_gone', true); map.delete(id); }
    };
    SheetProto.deleteRule = sheetDeleteRule;
    def(SheetProto, 'deleteRule', SheetProto.deleteRule);
    SheetProto.removeRule = function removeRule(index = 0) {
      REFLECT_APPLY(sheetDeleteRule, this, [arguments.length > 0 && index !== undefined ? index >>> 0 : 0]);
    };
    def(SheetProto, 'removeRule', SheetProto.removeRule);
    SheetProto.addRule = function addRule(selector = 'undefined', style = 'undefined', index = undefined) {
      var sel = arguments.length > 0 && selector !== undefined ? SAFE_STRING(selector) : 'undefined';
      var body = arguments.length > 1 && style !== undefined ? SAFE_STRING(style) : 'undefined';
      var pos = arguments.length > 2 && index !== undefined ? index >>> 0 : lengthOf(this);
      REFLECT_APPLY(SheetProto.insertRule, this, [sel + ' { ' + body + ' }', pos]);
      return -1;
    };
    def(SheetProto, 'addRule', SheetProto.addRule);

    [['CSSRule', CSSRule], ['CSSGroupingRule', CSSGroupingRule], ['CSSConditionRule', CSSConditionRule], ['CSSStyleRule', CSSStyleRule],
      ['CSSNestedDeclarations', CSSNestedDeclarations], ['CSSMediaRule', CSSMediaRule], ['CSSSupportsRule', CSSSupportsRule],
      ['CSSContainerRule', CSSContainerRule], ['CSSScopeRule', CSSScopeRule], ['CSSLayerBlockRule', CSSLayerBlockRule],
      ['CSSLayerStatementRule', CSSLayerStatementRule], ['CSSStartingStyleRule', CSSStartingStyleRule], ['CSSFontFaceRule', CSSFontFaceRule],
      ['CSSPropertyRule', CSSPropertyRule], ['CSSCounterStyleRule', CSSCounterStyleRule], ['CSSPageRule', CSSPageRule], ['CSSMarginRule', CSSMarginRule],
      ['CSSNamespaceRule', CSSNamespaceRule], ['CSSImportRule', CSSImportRule], ['CSSKeyframesRule', CSSKeyframesRule],
      ['CSSKeyframeRule', CSSKeyframeRule], ['CSSViewTransitionRule', CSSViewTransitionRule],
      ['CSSPositionTryRule', CSSPositionTryRule], ['CSSPositionTryDescriptors', CSSPositionTryDescriptors]].forEach(function (p) { def(g, p[0], p[1]); });
  })();

  // StyleSheet.media: a MediaList of the sheet's media text (native.sheetMedia, native.sheetMediaSet).
  (function () {
    var SS = g.StyleSheet, lists = new WeakMap(), sources = new WeakMap(), ML;
    if (typeof SS !== 'function' || !SS.prototype || !native.sheetMedia) return;
    // The queries of a list's text, each as CSSOM serializes it (the engine reads them).
    function items(t) { return native.mediaQueries(String(t)); }
    ML = function MediaList() { throw new TypeError('Illegal constructor'); };
    var P = ML.prototype;
    function sourceOf(l) { var s = sources.get(l); if (!s) throw new TypeError('Illegal invocation'); return s; }
    function text(l) { return items(sourceOf(l).read()).join(', '); }
    OBJECT_DEFINE_PROPERTY(P, 'mediaText', { get: function () { return text(this); }, set: function (v) { sourceOf(this).write(v === null ? '' : String(v)); }, enumerable: true, configurable: true });
    OBJECT_DEFINE_PROPERTY(P, 'length', { get: function () { return items(sourceOf(this).read()).length; }, enumerable: true, configurable: true });
    def(P, 'item', function item(i) { var l = items(sourceOf(this).read()); i = i >>> 0; return i < l.length ? l[i] : null; });
    // A medium is one query; a text of none or of several is not one.
    def(P, 'appendMedium', function appendMedium(m) { var s = sourceOf(this), l = items(s.read()), q = items(String(m)); if (q.length !== 1 || l.indexOf(q[0]) >= 0) return; l.push(q[0]); s.write(l.join(', ')); });
    def(P, 'deleteMedium', function deleteMedium(m) { var s = sourceOf(this), l = items(s.read()), q = items(String(m)), i = q.length === 1 ? l.indexOf(q[0]) : -1; if (i < 0) throw new DOMException("Failed to execute 'deleteMedium' on 'MediaList': Failed to delete '" + String(m) + "'.", 'NotFoundError'); l.splice(i, 1); s.write(l.join(', ')); });
    def(P, 'toString', function toString() { return text(this); });
    OBJECT_DEFINE_PROPERTY(P, Symbol.toStringTag, { value: 'MediaList', configurable: true });
    def(g, 'MediaList', ML);
    mediaListOf = function (owner, read, write) {
      var l = lists.get(owner);
      if (l) return l;
      // The queries are the list's indexed properties.
      function isIndex(k) { return typeof k === 'string' && /^(0|[1-9][0-9]*)$/.test(k); }
      l = new SAFE_PROXY(OBJECT_CREATE(P), {
        __proto__: null,
        get: function (t, k, r) { if (isIndex(k)) { var a = items(read()); return +k < a.length ? a[+k] : undefined; } return REFLECT_GET(t, k, l); },
        has: function (t, k) { return isIndex(k) ? +k < items(read()).length : REFLECT_HAS(t, k); },
        getOwnPropertyDescriptor: function (t, k) {
          if (isIndex(k)) {
            var a = items(read());
            if (+k < a.length) return { __proto__: null, value: a[+k], writable: false, enumerable: true, configurable: true };
          }
          return REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(t, k);
        },
        ownKeys: function (t) {
          var keys = [], i, n = items(read()).length;
          for (i = 0; i < n; i++) keys.push(String(i));
          return keys.concat(REFLECT_OWN_KEYS(t));
        },
        set: function (t, k, v, r) { return isIndex(k) ? false : REFLECT_SET(t, k, v, r); }
      });
      sources.set(l, { read: read, write: write });
      lists.set(owner, l);
      return l;
    };
    OBJECT_DEFINE_PROPERTY(SS.prototype, 'media', {
      get: function () {
        var sheet = this, rule;
        native.sheetMedia(sheet);
        // An @import's sheet has its rule's media list.
        rule = WEAK_MAP_GET(importRules, sheet);
        if (rule) return rule.media;
        return mediaListOf(sheet, function () { return native.sheetMedia(sheet); }, function (v) { native.sheetMediaSet(sheet, v); });
      },
      set: function (v) { this.media.mediaText = v; },
      enumerable: true, configurable: true
    });
  })();

  // HTMLLinkElement.disabled reflects the disabled attribute (a disabled link names no sheet).
  if (typeof g.HTMLLinkElement === 'function' && !Object.getOwnPropertyDescriptor(g.HTMLLinkElement.prototype, 'disabled')) {
    OBJECT_DEFINE_PROPERTY(g.HTMLLinkElement.prototype, 'disabled', {
      get: function () { return this.hasAttribute('disabled'); },
      set: function (v) { if (v) this.setAttribute('disabled', ''); else this.removeAttribute('disabled'); },
      configurable: true, enumerable: true
    });
  }
  // HTMLStyleElement.media, HTMLLinkElement.media and SVGStyleElement.media reflect the media attribute (which sheets the page uses depends on it).
  ['HTMLStyleElement', 'HTMLLinkElement', 'SVGStyleElement'].forEach(function (name) {
    var C = g[name];
    if (typeof C !== 'function' || !C.prototype || Object.getOwnPropertyDescriptor(C.prototype, 'media')) return;
    OBJECT_DEFINE_PROPERTY(C.prototype, 'media', {
      get: function () { var v = this.getAttribute('media'); return v === null ? '' : v; },
      set: function (v) { this.setAttribute('media', String(v)); },
      configurable: true, enumerable: true
    });
  });
  // HTMLStyleElement and SVGStyleElement: type reflects the type attribute, and disabled is the disabled flag of the element's sheet (false, and not settable, without one).
  ['HTMLStyleElement', 'SVGStyleElement'].forEach(function (name) {
    var C = g[name], d, sheetGet;
    if (typeof C !== 'function' || !C.prototype) return;
    d = Object.getOwnPropertyDescriptor(C.prototype, 'sheet');
    sheetGet = d && d.get;
    if (!Object.getOwnPropertyDescriptor(C.prototype, 'type')) {
      OBJECT_DEFINE_PROPERTY(C.prototype, 'type', {
        get: function () { var v = this.getAttribute('type'); return v === null ? '' : v; },
        set: function (v) { this.setAttribute('type', String(v)); },
        configurable: true, enumerable: true
      });
    }
    if (name === 'SVGStyleElement' && !Object.getOwnPropertyDescriptor(C.prototype, 'title')) {
      OBJECT_DEFINE_PROPERTY(C.prototype, 'title', {
        get: function () { var v = this.getAttribute('title'); return v === null ? '' : v; },
        set: function (v) { this.setAttribute('title', String(v)); },
        configurable: true, enumerable: true
      });
    }
    if (typeof sheetGet !== 'function' || Object.getOwnPropertyDescriptor(C.prototype, 'disabled')) return;
    OBJECT_DEFINE_PROPERTY(C.prototype, 'disabled', {
      get: function () { var s = REFLECT_APPLY(sheetGet, this, []); return s ? s.disabled : false; },
      set: function (v) { var s = REFLECT_APPLY(sheetGet, this, []); if (s) s.disabled = !!v; },
      configurable: true, enumerable: true
    });
  });

  // Constructed style sheets: new CSSStyleSheet() makes a detached style element's sheet, replaceSync() and replace() give it rules,
  // and a document's or shadow root's adoptedStyleSheets hands the sheets' holders to the engine (native.sheetAdopt).
  (function () {
    var NativeSheet = g.CSSStyleSheet, proto, C;
    if (typeof NativeSheet !== 'function' || !NativeSheet.prototype || !native.sheetMark) return;
    proto = NativeSheet.prototype;
    C = function CSSStyleSheet(options = undefined) {
      var el, sheet;
      if (!new.target) throw new TypeError("Failed to construct 'CSSStyleSheet': Please use the 'new' operator, this DOM object constructor cannot be called as a function.");
      el = document.createElement('style');
      native.sheetMark(el);
      if (options && typeof options === 'object' && options.media !== undefined) el.setAttribute('media', String(options.media));
      sheet = el.sheet;
      WEAK_MAP_SET(constructedHolders, sheet, el);
      if (options && typeof options === 'object' && options.disabled) sheet.disabled = true;
      return sheet;
    };
    // It inherits from StyleSheet as the constructor it replaces does.
    OBJECT_SET_PROTOTYPE_OF(C, REFLECT_GET_PROTOTYPE_OF(NativeSheet));
    OBJECT_DEFINE_PROPERTY(C, 'prototype', { value: proto, writable: false, enumerable: false, configurable: false });
    OBJECT_DEFINE_PROPERTY(proto, 'constructor', { value: C, writable: true, configurable: true, enumerable: false });
    def(g, 'CSSStyleSheet', C);
    function replaceSync(text) {
      var tmp, ts, n, i, info, a, b;
      if (WEAK_MAP_GET(constructedHolders, this) === undefined) throw new DOMException('Can only call replaceSync on constructed stylesheets', 'NotAllowedError');
      while (this.cssRules.length > 0) this.deleteRule(0);
      tmp = document.createElement('style');
      native.sheetMark(tmp);
      tmp.textContent = String(text).replace(/@import\s[^;]*;?/g, '');
      ts = tmp.sheet;
      n = ts.cssRules.length;
      for (i = 0; i < n; i++) {
        info = native.ruleInfo(ts, i);
        if (info === undefined) continue;
        a = info.indexOf(' ');
        b = info.indexOf(' ', a + 1);
        try { this.insertRule(info.slice(b + 1), this.cssRules.length); } catch (e) { /* a rule the engine cannot keep */ }
      }
    }
    def(proto, 'replaceSync', replaceSync);
    def(proto, 'replace', function replace(text) {
      var self = this;
      return new SAFE_PROMISE(function (resolve, reject) {
        try { REFLECT_APPLY(replaceSync, self, [text]); resolve(self); } catch (e) { reject(e); }
      });
    });
    // Only a sheet can be adopted (any other value throws error), and only one a script constructed for the root's document.
    function checkAdoptable(root, sheet, error) {
      var el = sheet && typeof sheet === 'object' ? WEAK_MAP_GET(constructedHolders, sheet) : undefined;
      if (el && el.ownerDocument === (root.nodeType === 9 ? root : root.ownerDocument)) return;
      if (!el) { try { native.ruleInfo(sheet, 0); } catch (e) { if (e instanceof TypeError) throw new TypeError(error); } }
      throw new DOMException(el ? 'a constructed style sheet can be adopted only by the document it was made in' : 'only a style sheet made with new CSSStyleSheet() can be adopted', 'NotAllowedError');
    }
    // Writes an element directly as an own data property so Array.prototype indexed setters are never invoked.
    function defineElem(t, idx, val) {
      OBJECT_DEFINE_PROPERTY(t, String(idx), { __proto__: null, value: val, writable: true, enumerable: true, configurable: true });
    }
    function adopt(root, list) {
      var args = [], i;
      defineElem(args, 0, root);
      for (i = 0; i < list.length; i++) defineElem(args, i + 1, WEAK_MAP_GET(constructedHolders, list[i]));
      REFLECT_APPLY(native.sheetAdopt, null, args);
    }
    // Synchronizes a backing array when native cross-document adoption cleared the shadow root's adopted sheets.
    function syncAdopted(root, list) {
      if (list.length > 0 && native.sheetAdoptedCount && native.sheetAdoptedCount(root) === 0) list.length = 0;
    }
    function isArrayIndex(k) { return typeof k === 'string' && REGEXP_TEST(/^(0|[1-9][0-9]*)$/, k) && Number(k) < 0xffffffff; }
    // Converts a length value to a uint32 array length, throwing RangeError when out of range.
    function toArrayLength(v) {
      var num = Number(v), u32 = num >>> 0;
      if (u32 !== num) throw new RangeError('Invalid array length');
      return u32;
    }
    function adoptedAccessor(P, isShadow) {
      var store = new WeakMap(), views = new WeakMap();
      if (!P || Object.getOwnPropertyDescriptor(P, 'adoptedStyleSheets')) return;
      OBJECT_DEFINE_PROPERTY(P, 'adoptedStyleSheets', { __proto__: null,
        get: function () {
          var root = this, view = views.get(root), list;
          if (view) {
            if (isShadow) syncAdopted(root, store.get(root));
            return view;
          }
          list = [];
          store.set(root, list);
          view = new SAFE_PROXY(list, {
            __proto__: null,
            get: function (t, k, r) { if (isShadow) syncAdopted(root, t); return REFLECT_GET(t, k, r); },
            has: function (t, k) { if (isShadow) syncAdopted(root, t); return REFLECT_HAS(t, k); },
            getOwnPropertyDescriptor: function (t, k) { if (isShadow) syncAdopted(root, t); return REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(t, k); },
            ownKeys: function (t) { if (isShadow) syncAdopted(root, t); return REFLECT_OWN_KEYS(t); },
            set: function (t, k, v, r) {
              var nextLen, idx;
              if (isShadow) syncAdopted(root, t);
              if (k === 'length') {
                nextLen = toArrayLength(v);
                if (nextLen > t.length) return false;
                t.length = nextLen;
                adopt(root, t);
                return true;
              }
              if (isArrayIndex(k)) {
                idx = Number(k);
                if (idx > t.length) return false;
                checkAdoptable(root, v, "Failed to set an indexed property on 'ObservableArray': The provided value is not of type 'CSSStyleSheet'.");
                defineElem(t, k, v);
                adopt(root, t);
                return true;
              }
              return REFLECT_SET(t, k, v, r);
            },
            defineProperty: function (t, k, desc) {
              var nextLen, idx;
              if (isShadow) syncAdopted(root, t);
              if (k === 'length') {
                if (OBJECT_HAS_OWN(desc, 'get') || OBJECT_HAS_OWN(desc, 'set')) return false;
                if ((OBJECT_HAS_OWN(desc, 'configurable') && desc.configurable) ||
                    (OBJECT_HAS_OWN(desc, 'enumerable') && desc.enumerable) ||
                    (OBJECT_HAS_OWN(desc, 'writable') && !desc.writable))
                  return false;
                if (OBJECT_HAS_OWN(desc, 'value')) {
                  nextLen = toArrayLength(desc.value);
                  if (nextLen > t.length) return false;
                  t.length = nextLen;
                  adopt(root, t);
                }
                return true;
              }
              if (isArrayIndex(k)) {
                idx = Number(k);
                if (idx > t.length) return false;
                if (OBJECT_HAS_OWN(desc, 'get') || OBJECT_HAS_OWN(desc, 'set')) return false;
                if ((OBJECT_HAS_OWN(desc, 'configurable') && !desc.configurable) ||
                    (OBJECT_HAS_OWN(desc, 'enumerable') && !desc.enumerable) ||
                    (OBJECT_HAS_OWN(desc, 'writable') && !desc.writable))
                  return false;
                if (!OBJECT_HAS_OWN(desc, 'value')) return idx < t.length;
                checkAdoptable(root, desc.value, "Failed to set an indexed property on 'ObservableArray': The provided value is not of type 'CSSStyleSheet'.");
                defineElem(t, k, desc.value);
                adopt(root, t);
                return true;
              }
              return REFLECT_DEFINE_PROPERTY(t, k, desc);
            },
            preventExtensions: function () { return false; },
            deleteProperty: function (t, k) {
              var idx;
              if (isShadow) syncAdopted(root, t);
              if (isArrayIndex(k)) {
                idx = Number(k);
                if (t.length === 0 || idx !== t.length - 1) return false;
                t.length = idx;
                adopt(root, t);
                return true;
              }
              return REFLECT_DELETE_PROPERTY(t, k);
            }
          });
          views.set(root, view);
          return view;
        },
        set: function (v) {
          var root = this, given = [], list = [], i, item, refused = null, view = this.adoptedStyleSheets, backing;
          for (item of v) defineElem(given, given.length, item);
          // Any value that is not a sheet leaves the list as it was; one the document cannot adopt ends the new list.
          for (i = 0; i < given.length; i++) {
            try { checkAdoptable(root, given[i], "Failed to set the 'adoptedStyleSheets' property: Failed to convert value to 'CSSStyleSheet'."); }
            catch (e) { if (e instanceof TypeError) throw e; refused = refused || e; }
            if (!refused) defineElem(list, list.length, given[i]);
          }
          backing = store.get(root);
          backing.length = 0;
          for (i = 0; i < list.length; i++) defineElem(backing, i, list[i]);
          adopt(root, backing);
          if (refused) throw refused;
        },
        configurable: true, enumerable: true
      });
    }
    adoptedAccessor(g.Document && g.Document.prototype, false);
    adoptedAccessor(g.ShadowRoot && g.ShadowRoot.prototype, true);
  })();
  // The CSSOM rule interfaces scripts test with instanceof (a rule is told by what it has, as the engine's rules have no class of their own).
  [['CSSRule', function (x) { return !!x && typeof x === 'object' && typeof x.cssText === 'string'; }],
   ['CSSStyleRule', function (x) { return !!x && typeof x.selectorText === 'string'; }],
   ['CSSMediaRule', function (x) { return !!x && typeof x.media === 'object' && !!x.cssRules; }],
   ['CSSImportRule', function (x) { return !!x && typeof x.href === 'string' && !!x.styleSheet; }],
   ['CSSFontFaceRule', function (x) { return !!x && x.type === 5; }],
   ['CSSKeyframesRule', function (x) { return !!x && x.type === 7; }]].forEach(function (p) {
    if (g[p[0]]) return;
    var C = function () { throw new TypeError('Illegal constructor'); };
    OBJECT_DEFINE_PROPERTY(C, 'name', { value: p[0] });
    OBJECT_DEFINE_PROPERTY(C, Symbol.hasInstance, { value: p[1] });
    def(g, p[0], C);
  });
