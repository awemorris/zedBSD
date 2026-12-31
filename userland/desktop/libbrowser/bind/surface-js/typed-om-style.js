// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The values of CSS Typed OM that are not numbers: CSSKeywordValue, CSSVariableReferenceValue and
  // CSSUnparsedValue, and their texts (CSSImageValue has no members here; its text is the core's).  It builds on the
  // functions the group "typed-om" keeps in internals, which hold the records; this group keeps no state.  Like that
  // group, it names no global and calls no method of a built-in prototype.
  var core = host.internals('typed-om');
  var rec = core.rec;
  var need = core.need;
  var make = core.make;
  var blank = core.blank;
  var attach = core.attach;
  var indexed = core.indexed;
  var handlerOf = core.handlerOf;
  var sequence = core.sequence;
  var prefix = core.prefix;
  var refuse = core.refuse;
  var count = core.count;
  var ident = host.ident;
  var tokens = host.tokens;
  var TypeError = host.TypeError;

  // The kinds of records it makes, with the values the group "typed-om" gives them.
  var KEYWORD = 512;
  var VARIABLE = 1024;
  var UNPARSED = 2048;

  // The kinds of a token, as host.tokens numbers them.
  var OTHER = 0;
  var IDENT = 1;
  var FUNCTION = 2;
  var NUMBER = 3;
  var PERCENTAGE = 4;
  var DIMENSION = 5;
  var OPEN_PAREN = 9;
  var DELIM = 10;
  var URL = 12;

  // What a token is as the one on the left of the next, when some next one would join with it.
  var AFTER_IDENT = 1;
  var AFTER_UNIT = 2;
  var AFTER_NUMBER = 3;
  var AFTER_AT = 4;
  var AFTER_SIGN = 5;
  var AFTER_SLASH = 6;

  // The class of a token as the one on the left: 0 when nothing joins with it.
  function leftOf(kind, source) {
    if (kind === IDENT) return AFTER_IDENT;
    if (kind === NUMBER) return AFTER_NUMBER;
    if (kind === DIMENSION) return AFTER_UNIT;
    if (kind === OTHER && (source[0] === '@' || source[0] === '#')) return AFTER_UNIT;
    if (kind !== DELIM) return 0;
    if (source === '#' || source === '-') return AFTER_UNIT;
    if (source === '@') return AFTER_AT;
    if (source === '.' || source === '+') return AFTER_SIGN;
    return source === '/' ? AFTER_SLASH : 0;
  }

  // Whether the token on the right would read back as part of the one on the left, so a comment goes between them.
  function joins(left, kind, source) {
    var name = kind === IDENT || kind === FUNCTION || kind === URL;
    var number = kind === NUMBER || kind === PERCENTAGE || kind === DIMENSION;
    var cdc = kind === OTHER && source === '-->';
    var minus = kind === DELIM && source === '-';
    if (left === AFTER_IDENT) return name || minus || number || cdc || kind === OPEN_PAREN;
    if (left === AFTER_UNIT) return name || minus || number || cdc;
    if (left === AFTER_NUMBER) return name || number || cdc || (kind === DELIM && source === '%');
    if (left === AFTER_AT) return name || minus || cdc;
    if (left === AFTER_SIGN) return number;
    return left === AFTER_SLASH && kind === DELIM && source === '*';
  }

  // The text of an unparsed value's items: the tokens of the strings and the variable references, with a comment
  // where two would otherwise read as one.  The strings' own comments are not kept.
  function unparsedText(items) {
    var out = '', left = 0, i, j, record, list, fallback;
    for (i = 0; i < items.length; i++) {
      record = rec(items[i]);
      if (record === undefined) {
        list = tokens(items[i]);
        for (j = 0; j < list.length; j += 4) {
          if (joins(left, list[j], list[j + 1])) out = `${out}/**/`;
          out = `${out}${list[j + 1]}`;
          left = leftOf(list[j], list[j + 1]);
        }
      } else {
        if (joins(left, FUNCTION, '')) out = `${out}/**/`;
        fallback = record.fallback === null ? '' : `,${unparsedText(rec(record.fallback).items)}`;
        out = `${out}var(${record.variable}${fallback})`;
        left = 0;
      }
    }
    return out;
  }

  // The text of a keyword or unparsed value.  The text is the same for the style engine as for the page.
  function text(object, exact) {
    var record = rec(object);
    return record.kind === KEYWORD ? ident(record.value) : unparsedText(record.items);
  }

  // Records.
  function keywordRecord(value) {
    return { __proto__: null, kind: KEYWORD, value: value };
  }
  function variableRecord(name, fallback) {
    return { __proto__: null, kind: VARIABLE, variable: name, fallback: fallback };
  }
  function unparsedRecord(items) {
    return { __proto__: null, kind: UNPARSED, items: items };
  }

  // A keyword's string, which is not empty.
  function keywordText(value, lead) {
    var given = `${value}`;
    if (given === '') throw new TypeError(`${lead}CSSKeywordValue does not support empty strings`);
    return given;
  }
  // Refuses a name that is not a custom property's ("--" alone is one).
  function checkName(name, lead) {
    if (name.length < 2 || name[0] !== '-' || name[1] !== '-') throw new TypeError(`${lead}Invalid custom property name`);
  }
  // A fragment of an unparsed value: a variable reference as it is, anything else as its string.
  function fragment(value) {
    var record = rec(value);
    return record !== undefined && record.kind === VARIABLE ? value : `${value}`;
  }
  var handler = handlerOf('CSSUnparsedValue', fragment, null);

  // Makers that check nothing, for the groups that read values from text.
  function keywordValue(value) {
    return make('CSSKeywordValue', keywordRecord(value));
  }
  function variableValue(name, fallback) {
    return make('CSSVariableReferenceValue', variableRecord(name, fallback));
  }
  function unparsedValue(items) {
    return indexed(blank('CSSUnparsedValue'), unparsedRecord(items), handler);
  }

  return {
    __proto__: null,
    // What the groups built on these values use.
    internals: { __proto__: null, text: text, keyword: keywordValue, unparsed: unparsedValue, variable: variableValue },
    CSSKeywordValue: {
      __proto__: null,
      construct: function (object, value) {
        if (arguments.length < 2) refuse(null, 'CSSKeywordValue', count(1, 0));
        attach(object, keywordRecord(keywordText(value, prefix(null, 'CSSKeywordValue'))));
      },
      get_value: function (receiver) {
        return need(receiver, KEYWORD).value;
      },
      set_value: function (receiver, value) {
        var record = need(receiver, KEYWORD);
        record.value = keywordText(value, "Failed to set the 'value' property on 'CSSKeywordValue': ");
        record.exactName = null;
      }
    },
    CSSVariableReferenceValue: {
      __proto__: null,
      construct: function (object, variable, fallback) {
        if (arguments.length < 2) refuse(null, 'CSSVariableReferenceValue', count(1, 0));
        var name = `${variable}`, chosen = null, record;
        if (fallback !== undefined && fallback !== null) {
          record = rec(fallback);
          if (record === undefined || record.kind !== UNPARSED)
            refuse(null, 'CSSVariableReferenceValue', "parameter 2 is not of type 'CSSUnparsedValue'.");
          chosen = fallback;
        }
        checkName(name, prefix(null, 'CSSVariableReferenceValue'));
        attach(object, variableRecord(name, chosen));
      },
      get_variable: function (receiver) {
        return need(receiver, VARIABLE).variable;
      },
      set_variable: function (receiver, value) {
        var record = need(receiver, VARIABLE), name = `${value}`;
        checkName(name, "Failed to set the 'variable' property on 'CSSVariableReferenceValue': ");
        record.variable = name;
      },
      get_fallback: function (receiver) {
        return need(receiver, VARIABLE).fallback;
      }
    },
    CSSUnparsedValue: {
      __proto__: null,
      construct: function (object, members) {
        if (arguments.length < 2) refuse(null, 'CSSUnparsedValue', count(1, 0));
        return indexed(object, unparsedRecord(sequence(members, 'CSSUnparsedValue', fragment)), handler);
      },
      get_length: function (receiver) {
        return need(receiver, UNPARSED).items.length;
      }
    }
  };
})
