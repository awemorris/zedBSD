// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Intl (the locale and the date formats over the data of the languages in bind/intl/; the other formats are plain)
  if (!g.Intl) {
    (function () {
      var Intl_ = {};
      var DATE = Date, DATE_NOW = Date.now, DATE_VALUE = UNCURRY(Date.prototype.getTime), DATE_ZONE_OFFSET = UNCURRY(Date.prototype.getTimezoneOffset);
      var MATH_FLOOR = Math.floor, MATH_ABS = Math.abs;
      var DTF_STATE = new SAFE_WEAK_MAP();

      // ---- The locale data of a language (an object the engine evaluates from its file the first time; undefined for a language that has none)
      var DATA = OBJECT_CREATE(null);
      function languageData(language) {
        if (!(language in DATA)) DATA[language] = native.intlData(language);
        return DATA[language];
      }

      // ---- Language tags
      var RE_SUBTAG = /^[a-z0-9]{1,8}$/, RE_LANGUAGE = /^[a-z]{2,3}$|^[a-z]{5,8}$/, RE_SCRIPT = /^[a-z]{4}$/;
      var RE_REGION = /^[a-z]{2}$|^[0-9]{3}$/, RE_VARIANT = /^[a-z0-9]{5,8}$|^[0-9][a-z0-9]{3}$/;
      function invalidTag(tag) { return new RangeError('Invalid language tag: ' + tag); }
      function isDigit(c) { return c >= '0' && c <= '9'; }
      // The subtags of a Unicode extension (-u-): the attributes, then the keywords in the order of their keys (the first of a key only, "true" left out).
      function canonicalizeUnicode(subtags) {
        var attributes = [], keywords = [], keys = [], i = 0, k, out = [];
        while (i < subtags.length && subtags[i].length > 2) attributes.push(subtags[i++]);
        while (i < subtags.length) {
          k = [subtags[i++]];
          while (i < subtags.length && subtags[i].length > 2) k.push(subtags[i++]);
          if (keys.indexOf(k[0]) < 0) { keys.push(k[0]); keywords.push(k); }
        }
        keywords.sort(function (a, b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; });
        attributes.sort();
        keywords.forEach(function (w) {
          out.push(w[0]);
          if (!(w.length === 2 && w[1] === 'true')) for (var j = 1; j < w.length; j++) out.push(w[j]);
        });
        return attributes.concat(out);
      }
      function canonicalizeTag(tag) {
        var s = String(tag), parts = s.toLowerCase().split('-'), i = 1, j, out, variants = [], extensions = [], seen = [], single, subtags, priv = null;
        for (j = 0; j < parts.length; j++) if (!RE_SUBTAG.test(parts[j])) throw invalidTag(s);
        if (!RE_LANGUAGE.test(parts[0])) throw invalidTag(s);
        out = [parts[0]];
        if (i < parts.length && RE_SCRIPT.test(parts[i])) { out.push(parts[i].charAt(0).toUpperCase() + parts[i].slice(1)); i++; }
        if (i < parts.length && RE_REGION.test(parts[i])) { out.push(parts[i].toUpperCase()); i++; }
        while (i < parts.length && RE_VARIANT.test(parts[i])) {
          if (variants.indexOf(parts[i]) >= 0) throw invalidTag(s);
          variants.push(parts[i++]);
        }
        variants.sort();
        out = out.concat(variants);
        while (i < parts.length) {
          single = parts[i];
          if (single.length !== 1) throw invalidTag(s);
          i++;
          subtags = [];
          if (single === 'x') {
            while (i < parts.length) subtags.push(parts[i++]);
            if (subtags.length === 0) throw invalidTag(s);
            priv = subtags;
            break;
          }
          if (seen.indexOf(single) >= 0) throw invalidTag(s);
          seen.push(single);
          while (i < parts.length && parts[i].length > 1) subtags.push(parts[i++]);
          if (subtags.length === 0) throw invalidTag(s);
          if (single === 'u') subtags = canonicalizeUnicode(subtags);
          extensions.push([single, subtags]);
        }
        extensions.sort(function (a, b) { return a[0] < b[0] ? -1 : 1; });
        extensions.forEach(function (e) { out.push(e[0]); out = out.concat(e[1]); });
        if (priv) out = out.concat(['x'], priv);
        return out.join('-');
      }
      // The parts of a canonical tag the resolution reads: the language, the region and the keywords of the Unicode extension.
      function splitTag(tag) {
        var parts = tag.split('-'), i = 1, region = '', keys = {}, key = null;
        if (i < parts.length && parts[i].length === 4 && !isDigit(parts[i].charAt(0))) i++;
        if (i < parts.length && (parts[i].length === 2 || (parts[i].length === 3 && isDigit(parts[i].charAt(0))))) region = parts[i++];
        while (i < parts.length && parts[i] !== 'u' && parts[i] !== 'x') i++;
        if (parts[i] === 'u') {
          for (i++; i < parts.length && parts[i].length > 1; i++) {
            if (parts[i].length === 2) { key = parts[i]; keys[key] = ''; }
            else if (key !== null) keys[key] += (keys[key] === '' ? '' : '-') + parts[i];
          }
        }
        return { language: parts[0], region: region, keys: keys };
      }
      function canonicalizeLocaleList(locales) {
        var out = [], object, length, k, value, tag;
        if (locales === undefined) return out;
        if (typeof locales === 'string') return [canonicalizeTag(locales)];
        if (locales === null) throw new TypeError('Cannot convert undefined or null to object');
        object = Object(locales);
        length = object.length;
        length = length === undefined ? 0 : Math.min(MATH_FLOOR(Number(length)) || 0, 4294967295);
        for (k = 0; k < length; k++) {
          if (!(k in object)) continue;
          value = object[k];
          if (typeof value !== 'string' && (typeof value !== 'object' || value === null)) throw new TypeError('Language ID should be string or object.');
          tag = canonicalizeTag(value);
          if (out.indexOf(tag) < 0) out.push(tag);
        }
        return out;
      }
      var defaultTagCache;
      function defaultTag() {
        var tag;
        if (defaultTagCache === undefined) {
          try { tag = canonicalizeTag(native.language()); } catch (e) { tag = 'en-US'; }
          if (!languageData(splitTag(tag).language)) tag = 'en-US';
          defaultTagCache = tag;
        }
        return defaultTagCache;
      }
      function supportedKeyword(key, value) {
        return key === 'ca' ? value === 'gregory' : key === 'nu' ? value === 'latn' : key === 'hc' ? /^h(11|12|23|24)$/.test(value) : false;
      }
      // The first requested tag whose language has data (else the default's): its data, its language with the region when the language has a locale for it, and the keywords of its extension that apply.
      function resolveLocale(requested, relevant) {
        var info = null, data, i, keys = {};
        for (i = 0; i < requested.length && info === null; i++) {
          info = splitTag(requested[i]);
          data = languageData(info.language);
          if (!data) info = null;
        }
        if (info === null) {
          info = splitTag(defaultTag());
          data = languageData(info.language);
        }
        relevant.forEach(function (k) {
          if (info.keys[k] !== undefined && supportedKeyword(k, info.keys[k])) keys[k] = info.keys[k];
        });
        return {
          data: data,
          base: info.language + (info.region !== '' && (' ' + data.regions + ' ').indexOf(' ' + info.region + ' ') >= 0 ? '-' + info.region : ''),
          keys: keys
        };
      }
      function toObject(value) {
        if (value === undefined || value === null) throw new TypeError('Cannot convert undefined or null to object');
        return Object(value);
      }
      function getOption(options, property, type, values, fallback, who) {
        var value = options[property];
        if (value === undefined) return fallback;
        if (type === 'boolean') value = !!value;
        else if (type === 'string') value = String(value);
        if (values && values.indexOf(value) < 0) throw new RangeError('Value ' + value + ' out of range for ' + who + ' options property ' + property);
        return value;
      }
      function getNumberOption(options, property, minimum, maximum, fallback) {
        var value = options[property];
        if (value === undefined) return fallback;
        value = Number(value);
        if (value !== value || value < minimum || value > maximum) throw new RangeError(property + ' value is out of range.');
        return MATH_FLOOR(value);
      }
      function supportedLocalesOf(locales) {
        var requested = canonicalizeLocaleList(locales), options = arguments[1];
        if (options !== undefined) {
          options = toObject(options);
          getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', 'Intl');
        }
        return requested.filter(function (tag) { return !!languageData(splitTag(tag).language); });
      }

      // ---- Time zones
      var systemZone;
      // The zone Date follows: the system's IANA identifier, else one made from the offset (Etc/GMT-9 is UTC+9).
      function localZone() {
        if (systemZone === undefined) {
          var off = new DATE().getTimezoneOffset();
          systemZone = native.timeZone() || (off === 0 ? 'UTC' : off % 60 === 0 ? 'Etc/GMT' + (off > 0 ? '+' : '-') + Math.abs(off / 60) : 'UTC');
        }
        return systemZone;
      }
      var UTC_NAMES = ' utc etc/utc etc/gmt gmt etc/gmt+0 etc/gmt-0 etc/gmt0 gmt0 greenwich etc/greenwich uct etc/uct zulu etc/zulu universal etc/universal ';
      function pad2(n) { return n < 10 ? '0' + n : String(n); }
      // A time zone: kind (utc, local for the system's, etc for Etc/GMT+N, fixed for an offset), its identifier as Intl says it, and the offset in minutes east of UTC (not for local, which follows the date).
      function makeZone(timeZone) {
        var id, lower, m, hours, minutes, local;
        if (timeZone === undefined) {
          id = localZone();
          if (UTC_NAMES.indexOf(' ' + id.toLowerCase() + ' ') >= 0) return { kind: 'utc', id: 'UTC', offset: 0 };
          return { kind: 'local', id: id, offset: 0 };
        }
        id = String(timeZone);
        lower = id.toLowerCase();
        if (lower.indexOf(' ') < 0 && UTC_NAMES.indexOf(' ' + lower + ' ') >= 0) return { kind: 'utc', id: 'UTC', offset: 0 };
        m = /^([+-])([0-9]{2})(?::?([0-9]{2}))?$/.exec(id);
        if (m) {
          hours = Number(m[2]);
          minutes = m[3] === undefined ? 0 : Number(m[3]);
          if (hours > 23 || minutes > 59) throw new RangeError('Invalid time zone specified: ' + id);
          return { kind: 'fixed', id: m[1] + m[2] + ':' + (m[3] === undefined ? '00' : m[3]), offset: (m[1] === '-' ? -1 : 1) * (hours * 60 + minutes) };
        }
        m = /^etc\/gmt([+-])(0|[1-9][0-9]?)$/.exec(lower);
        if (m) {
          hours = Number(m[2]);
          if (m[1] === '+' ? hours <= 12 : hours <= 14) return { kind: 'etc', id: 'Etc/GMT' + m[1] + m[2], offset: (m[1] === '+' ? -1 : 1) * hours * 60 };
        }
        local = localZone();
        if (lower === local.toLowerCase()) return { kind: 'local', id: local, offset: 0 };
        throw new RangeError('Invalid time zone specified: ' + id);
      }
      function zoneOffset(zone, t) {
        return zone.kind === 'local' ? -DATE_ZONE_OFFSET(new DATE(t)) : zone.offset;
      }

      // ---- The fields of a time in a zone, from the days since 1970-01-01 (the proleptic Gregorian calendar, by the days of an era of 400 years)
      function dateFields(t, offset) {
        var ms = t + offset * 60000, days = MATH_FLOOR(ms / 86400000), rest = ms - days * 86400000;
        var z = days + 719468, era = MATH_FLOOR(z / 146097), doe = z - era * 146097;
        var yoe = MATH_FLOOR((doe - MATH_FLOOR(doe / 1460) + MATH_FLOOR(doe / 36524) - MATH_FLOOR(doe / 146096)) / 365);
        var doy = doe - (365 * yoe + MATH_FLOOR(yoe / 4) - MATH_FLOOR(yoe / 100)), mp = MATH_FLOOR((5 * doy + 2) / 153);
        var month = mp < 10 ? mp + 3 : mp - 9;
        return {
          year: yoe + era * 400 + (month <= 2 ? 1 : 0),
          month: month,
          day: doy - MATH_FLOOR((153 * mp + 2) / 5) + 1,
          weekday: (((days + 4) % 7) + 7) % 7,
          hour: MATH_FLOOR(rest / 3600000),
          minute: MATH_FLOOR(rest / 60000) % 60,
          second: MATH_FLOOR(rest / 1000) % 60,
          millisecond: rest % 1000,
          offset: offset
        };
      }

      // ---- Patterns (UTS #35 field symbols; a pattern is a string)
      // A symbol's slot: the field it stands for (the hours of 12 and of 24 share one).
      function slotOf(c) {
        switch (c) {
          case 'G': return 'G';
          case 'y': case 'Y': case 'u': case 'U': case 'r': return 'y';
          case 'M': case 'L': return 'M';
          case 'E': case 'e': case 'c': return 'E';
          case 'd': return 'd';
          case 'h': case 'H': case 'K': case 'k': return 'h';
          case 'm': return 'm';
          case 's': return 's';
          case 'S': return 'S';
          case 'z': case 'v': case 'V': case 'O': case 'Z': case 'X': case 'x': return 'z';
          case 'a': return 'a';
        }
        return '';
      }
      var SLOTS = ['G', 'y', 'M', 'E', 'd', 'h', 'm', 's', 'S', 'z'];
      function isLetter(c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
      function repeat(c, n) { return new Array(n + 1).join(c); }
      // The pattern with each of its fields replaced by fn(symbol, length); the literal text is kept as it is.
      function mapFields(pattern, fn) {
        var out = '', i = 0, c, j;
        while (i < pattern.length) {
          c = pattern.charAt(i);
          if (c === "'") {
            j = pattern.indexOf("'", i + 1);
            if (j < 0) j = pattern.length - 1;
            out += pattern.slice(i, j + 1);
            i = j + 1;
          } else if (isLetter(c)) {
            j = i;
            while (j < pattern.length && pattern.charAt(j) === c) j++;
            out += fn(c, j - i);
            i = j;
          } else {
            out += c;
            i++;
          }
        }
        return out;
      }
      // The pattern as a list of literal text ({ c: '', v }) and fields ({ c, n }).
      function parseTokens(pattern) {
        var tokens = [], i = 0, c, j, text = '';
        function flush() { if (text !== '') { tokens.push({ c: '', n: 0, v: text }); text = ''; } }
        while (i < pattern.length) {
          c = pattern.charAt(i);
          if (c === "'") {
            if (pattern.charAt(i + 1) === "'") { text += "'"; i += 2; continue; }
            j = i + 1;
            while (j < pattern.length) {
              if (pattern.charAt(j) === "'") {
                if (pattern.charAt(j + 1) === "'") { text += "'"; j += 2; continue; }
                break;
              }
              text += pattern.charAt(j);
              j++;
            }
            i = j + 1;
          } else if (isLetter(c)) {
            flush();
            j = i;
            while (j < pattern.length && pattern.charAt(j) === c) j++;
            tokens.push({ c: c, n: j - i, v: '' });
            i = j;
          } else {
            text += c;
            i++;
          }
        }
        flush();
        return tokens;
      }
      function hourClass(c) { return c === 'h' || c === 'K' ? 12 : 24; }
      var HOUR_SYMBOL = { h11: 'K', h12: 'h', h23: 'H', h24: 'k' };

      // The fields of a pattern (slot -> { c, n }), the way a skeleton holds them: the symbols of a slot are one, the day period is not a field.
      function patternFields(pattern) {
        var fields = {};
        mapFields(pattern, function (c, n) {
          var slot = slotOf(c);
          if (slot !== '' && slot !== 'a') fields[slot] = { c: slot === 'h' ? (hourClass(c) === 12 ? 'h' : 'H') : slot === 'z' ? c : slot, n: n };
          return '';
        });
        return fields;
      }
      function skeletonKey(fields) {
        return SLOTS.map(function (slot) { return fields[slot] === undefined ? '' : repeat(fields[slot].c, fields[slot].n); }).join('');
      }
      // The skeletons of a language's data as { slots, fields: slot -> { c, n }, pattern }: the ones its data lists, then the ones its date and time styles make (made once).
      function skeletonList(data) {
        var list = data._list, skeletons, key, fields, slots, i, j, c, slot, seen = {};
        if (list !== undefined) return list;
        list = [];
        skeletons = data.dates.skeletons;
        for (key in skeletons) {
          fields = {};
          slots = [];
          for (i = 0; i < key.length; i = j) {
            c = key.charAt(i);
            for (j = i; j < key.length && key.charAt(j) === c; j++);
            slot = slotOf(c);
            fields[slot] = { c: c, n: j - i };
            slots.push(slot);
          }
          seen[skeletonKey(fields)] = true;
          list.push({ slots: slots, fields: fields, pattern: skeletons[key] });
        }
        [data.dates.dateStyles, data.dates.timeStyles].forEach(function (styles) {
          ['full', 'long', 'medium', 'short'].forEach(function (style) {
            fields = patternFields(styles[style]);
            key = skeletonKey(fields);
            if (seen[key] === true) return;
            seen[key] = true;
            list.push({ slots: SLOTS.filter(function (s) { return fields[s] !== undefined; }), fields: fields, pattern: styles[style] });
          });
        });
        hidden(data, '_list', list);
        return list;
      }
      function numericField(c, n) {
        return c === 'y' || c === 'd' || c === 'h' || c === 'H' || c === 'K' || c === 'k' || c === 'm' || c === 's' || c === 'S' || ((c === 'M' || c === 'L' || c === 'c') && n <= 2);
      }
      // Where a field's width stands among the kinds of text and digits (digits by their count, narrow text before short before long text), as a number to measure the distance of two widths by.
      function widthOf(slot, n) {
        if (slot === 'M' || slot === 'E' || slot === 'G') {
          if (slot === 'M' && n <= 2) return 256 + n;
          return n >= 5 ? -257 : n === 4 ? -259 : -258;
        }
        return 256 + n;
      }
      function fieldDistance(slot, requested, candidate) {
        if (slot === 'z') return (requested.c === candidate.c || (requested.c !== 'z' && candidate.c !== 'z') ? 0 : 2) + (requested.n === candidate.n ? 0 : 1);
        return MATH_ABS(widthOf(slot, requested.n) - widthOf(slot, candidate.n));
      }
      // The skeleton of the list that holds only fields of `slots` and covers the most of them, the nearest in widths (null when none).
      function bestRaw(list, request, slots) {
        var best = null, bestMissing = 0, bestDistance = 0, i, j, candidate, slot, ok, distance, missing;
        for (i = 0; i < list.length; i++) {
          candidate = list[i];
          ok = true;
          distance = 0;
          for (j = 0; j < candidate.slots.length; j++) {
            slot = candidate.slots[j];
            if (slots.indexOf(slot) < 0 || (slot === 'h' && hourClass(candidate.fields.h.c) !== hourClass(request.h.c))) { ok = false; break; }
            distance += fieldDistance(slot, request[slot], candidate.fields[slot]);
          }
          if (!ok) continue;
          missing = slots.length - candidate.slots.length;
          if (best === null || missing < bestMissing || (missing === bestMissing && distance < bestDistance)) {
            best = candidate;
            bestMissing = missing;
            bestDistance = distance;
          }
        }
        return best;
      }
      // The candidate's pattern with the widths the request asks for.  A field keeps its width when the request's equals the skeleton's, or when only one of the pattern and the skeleton says it in digits; the hour is 2 digits when asked for so, and the minute and the second keep the pattern's.
      function adjustPattern(candidate, request) {
        return mapFields(candidate.pattern, function (c, n) {
          var slot = slotOf(c), r = request[slot], k = candidate.fields[slot];
          if (r === undefined || k === undefined) return repeat(c, n);
          if (slot === 'z') return repeat(r.c, r.n);
          if (slot === 'h') return repeat(c, r.n === 2 ? 2 : n);
          if (slot === 'm' || slot === 's') return repeat(c, n);
          if (k.n === r.n || numericField(c, n) !== numericField(k.c, k.n)) return repeat(c, n);
          return repeat(c, r.n);
        });
      }
      // The pattern for some fields of one part of a date (the date, or the time): the best skeleton, then the skeletons of the fields it lacks appended to it.
      function partPattern(data, request, slots) {
        var list = skeletonList(data), names = data.dates.fieldNames, candidate = bestRaw(list, request, slots), result, missing, next, top, fragment, format, j;
        if (candidate === null) return '';
        result = adjustPattern(candidate, request);
        missing = slots.filter(function (s) { return candidate.slots.indexOf(s) < 0; });
        while (missing.length > 0) {
          next = bestRaw(list, request, missing);
          if (next === null) break;
          fragment = adjustPattern(next, request);
          top = next.slots[0];
          for (j = 1; j < next.slots.length; j++) if (SLOTS.indexOf(next.slots[j]) > SLOTS.indexOf(top)) top = next.slots[j];
          format = top === 'G' || top === 'y' || top === 'E' || top === 'z' ? '{0} {1}' : "{0} ('{2}': {1})";
          result = format.replace(/\{([012])\}/g, function (m, d) { return d === '0' ? result : d === '1' ? fragment : names[top]; });
          missing = missing.filter(function (s) { return next.slots.indexOf(s) < 0; });
        }
        return result;
      }
      // The pattern for the requested fields (request: slot -> { c, n }): one skeleton when one holds all of them, else the date and the time apart, joined as the width of the month says.
      function buildPattern(data, request) {
        var slots = SLOTS.filter(function (s) { return request[s] !== undefined; }), whole, date, time, datePart, timePart, style, fraction, pattern, done = false;
        if (slots.length === 1 && request.S !== undefined) return repeat('S', request.S.n);
        whole = bestRaw(skeletonList(data), request, slots);
        if (whole !== null && whole.slots.length === slots.length) {
          pattern = adjustPattern(whole, request);
        } else {
          datePart = slots.filter(function (s) { return s === 'G' || s === 'y' || s === 'M' || s === 'E' || s === 'd'; });
          timePart = slots.filter(function (s) { return s === 'h' || s === 'm' || s === 's' || s === 'z'; });
          date = datePart.length > 0 ? partPattern(data, request, datePart) : '';
          time = timePart.length > 0 ? partPattern(data, request, timePart) : '';
          if (date !== '' && time !== '') {
            style = request.M !== undefined && request.M.n === 4 ? (request.E !== undefined ? 'full' : 'long') : request.M !== undefined && request.M.n === 3 ? 'medium' : 'short';
            pattern = data.dates.dateTime[style].replace(/\{([01])\}/g, function (m, d) { return d === '0' ? time : date; });
          } else {
            pattern = date + time;
          }
        }
        // The fraction of a second goes after the seconds.
        if (request.S !== undefined) {
          fraction = repeat('S', request.S.n);
          pattern = mapFields(pattern, function (c, n) {
            if (c === 's' && !done) { done = true; return repeat(c, n) + '.' + fraction; }
            return repeat(c, n);
          });
          if (!done) pattern += ' ' + fraction;
        }
        return pattern;
      }
      // The pattern of a time style in the hour cycle asked for: the data's when it has that kind of hour, else made again from its fields.
      function styleTimePattern(data, style, hc) {
        var pattern = data.dates.timeStyles[style], cycle12 = hc === 'h11' || hc === 'h12', has12 = null, request = {};
        mapFields(pattern, function (c) { if (slotOf(c) === 'h') has12 = hourClass(c) === 12; return ''; });
        if (has12 === null || has12 === cycle12) return pattern;
        mapFields(pattern, function (c, n) {
          var slot = slotOf(c);
          if (slot !== '' && slot !== 'a') request[slot] = { c: slot === 'h' ? (cycle12 ? 'h' : 'H') : c, n: n };
          return '';
        });
        return buildPattern(data, request);
      }

      // ---- The fields of a time as text
      function pad(n, length) {
        var s = String(n);
        while (s.length < length) s = '0' + s;
        return s;
      }
      function gmtOffset(data, offset, long) {
        var sign = offset < 0 ? '-' : '+', a = MATH_ABS(offset), hours = MATH_FLOOR(a / 60), minutes = a % 60, text;
        text = long ? sign + pad2(hours) + ':' + pad2(minutes) : sign + hours + (minutes !== 0 ? ':' + pad2(minutes) : '');
        return data.zones.gmt.replace('{0}', text);
      }
      function zoneText(data, zone, offset, c, n) {
        var z = data.zones, long = n >= 4, named;
        if (c === 'O') return gmtOffset(data, offset, long);
        if (zone.kind === 'utc') return c === 'z' ? (long ? z.utcLong : z.utcShort) : gmtOffset(data, 0, long);
        if (zone.kind === 'fixed' && offset === 0) return long ? z.zeroLong : z.zeroShort;
        named = zone.kind === 'local' ? (long ? z.long : z.short)[zone.id] : undefined;
        return named !== undefined ? named : gmtOffset(data, offset, long);
      }
      function fieldText(data, f, zone, c, n) {
        var d = data.dates, hour = f.hour, year;
        switch (c) {
          case 'G': return (n === 4 ? d.eras.long : n === 5 ? d.eras.narrow : d.eras.short)[f.year > 0 ? 1 : 0];
          case 'y':
            year = f.year > 0 ? f.year : 1 - f.year;
            return n === 2 ? pad(year % 100, 2) : pad(year, n);
          case 'M': case 'L': return n <= 2 ? pad(f.month, n) : (n === 3 ? d.months.short : n === 4 ? d.months.long : d.months.narrow)[f.month - 1];
          case 'E': case 'e': case 'c': return (n === 4 ? d.weekdays.long : n === 5 ? d.weekdays.narrow : d.weekdays.short)[f.weekday];
          case 'd': return pad(f.day, n);
          case 'a': return hour < 12 ? d.dayPeriods.am : d.dayPeriods.pm;
          case 'h': return pad(hour % 12 === 0 ? 12 : hour % 12, n);
          case 'K': return pad(hour % 12, n);
          case 'H': return pad(hour, n);
          case 'k': return pad(hour === 0 ? 24 : hour, n);
          case 'm': return pad(f.minute, n);
          case 's': return pad(f.second, n);
          case 'S': return (pad(f.millisecond, 3) + '000000').slice(0, n);
          case 'z': case 'O': case 'v': return zoneText(data, zone, f.offset, c, n);
        }
        return '';
      }
      var PART_TYPE = {
        G: 'era', y: 'year', M: 'month', L: 'month', E: 'weekday', e: 'weekday', c: 'weekday', d: 'day', a: 'dayPeriod',
        h: 'hour', H: 'hour', K: 'hour', k: 'hour', m: 'minute', s: 'second', S: 'fractionalSecond', z: 'timeZoneName', O: 'timeZoneName', v: 'timeZoneName'
      };

      // ---- DateTimeFormat
      var WHO = 'Intl.DateTimeFormat';
      function digitsTag(value, name) {
        if (value !== undefined && !/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i.test(value)) throw new RangeError('Invalid ' + name + ' : ' + value);
      }
      // What a format is: the options read as the specification reads them, the pattern for them and the options as resolved.
      function createState(locales, options, required, defaults) {
        var requested = canonicalizeLocaleList(locales), calendar, numberingSystem, hour12, hourCycle, zone, resolved, data, extra;
        var weekday, era, year, month, day, dayPeriod, hour, minute, second, fraction, zoneName, dateStyle, timeStyle, needDefaults, hc, i, request, pattern, tokens, keys;
        var resolvedFields = {}, t;
        options = options === undefined ? OBJECT_CREATE(null) : toObject(options);
        getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', WHO);
        calendar = getOption(options, 'calendar', 'string', undefined, undefined, WHO);
        digitsTag(calendar, 'calendar');
        numberingSystem = getOption(options, 'numberingSystem', 'string', undefined, undefined, WHO);
        digitsTag(numberingSystem, 'numberingSystem');
        hour12 = getOption(options, 'hour12', 'boolean', undefined, undefined, WHO);
        hourCycle = getOption(options, 'hourCycle', 'string', ['h11', 'h12', 'h23', 'h24'], undefined, WHO);
        if (hour12 !== undefined) hourCycle = undefined;
        resolved = resolveLocale(requested, ['ca', 'hc', 'nu']);
        data = resolved.data;
        zone = makeZone(options.timeZone);
        weekday = getOption(options, 'weekday', 'string', ['narrow', 'short', 'long'], undefined, WHO);
        era = getOption(options, 'era', 'string', ['narrow', 'short', 'long'], undefined, WHO);
        year = getOption(options, 'year', 'string', ['2-digit', 'numeric'], undefined, WHO);
        month = getOption(options, 'month', 'string', ['2-digit', 'numeric', 'narrow', 'short', 'long'], undefined, WHO);
        day = getOption(options, 'day', 'string', ['2-digit', 'numeric'], undefined, WHO);
        dayPeriod = getOption(options, 'dayPeriod', 'string', ['narrow', 'short', 'long'], undefined, WHO);
        hour = getOption(options, 'hour', 'string', ['2-digit', 'numeric'], undefined, WHO);
        minute = getOption(options, 'minute', 'string', ['2-digit', 'numeric'], undefined, WHO);
        second = getOption(options, 'second', 'string', ['2-digit', 'numeric'], undefined, WHO);
        fraction = getNumberOption(options, 'fractionalSecondDigits', 1, 3, undefined);
        zoneName = getOption(options, 'timeZoneName', 'string', ['short', 'long', 'shortOffset', 'longOffset', 'shortGeneric', 'longGeneric'], undefined, WHO);
        getOption(options, 'formatMatcher', 'string', ['basic', 'best fit'], 'best fit', WHO);
        dateStyle = getOption(options, 'dateStyle', 'string', ['full', 'long', 'medium', 'short'], undefined, WHO);
        timeStyle = getOption(options, 'timeStyle', 'string', ['full', 'long', 'medium', 'short'], undefined, WHO);

        // The fields asked for, with the defaults of the method; a style takes no field.
        if (dateStyle !== undefined || timeStyle !== undefined) {
          if (weekday !== undefined || era !== undefined || year !== undefined || month !== undefined || day !== undefined || dayPeriod !== undefined ||
              hour !== undefined || minute !== undefined || second !== undefined || fraction !== undefined || zoneName !== undefined) throw new TypeError('Invalid option : option');
          if (required === 'date' && timeStyle !== undefined) throw new TypeError('Invalid option : timeStyle');
          if (required === 'time' && dateStyle !== undefined) throw new TypeError('Invalid option : dateStyle');
        } else {
          needDefaults = true;
          if ((required === 'date' || required === 'any') && (weekday !== undefined || year !== undefined || month !== undefined || day !== undefined)) needDefaults = false;
          if ((required === 'time' || required === 'any') && (dayPeriod !== undefined || hour !== undefined || minute !== undefined || second !== undefined || fraction !== undefined)) needDefaults = false;
          if (needDefaults && (defaults === 'date' || defaults === 'all')) { year = 'numeric'; month = 'numeric'; day = 'numeric'; }
          if (needDefaults && (defaults === 'time' || defaults === 'all')) { hour = 'numeric'; minute = 'numeric'; second = 'numeric'; }
        }

        // The hour cycle: the option, else the extension's, else the locale's.
        hc = hour12 !== undefined ? (hour12 ? data.hourCycle12 : data.hourCycle24) : hourCycle !== undefined ? hourCycle : resolved.keys.hc !== undefined ? resolved.keys.hc : data.hourCycle;

        // The pattern.
        if (dateStyle !== undefined || timeStyle !== undefined) {
          pattern = dateStyle !== undefined ? data.dates.dateStyles[dateStyle] : '';
          if (timeStyle !== undefined) {
            extra = styleTimePattern(data, timeStyle, hc);
            pattern = dateStyle !== undefined ? data.dates.dateTime[dateStyle].replace(/\{([01])\}/g, function (m, d) { return d === '0' ? extra : pattern; }) : extra;
          }
        } else {
          request = {};
          if (weekday !== undefined) request.E = { c: 'E', n: weekday === 'long' ? 4 : weekday === 'narrow' ? 5 : 3 };
          if (era !== undefined) request.G = { c: 'G', n: era === 'long' ? 4 : era === 'narrow' ? 5 : 1 };
          if (year !== undefined) request.y = { c: 'y', n: year === '2-digit' ? 2 : 1 };
          if (month !== undefined) request.M = { c: 'M', n: month === '2-digit' ? 2 : month === 'numeric' ? 1 : month === 'short' ? 3 : month === 'long' ? 4 : 5 };
          if (day !== undefined) request.d = { c: 'd', n: day === '2-digit' ? 2 : 1 };
          if (hour !== undefined) request.h = { c: hc === 'h11' || hc === 'h12' ? 'h' : 'H', n: hour === '2-digit' ? 2 : 1 };
          if (minute !== undefined) request.m = { c: 'm', n: minute === '2-digit' ? 2 : 1 };
          if (second !== undefined) request.s = { c: 's', n: second === '2-digit' ? 2 : 1 };
          if (fraction !== undefined) request.S = { c: 'S', n: fraction };
          if (zoneName !== undefined) request.z = { c: zoneName === 'short' || zoneName === 'long' ? 'z' : zoneName.indexOf('Offset') >= 0 ? 'O' : 'v', n: zoneName.indexOf('short') === 0 ? 1 : 4 };
          pattern = buildPattern(data, request);
        }
        pattern = mapFields(pattern, function (c, n) { return repeat(slotOf(c) === 'h' ? HOUR_SYMBOL[hc] : c, n); });
        tokens = parseTokens(pattern);
        for (i = 0; i < tokens.length; i++) {
          t = tokens[i];
          switch (t.c) {
            case 'G': resolvedFields.era = t.n === 4 ? 'long' : t.n === 5 ? 'narrow' : 'short'; break;
            case 'y': resolvedFields.year = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 'M': case 'L': resolvedFields.month = t.n === 1 ? 'numeric' : t.n === 2 ? '2-digit' : t.n === 3 ? 'short' : t.n === 4 ? 'long' : 'narrow'; break;
            case 'E': case 'e': case 'c': resolvedFields.weekday = t.n === 4 ? 'long' : t.n >= 5 ? 'narrow' : 'short'; break;
            case 'd': resolvedFields.day = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 'h': case 'H': case 'K': case 'k':
              resolvedFields.hour = t.n === 2 ? '2-digit' : 'numeric';
              resolvedFields.hourCycle = t.c === 'h' ? 'h12' : t.c === 'K' ? 'h11' : t.c === 'H' ? 'h23' : 'h24';
              break;
            case 'm': resolvedFields.minute = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 's': resolvedFields.second = t.n === 2 ? '2-digit' : 'numeric'; break;
            case 'S': resolvedFields.fractionalSecondDigits = t.n; break;
            case 'z': resolvedFields.timeZoneName = t.n >= 4 ? 'long' : 'short'; break;
            case 'O': resolvedFields.timeZoneName = t.n >= 4 ? 'longOffset' : 'shortOffset'; break;
            case 'v': resolvedFields.timeZoneName = t.n >= 4 ? 'longGeneric' : 'shortGeneric'; break;
          }
        }

        // The locale as resolved: the keywords of the extension that no option overrides.
        keys = [];
        if (resolved.keys.ca !== undefined && (calendar === undefined || calendar === resolved.keys.ca)) keys.push('ca-' + resolved.keys.ca);
        if (resolved.keys.hc !== undefined && resolved.keys.hc === hc) keys.push('hc-' + resolved.keys.hc);
        if (resolved.keys.nu !== undefined && (numberingSystem === undefined || numberingSystem === resolved.keys.nu)) keys.push('nu-' + resolved.keys.nu);
        return {
          data: data,
          locale: resolved.base + (keys.length > 0 ? '-u-' + keys.join('-') : ''),
          zone: zone,
          tokens: tokens,
          fields: resolvedFields,
          dateStyle: dateStyle,
          timeStyle: timeStyle,
          bound: null
        };
      }
      // The time value of a date argument (the current time for undefined), cut as TimeClip does.
      function clipTime(date) {
        var t = date === undefined ? DATE_NOW() : Number(date);
        if (t !== t || MATH_ABS(t) > 8.64e15) throw new RangeError('Invalid time value');
        return t < 0 ? -MATH_FLOOR(-t) : MATH_FLOOR(t);
      }
      function formatParts(state, t) {
        var f = dateFields(t, zoneOffset(state.zone, t)), parts = [], i, token, text, type, last;
        for (i = 0; i < state.tokens.length; i++) {
          token = state.tokens[i];
          if (token.c === '') {
            text = token.v;
            type = 'literal';
          } else {
            text = fieldText(state.data, f, state.zone, token.c, token.n);
            type = PART_TYPE[token.c] || 'literal';
          }
          last = parts.length > 0 ? parts[parts.length - 1] : null;
          if (type === 'literal' && last !== null && last.type === 'literal') last.value += text;
          else parts.push({ type: type, value: text });
        }
        return parts;
      }
      function formatTime(state, t) {
        var parts = formatParts(state, t), out = '', i;
        for (i = 0; i < parts.length; i++) out += parts[i].value;
        return out;
      }
      function dtfState(object, method) {
        var state = WEAK_MAP_GET(DTF_STATE, object);
        if (state === undefined) throw new TypeError('Method ' + WHO + '.prototype.' + method + ' called on incompatible receiver ' + String(object));
        return state;
      }
      function DateTimeFormat() {
        var self = new.target ? this : OBJECT_CREATE(DateTimeFormat.prototype);
        WEAK_MAP_SET(DTF_STATE, self, createState(arguments[0], arguments[1], 'any', 'date'));
        return self;
      }
      tag(DateTimeFormat, 'Intl.DateTimeFormat');
      hidden(DateTimeFormat, 'supportedLocalesOf', supportedLocalesOf);
      (function () {
        // format is a getter of a function bound to the format.
        var formatGetter = function () {
          var state = dtfState(this, 'format');
          if (state.bound === null) state.bound = function (date) { return formatTime(state, clipTime(date)); };
          return state.bound;
        };
        OBJECT_DEFINE_PROPERTY(formatGetter, 'name', { __proto__: null, value: 'get format' });
        OBJECT_DEFINE_PROPERTY(DateTimeFormat.prototype, 'format', { __proto__: null, get: formatGetter, configurable: true, enumerable: false });
      })();
      hidden(DateTimeFormat.prototype, 'formatToParts', function formatToParts(date) {
        return formatParts(dtfState(this, 'formatToParts'), clipTime(date));
      });
      hidden(DateTimeFormat.prototype, 'resolvedOptions', function resolvedOptions() {
        var state = dtfState(this, 'resolvedOptions'), f = state.fields, o = {}, keys = ['weekday', 'era', 'year', 'month', 'day', 'hour', 'minute', 'second', 'fractionalSecondDigits', 'timeZoneName'], i;
        o.locale = state.locale;
        o.calendar = 'gregory';
        o.numberingSystem = 'latn';
        o.timeZone = state.zone.id;
        if (f.hourCycle !== undefined) {
          o.hourCycle = f.hourCycle;
          o.hour12 = f.hourCycle === 'h11' || f.hourCycle === 'h12';
        }
        if (state.dateStyle !== undefined || state.timeStyle !== undefined) {
          if (state.dateStyle !== undefined) o.dateStyle = state.dateStyle;
          if (state.timeStyle !== undefined) o.timeStyle = state.timeStyle;
        } else {
          for (i = 0; i < keys.length; i++) if (f[keys[i]] !== undefined) o[keys[i]] = f[keys[i]];
        }
        return o;
      });

      // Date.prototype.toLocale*String over the same formats.
      function dateToLocale(date, locales, options, required, defaults) {
        var t = DATE_VALUE(date);
        if (t !== t) return 'Invalid Date';
        return formatTime(createState(locales, options, required, defaults), t);
      }
      function toLocaleString() { return dateToLocale(this, arguments[0], arguments[1], 'any', 'all'); }
      function toLocaleDateString() { return dateToLocale(this, arguments[0], arguments[1], 'date', 'date'); }
      function toLocaleTimeString() { return dateToLocale(this, arguments[0], arguments[1], 'time', 'time'); }
      hidden(Date.prototype, 'toLocaleString', toLocaleString);
      hidden(Date.prototype, 'toLocaleDateString', toLocaleDateString);
      hidden(Date.prototype, 'toLocaleTimeString', toLocaleTimeString);

      // ---- The other formats, which do not follow the locale yet
      function intlType(name, methods) {
        var C = function () {
          var l = arguments[0], o = arguments[1];
          if (!(this instanceof C)) return new C(l, o);
          hidden(this, '_l', resolveLocale(canonicalizeLocaleList(l), []).base);
          hidden(this, '_o', o || {});
        };
        OBJECT_DEFINE_PROPERTY(C, 'name', { __proto__: null, value: name });
        Object.keys(methods).forEach(function (k) { hidden(C.prototype, k, methods[k]); });
        hidden(C, 'supportedLocalesOf', supportedLocalesOf);
        return C;
      }
      var NumberFormat = intlType('NumberFormat', {
        format: function (n) { return Number(n).toLocaleString(this._l, this._o); },
        formatToParts: function (n) { return [{ type: 'integer', value: this.format(n) }]; },
        resolvedOptions: function () { return { locale: this._l, numberingSystem: 'latn', style: this._o.style || 'decimal' }; }
      });
      var Collator = intlType('Collator', {
        compare: function (a, b) { return String(a).localeCompare(String(b)); },
        resolvedOptions: function () { return { locale: this._l, usage: 'sort', sensitivity: 'variant' }; }
      });
      var PluralRules = intlType('PluralRules', {
        select: function (n) { return n === 1 ? 'one' : 'other'; },
        resolvedOptions: function () { return { locale: this._l }; }
      });
      var RelativeTimeFormat = intlType('RelativeTimeFormat', { format: function (v, unit) { return v + ' ' + unit; } });
      var ListFormat = intlType('ListFormat', { format: function (list) { return Array.from(list).join(', '); } });
      var Segmenter = intlType('Segmenter', {
        segment: function (s) { s = String(s); return Array.from(s).map(function (c, i) { return { segment: c, index: i, input: s }; }); }
      });
      [['DateTimeFormat', DateTimeFormat], ['NumberFormat', NumberFormat], ['Collator', Collator], ['PluralRules', PluralRules],
        ['RelativeTimeFormat', RelativeTimeFormat], ['ListFormat', ListFormat], ['Segmenter', Segmenter]].forEach(function (p) {
        hidden(Intl_, p[0], p[1]);
      });
      hidden(Intl_, 'getCanonicalLocales', function getCanonicalLocales(locales) { return canonicalizeLocaleList(locales); });
      // The currencies of the standard's list (ISO 4217 codes).
      var CURRENCIES = 'AED AFN ALL AMD ANG AOA ARS AUD AWG AZN BAM BBD BDT BGN BHD BIF BMD BND BOB BRL BSD BTN BWP BYN BZD CAD CDF CHF CLP CNY ' +
        'COP CRC CUC CUP CVE CZK DJF DKK DOP DZD EGP ERN ETB EUR FJD FKP GBP GEL GHS GIP GMD GNF GTQ GYD HKD HNL HRK HTG HUF IDR ' +
        'ILS INR IQD IRR ISK JMD JOD JPY KES KGS KHR KMF KPW KRW KWD KYD KZT LAK LBP LKR LRD LSL LYD MAD MDL MGA MKD MMK MNT MOP ' +
        'MRU MUR MVR MWK MXN MYR MZN NAD NGN NIO NOK NPR NZD OMR PAB PEN PGK PHP PKR PLN PYG QAR RON RSD RUB RWF SAR SBD SCR SDG ' +
        'SEK SGD SHP SLL SOS SRD SSP STN SVC SYP SZL THB TJS TMT TND TOP TRY TTD TWD TZS UAH UGX USD UYU UZS VES VND VUV WST XAF ' +
        'XCD XDR XOF XPF XSU YER ZAR ZMW ZWL';
      hidden(Intl_, 'supportedValuesOf', function supportedValuesOf(key) {
        var zones;
        key = String(key);
        switch (key) {
          case 'calendar': return ['gregory'];
          case 'collation': return [];
          case 'currency': return CURRENCIES.split(' ');
          case 'numberingSystem': return ['latn'];
          case 'timeZone':
            zones = [localZone()];
            if (zones[0] !== 'UTC') zones.push('UTC');
            return zones.sort();
          case 'unit': return [];
        }
        throw new RangeError('Invalid key : ' + key);
      });
      Object.defineProperty(Intl_, Symbol.toStringTag, { value: 'Intl', configurable: true });
      hidden(g, 'Intl', Intl_);
    })();
  }
