// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of URLPattern (the URL Pattern Standard): one object of functions by interface and member,
  // each taking the receiver first.  The functions are named after the standard's algorithms.  A URLPattern's eight
  // components are kept in a record in a WeakMap, which the page never sees.  The source names no global (the page
  // may have replaced them) and calls no method of a built-in prototype (the page may have changed them): the URL
  // parser, the regular expressions and the readings of strings come in with host.  Lists are objects without a
  // prototype, so that no setter a page put on Array.prototype is reached.
  var call = host.call;
  var create = host.create;
  var define = host.defineProperty;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var parse = host.parse;
  var makeRegExp = host.regexp;
  var match = host.match;
  var slice = host.slice;
  var codePoint = host.codePoint;
  var nameCode = host.nameCode;
  var lower = host.lower;
  var records = host.registry(new host.WeakMap());

  // The components of a pattern, in the standard's order.
  var COMPONENTS = { __proto__: null, length: 8, 0: 'protocol', 1: 'username', 2: 'password', 3: 'hostname', 4: 'port',
    5: 'pathname', 6: 'search', 7: 'hash' };

  // The members of a URLPatternInit, in the order WebIDL reads them.
  var MEMBERS = { __proto__: null, length: 9, 0: 'baseURL', 1: 'hash', 2: 'hostname', 3: 'password', 4: 'pathname',
    5: 'port', 6: 'protocol', 7: 'search', 8: 'username' };

  // The places of the parts of host.parse's answer.
  var PART_HREF = 0;
  var PART_PROTOCOL = 2;
  var PART_USERNAME = 3;
  var PART_PASSWORD = 4;
  var PART_HOSTNAME = 6;
  var PART_PORT = 7;
  var PART_PATHNAME = 8;
  var PART_SEARCH = 9;
  var PART_HASH = 10;

  // The special schemes and their default ports (file has none).
  var SPECIAL_SCHEMES = { __proto__: null, length: 6, 0: 'http', 1: 'https', 2: 'ws', 3: 'wss', 4: 'ftp', 5: 'file' };
  var DEFAULT_PORTS = { __proto__: null, ftp: '21', file: '', http: '80', https: '443', ws: '80', wss: '443' };

  var DEFAULT_OPTIONS = { __proto__: null, delimiter: '', prefix: '', ignoreCase: false };
  var HOSTNAME_OPTIONS = { __proto__: null, delimiter: '.', prefix: '', ignoreCase: false };
  var PATHNAME_OPTIONS = { __proto__: null, delimiter: '/', prefix: '/', ignoreCase: false };
  var FULL_WILDCARD = '.*';

  // ---- Lists, errors and strings.

  function list() {
    return { __proto__: null, length: 0 };
  }

  function append(items, item) {
    items[items.length] = item;
    items.length++;
  }

  // A failure of the standard's algorithms: what the message says after what it is a failure of.
  function failure(detail) {
    return { __proto__: null, failed: true, detail: detail };
  }

  function isFailure(thrown) {
    return thrown !== null && typeof thrown === 'object' && thrown.failed === true;
  }

  // Adds a data property a page's setters are not asked about.
  function put(object, key, value) {
    define(object, key, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
  }

  function isDigit(unit) {
    return unit >= '0' && unit <= '9';
  }

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  // A value as a USVString: ToString, with a lone surrogate as U+FFFD.  prefix begins the TypeError of a Symbol.
  function usv(value, prefix) {
    var text, unit, out, from, index, next;
    if (typeof value === 'symbol') throw new TypeError(`${prefix}Cannot convert a Symbol value to a string`);
    text = `${value}`;
    out = '';
    from = 0;
    for (index = 0; index < text.length; index++) {
      unit = text[index];
      if (unit < '\uD800' || unit > '\uDFFF') continue;
      next = index + 1 < text.length ? text[index + 1] : '';
      if (unit <= '\uDBFF' && next >= '\uDC00' && next <= '\uDFFF') {
        index++;
        continue;
      }

      out += slice(text, from, index) + '\uFFFD';
      from = index + 1;
    }

    return from === 0 ? text : out + slice(text, from, text.length);
  }

  // The place of a unit in a string from from on, or -1.
  function find(text, unit, from) {
    var index;
    for (index = from; index < text.length; index++) {
      if (text[index] === unit) return index;
    }

    return -1;
  }

  // %XX of each unit of the string that is one of the units of set (all of them are ASCII).
  function percentEncode(text, set) {
    var out, index, unit, hex, code;
    hex = '0123456789ABCDEF';
    out = '';
    for (index = 0; index < text.length; index++) {
      unit = text[index];
      code = unit <= ' ' ? codePoint(text, index) : -1;
      if (code >= 0) out += `%${hex[code >> 4]}${hex[code & 15]}`;
      else if (find(set, unit, 0) >= 0) out += `%${hex[codePoint(unit, 0) >> 4]}${hex[codePoint(unit, 0) & 15]}`;
      else out += unit;
    }

    return out;
  }

  // ---- The tokenizer (strict: it fails; lenient: it gives an invalid-char token).

  function tokenize(input, strict) {
    var tokens, length, index, unit, next;

    function add(type, nextIndex, from, to) {
      append(tokens, { __proto__: null, type: type, index: index, value: slice(input, from, to) });
      index = nextIndex;
    }

    function error(detail, nextIndex, from) {
      if (strict) throw failure(detail);
      add('invalid-char', nextIndex, from, nextIndex);
    }

    tokens = list();
    length = input.length;
    index = 0;
    while (index < length) {
      unit = input[index];
      next = index + (codePoint(input, index) > 0xFFFF ? 2 : 1);
      if (unit === '*') add('asterisk', next, index, next);
      else if (unit === '+' || unit === '?') add('other-modifier', next, index, next);
      else if (unit === '{') add('open', next, index, next);
      else if (unit === '}') add('close', next, index, next);
      else if (unit === '\\') {
        if (index === length - 1) {
          error(`Trailing escape character at index ${index}.`, next, index);
          continue;
        }

        next = index + 1 + (codePoint(input, index + 1) > 0xFFFF ? 2 : 1);
        add('escaped-char', next, index + 1, next);
      } else if (unit === ':') {
        scanName();
      } else if (unit === '(') {
        scanRegExp();
      } else {
        add('char', next, index, next);
      }
    }

    add('end', index, index, index);
    return tokens;

    function scanName() {
      var position, start, code;
      position = index + 1;
      start = position;
      while (position < length) {
        code = codePoint(input, position);
        if (!nameCode(code, position === start)) break;
        position += code > 0xFFFF ? 2 : 1;
      }

      if (position <= start) error(`Missing parameter name at index ${index}.`, start, index);
      else add('name', position, start, position);
    }

    function scanRegExp() {
      var depth, position, start, code, unit, bad, hex;
      depth = 1;
      start = index + 1;
      position = start;
      bad = null;
      while (position < length) {
        unit = input[position];
        code = codePoint(input, position);
        if (code > 0x7F) {
          hex = '0123456789abcdef';
          bad = `Invalid non-ASCII character 0x${hexOf(code, hex)} at index ${position}.`;
          break;
        }

        if (position === start && unit === '?') {
          bad = `Regex cannot start with '?' at index ${position}`;
          break;
        }

        if (unit === '\\') {
          if (position === length - 1) {
            bad = `Trailing escape character at index ${position}.`;
            break;
          }

          code = codePoint(input, position + 1);
          if (code > 0x7F) {
            bad = `Invalid non-ASCII character 0x${hexOf(code, '0123456789abcdef')} at index ${position + 1}.`;
            break;
          }

          position += 2;
          continue;
        }

        if (unit === ')') {
          depth--;
          if (depth === 0) {
            position++;
            break;
          }
        } else if (unit === '(') {
          depth++;
          if (position === length - 1) {
            bad = `Unbalanced regex at index ${index}.`;
            break;
          }

          if (input[position + 1] !== '?') {
            bad = `Unnamed capturing groups are not allowed at index ${position + 1}.`;
            break;
          }
        }

        position++;
      }

      if (bad === null && depth !== 0) bad = `Unbalanced regex at index ${index}.`;
      if (bad === null && position - start - 1 === 0) bad = `Missing regex at index ${index}.`;
      if (bad !== null) error(bad, start, index);
      else add('regexp', position, start, position - 1);
    }
  }

  function hexOf(code, digits) {
    var out;
    out = '';
    do {
      out = digits[code & 15] + out;
      code >>>= 4;
    } while (code !== 0);

    return out;
  }

  // ---- The parser of a pattern string into a list of parts.

  function escapeRegExp(input) {
    var out, index, unit;
    out = '';
    for (index = 0; index < input.length; index++) {
      unit = input[index];
      if (find('.+*?^${}()[]|/\\', unit, 0) >= 0) out += '\\';
      out += unit;
    }

    return out;
  }

  function segmentWildcard(options) {
    return `[^${escapeRegExp(options.delimiter)}]+?`;
  }

  // What the error of a token other than the one needed calls a kind of token.
  function tokenName(type) {
    if (type === 'open') return "'{'";
    if (type === 'close') return "'}'";
    if (type === 'regexp') return 'regex';
    if (type === 'name') return 'name';
    if (type === 'char') return 'char';
    if (type === 'escaped-char') return 'escaped char';
    if (type === 'other-modifier' || type === 'asterisk') return 'modifier';
    if (type === 'end') return 'end of pattern';
    return 'invalid character';
  }

  function parsePatternString(input, options, encode) {
    var tokens, segment, parts, pending, at, nextName;

    function consume(type) {
      var token = tokens[at];
      if (token.type !== type) return null;
      at++;
      return token;
    }

    function consumeModifier() {
      var token = consume('other-modifier');
      return token !== null ? token : consume('asterisk');
    }

    function consumeRegExpOrWildcard(name) {
      var token = consume('regexp');
      if (name === null && token === null) token = consume('asterisk');
      return token;
    }

    function consumeRequired(type, expected) {
      var token, found;
      token = consume(type);
      if (token !== null) return token;
      found = tokens[at];
      throw failure(`Unexpected ${tokenName(found.type)} '${found.value}' at index ${found.index}, expected ${expected}.`);
    }

    function consumeText() {
      var result, token;
      result = '';
      for (;;) {
        token = consume('char');
        if (token === null) token = consume('escaped-char');
        if (token === null) return result;
        result += token.value;
      }
    }

    function addPendingPart() {
      var value;
      if (pending === '') return;
      value = encode(pending);
      pending = '';
      append(parts, { __proto__: null, type: 'fixed-text', value: value, modifier: '', prefix: '', name: '', suffix: '' });
    }

    function isDuplicateName(name) {
      var index;
      for (index = 0; index < parts.length; index++) {
        if (parts[index].name === name) return true;
      }

      return false;
    }

    function addPart(prefix, nameToken, regexpToken, suffix, modifierToken) {
      var modifier, value, type, name, encodedPrefix, encodedSuffix;
      modifier = modifierToken === null ? '' : modifierToken.value;
      if (nameToken === null && regexpToken === null && modifier === '') {
        pending += prefix;
        return;
      }

      addPendingPart();
      if (nameToken === null && regexpToken === null) {
        if (prefix === '') return;
        append(parts, { __proto__: null, type: 'fixed-text', value: encode(prefix), modifier: modifier, prefix: '',
          name: '', suffix: '' });
        return;
      }

      if (regexpToken === null) value = segment;
      else if (regexpToken.type === 'asterisk') value = FULL_WILDCARD;
      else value = regexpToken.value;
      type = 'regexp';
      if (value === segment) {
        type = 'segment-wildcard';
        value = '';
      } else if (value === FULL_WILDCARD) {
        type = 'full-wildcard';
        value = '';
      } else {
        checkGroup(value);
      }

      name = '';
      if (nameToken !== null) name = nameToken.value;
      else if (regexpToken !== null) name = `${nextName++}`;
      if (isDuplicateName(name)) throw failure(`Duplicate group name '${name}' at index ${tokens[at].index}.`);
      encodedPrefix = encode(prefix);
      encodedSuffix = encode(suffix);
      append(parts, { __proto__: null, type: type, value: value, modifier: modifier, prefix: encodedPrefix, name: name,
        suffix: encodedSuffix });
    }

    tokens = tokenize(input, true);
    segment = segmentWildcard(options);
    parts = list();
    pending = '';
    at = 0;
    nextName = 0;
    while (at < tokens.length) {
      var charToken, nameToken, regexpToken, openToken, prefix, suffix, fixed;
      charToken = consume('char');
      nameToken = consume('name');
      regexpToken = consumeRegExpOrWildcard(nameToken);
      if (nameToken !== null || regexpToken !== null) {
        prefix = charToken !== null ? charToken.value : '';
        if (prefix !== '' && prefix !== options.prefix) {
          pending += prefix;
          prefix = '';
        }

        addPendingPart();
        addPart(prefix, nameToken, regexpToken, '', consumeModifier());
        continue;
      }

      fixed = charToken !== null ? charToken : consume('escaped-char');
      if (fixed !== null) {
        pending += fixed.value;
        continue;
      }

      openToken = consume('open');
      if (openToken !== null) {
        prefix = consumeText();
        nameToken = consume('name');
        regexpToken = consumeRegExpOrWildcard(nameToken);
        suffix = consumeText();
        consumeRequired('close', "'}'");
        addPart(prefix, nameToken, regexpToken, suffix, consumeModifier());
        continue;
      }

      addPendingPart();
      consumeRequired('end', 'end of pattern');
    }

    return parts;
  }

  // Whether the text of a custom group is a regular expression on its own.
  function checkGroup(value) {
    try {
      makeRegExp(`^(?:${value})$`, false);
    } catch (thrown) {
      throw failure(`Custom regular expression group '${value}' is invalid.`);
    }
  }

  // ---- The regular expression and the pattern string of a part list.

  function generateRegExp(parts, options) {
    var result, names, index, part, value;
    result = '^';
    names = list();
    for (index = 0; index < parts.length; index++) {
      part = parts[index];
      if (part.type === 'fixed-text') {
        if (part.modifier === '') result += escapeRegExp(part.value);
        else result += `(?:${escapeRegExp(part.value)})${part.modifier}`;
        continue;
      }

      append(names, part.name);
      value = part.value;
      if (part.type === 'segment-wildcard') value = segmentWildcard(options);
      else if (part.type === 'full-wildcard') value = FULL_WILDCARD;
      if (part.prefix === '' && part.suffix === '') {
        if (part.modifier === '' || part.modifier === '?') result += `(${value})${part.modifier}`;
        else result += `((?:${value})${part.modifier})`;
        continue;
      }

      if (part.modifier === '' || part.modifier === '?') {
        result += `(?:${escapeRegExp(part.prefix)}(${value})${escapeRegExp(part.suffix)})${part.modifier}`;
        continue;
      }

      result += `(?:${escapeRegExp(part.prefix)}((?:${value})(?:${escapeRegExp(part.suffix)}${escapeRegExp(part.prefix)}(?:${value}))*)${escapeRegExp(part.suffix)})`;
      if (part.modifier === '*') result += '?';
    }

    return { __proto__: null, source: `${result}$`, names: names };
  }

  function escapePattern(input) {
    var out, index, unit;
    out = '';
    for (index = 0; index < input.length; index++) {
      unit = input[index];
      if (find('+*?:{}()\\', unit, 0) >= 0) out += '\\';
      out += unit;
    }

    return out;
  }

  function startsWithNameCode(text) {
    return text !== '' && nameCode(codePoint(text, 0), false);
  }

  function generatePatternString(parts, options) {
    var result, index, part, previous, next, customName, needsGrouping;
    result = '';
    for (index = 0; index < parts.length; index++) {
      part = parts[index];
      previous = index > 0 ? parts[index - 1] : null;
      next = index < parts.length - 1 ? parts[index + 1] : null;
      if (part.type === 'fixed-text') {
        if (part.modifier === '') result += escapePattern(part.value);
        else result += `{${escapePattern(part.value)}}${part.modifier}`;
        continue;
      }

      customName = !isDigit(part.name[0]);
      needsGrouping = part.suffix !== '' || (part.prefix !== '' && part.prefix !== options.prefix);
      if (!needsGrouping && customName && part.type === 'segment-wildcard' && part.modifier === '' && next !== null &&
        next.prefix === '' && next.suffix === '') {
        if (next.type === 'fixed-text') needsGrouping = startsWithNameCode(next.value);
        else needsGrouping = isDigit(next.name[0]);
      }

      if (!needsGrouping && part.prefix === '' && previous !== null && previous.type === 'fixed-text' &&
        options.prefix !== '' && previous.value[previous.value.length - 1] === options.prefix) needsGrouping = true;
      if (needsGrouping) result += '{';
      result += escapePattern(part.prefix);
      if (customName) result += `:${part.name}`;
      if (part.type === 'regexp') {
        result += `(${part.value})`;
      } else if (part.type === 'segment-wildcard' && !customName) {
        result += `(${segmentWildcard(options)})`;
      } else if (part.type === 'full-wildcard') {
        if (!customName && (previous === null || previous.type === 'fixed-text' || previous.modifier !== '' ||
          needsGrouping || part.prefix !== '')) result += '*';
        else result += `(${FULL_WILDCARD})`;
      }

      if (part.type === 'segment-wildcard' && customName && startsWithNameCode(part.suffix)) result += '\\';
      result += escapePattern(part.suffix);
      if (needsGrouping) result += '}';
      result += part.modifier;
    }

    return result;
  }

  // ---- The encoding callbacks, each through a URL the parser makes.

  // The parts of a URL made of the text, or a failure naming what the value was.
  function parsed(text, kind, value) {
    var answer = parse(text);
    if (answer === null) throw failure(`Invalid ${kind} '${value}'.`);
    return answer;
  }

  function canonicalizeProtocol(value) {
    var scheme;
    if (value === '') return value;
    scheme = parsed(`${value}://dummy.invalid/`, 'protocol', value)[PART_PROTOCOL];
    return slice(scheme, 0, scheme.length - 1);
  }

  function canonicalizeUsername(value) {
    if (value === '') return value;
    return parsed(`https://${percentEncode(value, '/?#@\\:')}@dummy.invalid/`, 'username', value)[PART_USERNAME];
  }

  function canonicalizePassword(value) {
    if (value === '') return value;
    return parsed(`https://:${percentEncode(value, '/?#@\\:')}@dummy.invalid/`, 'password', value)[PART_PASSWORD];
  }

  function canonicalizeHostname(value) {
    var end, index, unit, depth, name;
    if (value === '') return value;
    end = value.length;
    depth = 0;
    for (index = 0; index < value.length; index++) {
      unit = value[index];
      if (unit === '/' || unit === '?' || unit === '#' || unit === '\\') {
        end = index;
        break;
      }

      if (unit === '@' || (unit === ':' && depth === 0)) throw failure(`Invalid hostname '${value}'.`);
      if (unit === '[') depth++;
      else if (unit === ']') depth--;
    }

    name = slice(value, 0, end);
    if (name === '') throw failure(`Invalid hostname '${value}'.`);
    return parsed(`https://${name}/`, 'hostname', value)[PART_HOSTNAME];
  }

  function canonicalizeIPv6Hostname(value) {
    var result, index, unit;
    result = '';
    for (index = 0; index < value.length; index++) {
      unit = value[index];
      if (find('0123456789abcdefABCDEF[]:', unit, 0) < 0) {
        throw failure(`Invalid IPv6 hostname character '${unit}' in '${value}'.`);
      }

      result += lower(unit);
    }

    return result;
  }

  // protocol is '' when it is not known: then no port is a default one.
  function canonicalizePort(value, protocol) {
    var end, digits, answer;
    if (value === '') return value;
    end = 0;
    while (end < value.length && isDigit(value[end])) end++;
    if (end === 0) throw failure(`Invalid port '${value}'.`);
    digits = slice(value, 0, end);
    answer = parse(`${protocol === '' ? 'dummy' : protocol}://dummy.invalid:${digits}/`);
    if (answer === null) throw failure(`Invalid port '${value}'.`);
    return answer[PART_PORT];
  }

  function canonicalizePathname(value) {
    var leadingSlash, modified, path;
    if (value === '') return value;
    leadingSlash = value[0] === '/';
    modified = (leadingSlash ? '' : '/-') + percentEncode(value, '?#');
    path = parsed(`https://dummy.invalid${modified}`, 'pathname', value)[PART_PATHNAME];
    return leadingSlash ? path : slice(path, 2, path.length);
  }

  // An opaque path keeps its spaces but the last ones, which a URL would lose.
  function canonicalizeOpaquePathname(value) {
    var end, text, index, path;
    if (value === '') return value;
    end = value.length;
    while (end > 0 && value[end - 1] === ' ') end--;
    text = '';
    for (index = 0; index < end; index++) {
      if (value[index] === '?') text += '%3F';
      else if (value[index] === '#') text += '%23';
      else text += value[index];
    }

    for (index = end; index < value.length; index++) text += '%20';
    path = parsed(`data:-${text}`, 'pathname', value)[PART_PATHNAME];
    return slice(path, 1, path.length);
  }

  function canonicalizeSearch(value) {
    var search;
    if (value === '') return value;
    search = parsed(`https://dummy.invalid/?${percentEncode(value, '#')}`, 'search', value)[PART_SEARCH];
    return search === '' ? '' : slice(search, 1, search.length);
  }

  function canonicalizeHash(value) {
    var hash;
    if (value === '') return value;
    hash = parsed(`https://dummy.invalid/#${percentEncode(value, '')}`, 'hash', value)[PART_HASH];
    return hash === '' ? '' : slice(hash, 1, hash.length);
  }

  // ---- Compiling a component.

  // A component: its pattern string, its regular expression, its group names and whether it has a custom group.  A
  // failure is thrown as a TypeError with the component's name and the pattern.
  function compileComponent(name, input, encode, options, prefix) {
    var parts, generated, regexp, pattern, hasRegExpGroups, index;
    try {
      parts = parsePatternString(input, options, encode);
      generated = generateRegExp(parts, options);
      try {
        regexp = makeRegExp(generated.source, options.ignoreCase);
      } catch (thrown) {
        throw failure(`Invalid regular expression.`);
      }

      pattern = generatePatternString(parts, options);
    } catch (thrown) {
      if (!isFailure(thrown)) throw thrown;
      throw new TypeError(`${prefix}Invalid ${name} pattern '${input}'. ${thrown.detail}`);
    }

    hasRegExpGroups = false;
    for (index = 0; index < parts.length; index++) {
      if (parts[index].type === 'regexp') hasRegExpGroups = true;
    }

    return { __proto__: null, pattern: pattern, regexp: regexp, names: generated.names, hasRegExpGroups: hasRegExpGroups };
  }

  function matchesSpecialScheme(component) {
    var index;
    for (index = 0; index < SPECIAL_SCHEMES.length; index++) {
      if (match(component.regexp, SPECIAL_SCHEMES[index]) !== null) return true;
    }

    return false;
  }

  function isIPv6Pattern(input) {
    if (input.length < 2) return false;
    if (input[0] === '[') return true;
    return (input[0] === '{' || input[0] === '\\') && input[1] === '[';
  }

  // ---- Parsing a constructor string into a URLPatternInit.

  function parseConstructorString(input, prefix) {
    var tokens, result, componentStart, at, increment, depth, brackets, special, state;

    function safeToken(index) {
      return index < tokens.length ? tokens[index] : tokens[tokens.length - 1];
    }

    function isNonSpecial(index, value) {
      var token = safeToken(index);
      if (token.value !== value) return false;
      return token.type === 'char' || token.type === 'escaped-char' || token.type === 'invalid-char';
    }

    function isSearchPrefix() {
      var previous;
      if (isNonSpecial(at, '?')) return true;
      if (tokens[at].value !== '?') return false;
      if (at - 1 < 0) return true;
      previous = safeToken(at - 1).type;
      return !(previous === 'name' || previous === 'regexp' || previous === 'close' || previous === 'asterisk');
    }

    function componentString() {
      return slice(input, safeToken(componentStart).index, tokens[at].index);
    }

    function rewind() {
      at = componentStart;
      increment = 0;
    }

    function rewindAndSet(next) {
      rewind();
      state = next;
    }

    function changeState(next, skip) {
      if (state !== 'init' && state !== 'authority' && state !== 'done') result[state] = componentString();
      if (state !== 'init' && next !== 'done') {
        var beforeHost = state === 'protocol' || state === 'authority' || state === 'username' || state === 'password';
        var later = next === 'port' || next === 'pathname' || next === 'search' || next === 'hash';
        if (beforeHost && later && result.hostname === undefined) result.hostname = '';
        var beforePath = beforeHost || state === 'hostname' || state === 'port';
        if (beforePath && (next === 'search' || next === 'hash') && result.pathname === undefined) {
          result.pathname = special ? '/' : '';
        }

        if ((beforePath || state === 'pathname') && next === 'hash' && result.search === undefined) result.search = '';
      }

      state = next;
      at += skip;
      componentStart = at;
      increment = 0;
    }

    tokens = tokenize(input, false);
    result = { __proto__: null };
    componentStart = 0;
    at = 0;
    depth = 0;
    brackets = 0;
    special = false;
    state = 'init';
    for (; at < tokens.length; at += increment) {
      increment = 1;
      if (tokens[at].type === 'end') {
        if (state === 'init') {
          rewind();
          if (isNonSpecial(at, '#')) changeState('hash', 1);
          else if (isSearchPrefix()) changeState('search', 1);
          else changeState('pathname', 0);
          continue;
        }

        if (state === 'authority') {
          rewindAndSet('hostname');
          continue;
        }

        changeState('done', 0);
        break;
      }

      if (tokens[at].type === 'open') {
        depth++;
        continue;
      }

      if (depth > 0) {
        if (tokens[at].type === 'close') depth--;
        else continue;
      }

      if (state === 'init') {
        if (isNonSpecial(at, ':')) rewindAndSet('protocol');
      } else if (state === 'protocol') {
        if (isNonSpecial(at, ':')) {
          var protocol = compileComponent('protocol', componentString(), canonicalizeProtocol, DEFAULT_OPTIONS, prefix);
          special = matchesSpecialScheme(protocol);
          var next = 'pathname';
          var skip = 1;
          if (isNonSpecial(at + 1, '/') && isNonSpecial(at + 2, '/')) {
            next = 'authority';
            skip = 3;
          } else if (special) {
            next = 'authority';
          }

          changeState(next, skip);
        }
      } else if (state === 'authority') {
        if (isNonSpecial(at, '@')) rewindAndSet('username');
        else if (isNonSpecial(at, '/') || isSearchPrefix() || isNonSpecial(at, '#')) rewindAndSet('hostname');
      } else if (state === 'username') {
        if (isNonSpecial(at, ':')) changeState('password', 1);
        else if (isNonSpecial(at, '@')) changeState('hostname', 1);
      } else if (state === 'password') {
        if (isNonSpecial(at, '@')) changeState('hostname', 1);
      } else if (state === 'hostname') {
        if (isNonSpecial(at, '[')) brackets++;
        else if (isNonSpecial(at, ']')) brackets--;
        else if (isNonSpecial(at, ':') && brackets === 0) changeState('port', 1);
        else if (isNonSpecial(at, '/')) changeState('pathname', 0);
        else if (isSearchPrefix()) changeState('search', 1);
        else if (isNonSpecial(at, '#')) changeState('hash', 1);
      } else if (state === 'port') {
        if (isNonSpecial(at, '/')) changeState('pathname', 0);
        else if (isSearchPrefix()) changeState('search', 1);
        else if (isNonSpecial(at, '#')) changeState('hash', 1);
      } else if (state === 'pathname') {
        if (isSearchPrefix()) changeState('search', 1);
        else if (isNonSpecial(at, '#')) changeState('hash', 1);
      } else if (state === 'search') {
        if (isNonSpecial(at, '#')) changeState('hash', 1);
      }
    }

    if (result.hostname !== undefined && result.port === undefined) result.port = '';
    return result;
  }

  // ---- Processing a URLPatternInit.

  // The components a base URL string gives, with the pattern syntax escaped for a pattern.
  function baseString(input, type) {
    return type === 'pattern' ? escapePattern(input) : input;
  }

  function isAbsolutePathname(input, type) {
    if (input === '') return false;
    if (input[0] === '/') return true;
    if (type === 'url' || input.length < 2) return false;
    return (input[0] === '\\' || input[0] === '{') && input[1] === '/';
  }

  // A component of a URL as the parts of it, without the sign it begins with.
  function withoutSign(text) {
    return text === '' ? '' : slice(text, 1, text.length);
  }

  // init is an object without a prototype of the given members; initial has the components that are set when init
  // has none (none for a pattern, empty strings for a URL to match).
  function processInit(init, type, initial) {
    var result, index, name, base, protocol, value, opaque, path, slash;
    result = { __proto__: null };
    for (index = 0; index < COMPONENTS.length; index++) {
      name = COMPONENTS[index];
      if (initial !== null) result[name] = initial;
    }

    base = null;
    opaque = false;
    if (init.baseURL !== undefined) {
      base = parse(init.baseURL);
      if (base === null) throw failure(`Invalid baseURL '${init.baseURL}'.`);
      opaque = base[PART_HREF][base[PART_PROTOCOL].length] !== '/';
      protocol = base[PART_PROTOCOL];
      if (init.protocol === undefined) result.protocol = baseString(slice(protocol, 0, protocol.length - 1), type);
      if (type !== 'pattern' && init.protocol === undefined && init.hostname === undefined && init.port === undefined &&
        init.username === undefined) {
        result.username = baseString(base[PART_USERNAME], type);
        if (init.password === undefined) result.password = baseString(base[PART_PASSWORD], type);
      }

      if (init.protocol === undefined && init.hostname === undefined) {
        result.hostname = baseString(base[PART_HOSTNAME], type);
        if (init.port === undefined) {
          result.port = base[PART_PORT];
          if (init.pathname === undefined) {
            result.pathname = baseString(base[PART_PATHNAME], type);
            if (init.search === undefined) {
              result.search = baseString(withoutSign(base[PART_SEARCH]), type);
              if (init.hash === undefined) result.hash = baseString(withoutSign(base[PART_HASH]), type);
            }
          }
        }
      }
    }

    if (init.protocol !== undefined) {
      value = init.protocol;
      if (value[value.length - 1] === ':') value = slice(value, 0, value.length - 1);
      result.protocol = type === 'pattern' ? value : canonicalizeProtocol(value);
    }

    if (init.username !== undefined) {
      result.username = type === 'pattern' ? init.username : canonicalizeUsername(init.username);
    }

    if (init.password !== undefined) {
      result.password = type === 'pattern' ? init.password : canonicalizePassword(init.password);
    }

    if (init.hostname !== undefined) {
      result.hostname = type === 'pattern' ? init.hostname : canonicalizeHostname(init.hostname);
    }

    protocol = result.protocol === undefined ? '' : result.protocol;
    if (init.port !== undefined) {
      result.port = type === 'pattern' ? init.port : canonicalizePort(init.port, protocol);
    }

    if (init.pathname !== undefined) {
      result.pathname = init.pathname;
      if (base !== null && !opaque && !isAbsolutePathname(result.pathname, type)) {
        path = baseString(base[PART_PATHNAME], type);
        for (slash = path.length - 1; slash >= 0 && path[slash] !== '/'; slash--) continue;
        if (slash >= 0) result.pathname = slice(path, 0, slash + 1) + result.pathname;
      }

      if (type !== 'pattern') {
        if (protocol === '' || DEFAULT_PORTS[protocol] !== undefined) result.pathname = canonicalizePathname(result.pathname);
        else result.pathname = canonicalizeOpaquePathname(result.pathname);
      }
    }

    if (init.search !== undefined) {
      value = init.search;
      if (value[0] === '?') value = slice(value, 1, value.length);
      result.search = type === 'pattern' ? value : canonicalizeSearch(value);
    }

    if (init.hash !== undefined) {
      value = init.hash;
      if (value[0] === '#') value = slice(value, 1, value.length);
      result.hash = type === 'pattern' ? value : canonicalizeHash(value);
    }

    return result;
  }

  // ---- The values of the arguments.

  // The members of a URLPatternInit a page gave (nothing for undefined or null), in WebIDL's order.
  function readInit(given, prefix) {
    var init, index, name, value;
    init = { __proto__: null };
    if (!isObject(given)) return init;
    for (index = 0; index < MEMBERS.length; index++) {
      name = MEMBERS[index];
      value = given[name];
      if (value !== undefined) init[name] = usv(value, prefix);
    }

    return init;
  }

  // Whether a URLPatternInput is a URLPatternInit (else it is a string).
  function isInit(given) {
    return given === undefined || given === null || isObject(given);
  }

  // The inputs of a result: what was given, an object with its known members alone.
  function givenObject(init) {
    var object, index, name;
    object = {};
    for (index = 0; index < MEMBERS.length; index++) {
      name = MEMBERS[index];
      if (init[name] !== undefined) put(object, name, init[name]);
    }

    return object;
  }

  // ---- The pattern.

  // Creates the record of a URLPattern from a constructor string or an init, a base URL (null for none) and options.
  function createPattern(input, base, ignoreCase, prefix) {
    var init, processed, index, name, record, options, pathOptions, protocol, hostname, port, pathname;
    try {
      if (typeof input === 'string') {
        init = parseConstructorString(input, prefix);
        if (base === null && init.protocol === undefined) {
          throw failure(`Relative constructor string '${input}' must have a base URL passed as the second argument.`);
        }

        if (base !== null) init.baseURL = base;
      } else {
        if (base !== null) {
          throw failure(`Invalid second argument baseURL '${base}' provided with a URLPatternInit input. Use the URLPatternInit.baseURL property instead.`);
        }

        init = input;
      }

      processed = processInit(init, 'pattern', null);
    } catch (thrown) {
      if (!isFailure(thrown)) throw thrown;
      throw new TypeError(`${prefix}${thrown.detail}`);
    }

    for (index = 0; index < COMPONENTS.length; index++) {
      name = COMPONENTS[index];
      if (processed[name] === undefined) processed[name] = '*';
    }

    if (DEFAULT_PORTS[processed.protocol] !== undefined && processed.port === DEFAULT_PORTS[processed.protocol]) {
      processed.port = '';
    }

    record = { __proto__: null };
    options = { __proto__: null, delimiter: '', prefix: '', ignoreCase: ignoreCase };
    record.protocol = compileComponent('protocol', processed.protocol, canonicalizeProtocol, DEFAULT_OPTIONS, prefix);
    record.username = compileComponent('username', processed.username, canonicalizeUsername, DEFAULT_OPTIONS, prefix);
    record.password = compileComponent('password', processed.password, canonicalizePassword, DEFAULT_OPTIONS, prefix);
    hostname = isIPv6Pattern(processed.hostname) ? canonicalizeIPv6Hostname : canonicalizeHostname;
    record.hostname = compileComponent('hostname', processed.hostname, hostname, HOSTNAME_OPTIONS, prefix);
    port = function (value) { return canonicalizePort(value, ''); };
    record.port = compileComponent('port', processed.port, port, DEFAULT_OPTIONS, prefix);
    if (matchesSpecialScheme(record.protocol)) {
      pathOptions = { __proto__: null, delimiter: '/', prefix: '/', ignoreCase: ignoreCase };
      pathname = canonicalizePathname;
    } else {
      pathOptions = options;
      pathname = canonicalizeOpaquePathname;
    }

    record.pathname = compileComponent('pathname', processed.pathname, pathname, pathOptions, prefix);
    record.search = compileComponent('search', processed.search, canonicalizeSearch, options, prefix);
    record.hash = compileComponent('hash', processed.hash, canonicalizeHash, options, prefix);
    return record;
  }

  // The values a URL to match has, from an init or a string with a base; null when it does not parse.
  function matchedValues(input, base) {
    var values, url, scheme;
    if (typeof input !== 'string') {
      try {
        return processInit(input, 'url', '');
      } catch (thrown) {
        if (!isFailure(thrown)) throw thrown;
        return null;
      }
    }

    if (base === null) url = parse(input);
    else url = parse(base) === null ? null : parse(input, base);
    if (url === null) return null;
    scheme = url[PART_PROTOCOL];
    values = { __proto__: null };
    values.protocol = slice(scheme, 0, scheme.length - 1);
    values.username = url[PART_USERNAME];
    values.password = url[PART_PASSWORD];
    values.hostname = url[PART_HOSTNAME];
    values.port = url[PART_PORT];
    values.pathname = url[PART_PATHNAME];
    values.search = withoutSign(url[PART_SEARCH]);
    values.hash = withoutSign(url[PART_HASH]);
    return values;
  }

  function componentResult(component, input, found) {
    var groups, index;
    groups = {};
    for (index = 0; index < component.names.length; index++) put(groups, component.names[index], found[index + 1]);
    return { groups: groups, input: input };
  }

  // Matches a pattern's record with what exec or test was given: the result, a boolean when quick, or null.
  function matchPattern(record, given, second, method, quick) {
    var prefix, input, base, inputs, values, found, index, name, result;
    prefix = `Failed to execute '${method}' on 'URLPattern': `;
    if (given === undefined || given === null || isObject(given)) input = readInit(given, prefix);
    else input = usv(given, prefix);
    base = second === undefined ? null : usv(second, prefix);
    if (typeof input !== 'string' && base !== null) {
      throw new TypeError(`${prefix}Invalid second argument baseURL '${base}' provided with a URLPatternInit input. Use the URLPatternInit.baseURL property instead.`);
    }

    values = matchedValues(input, base);
    if (values === null) return quick ? false : null;
    found = { __proto__: null };
    for (index = 0; index < COMPONENTS.length; index++) {
      name = COMPONENTS[index];
      found[name] = match(record[name].regexp, values[name]);
      if (found[name] === null) return quick ? false : null;
    }

    if (quick) return true;
    inputs = typeof input === 'string' ? (base === null ? [input] : [input, base]) : [givenObject(input)];
    result = {
      hash: componentResult(record.hash, values.hash, found.hash),
      hostname: componentResult(record.hostname, values.hostname, found.hostname),
      inputs: inputs,
      password: componentResult(record.password, values.password, found.password),
      pathname: componentResult(record.pathname, values.pathname, found.pathname),
      port: componentResult(record.port, values.port, found.port),
      protocol: componentResult(record.protocol, values.protocol, found.protocol),
      search: componentResult(record.search, values.search, found.search),
      username: componentResult(record.username, values.username, found.username)
    };
    return result;
  }

  // ---- The members.

  function need(receiver) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined) throw new TypeError('Illegal invocation');
    return record;
  }

  // new URLPattern(input, baseURL, options) or (input, options); object is the new one.
  function construct(object, first, second, third) {
    var prefix, input, base, options, ignoreCase;
    prefix = "Failed to construct 'URLPattern': ";
    input = isInit(first) ? readInit(first, prefix) : usv(first, prefix);
    base = null;
    options = second;
    if (!isInit(second)) {
      base = usv(second, prefix);
      options = third;
    }

    if (third !== undefined && third !== null && !isObject(third)) {
      throw new TypeError(`${prefix}The provided value is not of type 'URLPatternOptions'.`);
    }

    ignoreCase = false;
    if (isObject(options)) ignoreCase = !!options.ignoreCase;
    call(weakMapSet, records, object, createPattern(input, base, ignoreCase, prefix));
    host.brand(object, 'URLPattern');
  }

  function getter(name) {
    return function (receiver) { return need(receiver)[name].pattern; };
  }

  var implementation = {
    __proto__: null,
    URLPattern: {
      __proto__: null,
      construct: construct,
      get_protocol: getter('protocol'),
      get_username: getter('username'),
      get_password: getter('password'),
      get_hostname: getter('hostname'),
      get_port: getter('port'),
      get_pathname: getter('pathname'),
      get_search: getter('search'),
      get_hash: getter('hash'),
      get_hasRegExpGroups: function (receiver) {
        var record, index;
        record = need(receiver);
        for (index = 0; index < COMPONENTS.length; index++) {
          if (record[COMPONENTS[index]].hasRegExpGroups) return true;
        }

        return false;
      },
      exec: function (receiver, input, baseURL) {
        return matchPattern(need(receiver), input, baseURL, 'exec', false);
      },
      test: function (receiver, input, baseURL) {
        return matchPattern(need(receiver), input, baseURL, 'test', true);
      }
    }
  };

  return implementation;
})
