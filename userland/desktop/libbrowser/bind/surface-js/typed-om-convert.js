// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The conversions of CSS Typed OM's numeric values (to and toSum), which bring a value to a sum of terms in the
  // canonical units.  It builds on the functions the group "typed-om" keeps in internals; this group keeps no state.
  var core = host.internals('typed-om');
  var units = core.units;
  var unitName = core.unitName;
  var append = core.append;
  var joined = core.joined;
  var rec = core.rec;
  var need = core.need;
  var make = core.make;
  var unitValue = core.unitValue;
  var checked = core.checked;
  var choose = core.choose;
  var clamp = core.clamp;
  var prefix = core.prefix;
  var refuse = core.refuse;
  var count = core.count;

  // The kinds of records, with the values the group "typed-om" gives them.
  var UNIT = 1;
  var SUM = 2;
  var PRODUCT = 4;
  var NEGATE = 8;
  var INVERT = 16;
  var CLAMP = 128;
  var NUMERIC = 255;

  // The sum values of to() and toSum(): a list of terms, each a number and the powers of canonical units.
  function term(value, powers) {
    return { __proto__: null, value: value, units: powers };
  }
  function power(name, exponent) {
    return { __proto__: null, unit: name, power: exponent };
  }
  function find(list, name) {
    var i;
    for (i = 0; i < list.length && list[i].unit !== name; i++) { }
    return i;
  }
  function multiplyUnits(a, b) {
    var all = joined(a, []), kept = [], i, j;
    for (i = 0; i < b.length; i++) {
      j = find(all, b[i].unit);
      if (j === all.length) append(all, b[i]);
      else all[j] = power(b[i].unit, all[j].power + b[i].power);
    }
    for (i = 0; i < all.length; i++) if (all[i].power !== 0) append(kept, all[i]);
    return kept;
  }
  function sameUnits(a, b) {
    var i, j;
    if (a.length !== b.length) return false;
    for (i = 0; i < a.length; i++) {
      j = find(b, a[i].unit);
      if (j === b.length || b[j].power !== a[i].power) return false;
    }
    return true;
  }
  function sumValue(object) {
    var record = rec(object), kind = record.kind, parts = [], out = [], next, list, i, j, k;
    if (kind === UNIT) {
      var entry = units[record.unit];
      return [term(record.value * entry.factor, entry.type === null ? [] : [power(entry.to, 1)])];
    }
    for (i = 0; i < record.values.length; i++) {
      list = sumValue(record.values[i]);
      if (list === null) return null;
      append(parts, list);
    }
    if (kind === SUM) {
      for (i = 0; i < parts.length; i++) {
        for (j = 0; j < parts[i].length; j++) {
          next = parts[i][j];
          for (k = 0; k < out.length && !sameUnits(out[k].units, next.units); k++) { }
          if (k === out.length) append(out, next);
          else out[k] = term(out[k].value + next.value, next.units);
        }
      }
      return out;
    }
    if (kind === NEGATE) {
      for (i = 0; i < parts[0].length; i++) append(out, term(-parts[0][i].value, parts[0][i].units));
      return out;
    }
    if (kind === PRODUCT) {
      out = [term(1, [])];
      for (i = 0; i < parts.length; i++) {
        list = [];
        for (j = 0; j < out.length; j++) {
          for (k = 0; k < parts[i].length; k++)
            append(list, term(out[j].value * parts[i][k].value, multiplyUnits(out[j].units, parts[i][k].units)));
        }
        out = list;
      }
      return out;
    }

    // The others take one term from each value: invert its reciprocal, min, max and clamp the same units.
    for (i = 0; i < parts.length; i++) if (parts[i].length !== 1) return null;
    next = parts[0][0];
    if (kind === INVERT) {
      for (i = 0; i < next.units.length; i++) append(out, power(next.units[i].unit, -next.units[i].power));
      return [term(1 / next.value, out)];
    }
    for (i = 0; i < parts.length; i++) {
      if (!sameUnits(parts[i][0].units, next.units)) return null;
      append(out, parts[i][0].value);
    }
    return [term(kind === CLAMP ? clamp(out) : choose(kind, out), next.units)];
  }
  // A term as a unit and a number, or null when its units are not one unit.
  function single(item) {
    var powers = item.units;
    if (powers.length === 0) return { __proto__: null, unit: 'number', value: item.value };
    if (powers.length === 1 && powers[0].power === 1) return { __proto__: null, unit: powers[0].unit, value: item.value };
    return null;
  }
  function invalidUnit(method) {
    return host.domException('SyntaxError', `${prefix(method, 'CSSNumericValue')}Invalid unit for conversion`);
  }
  // The number a numeric value comes to in the unit name, or null when it does not come to one term of its kind.
  function amount(object, name) {
    var list = sumValue(object), item = null;
    if (list !== null && list.length === 1) item = single(list[0]);
    if (item === null || units[name].to !== units[item.unit].to) return null;
    return item.value / units[name].factor;
  }

  return {
    __proto__: null,
    // What the groups built on the conversions use.
    internals: { __proto__: null, amount: amount },
    CSSNumericValue: {
      __proto__: null,
      to: function (receiver, wanted) {
        need(receiver, NUMERIC);
        if (arguments.length < 2) refuse('to', 'CSSNumericValue', count(1, 0));
        var given = `${wanted}`, name = unitName(given), number;
        if (name === null) throw invalidUnit('to');
        number = amount(receiver, name);
        if (number === null) refuse('to', 'CSSNumericValue', `Cannot convert to ${given}`);
        return unitValue(number, name);
      },
      toSum: function (receiver) {
        need(receiver, NUMERIC);
        var wanted = [], found = [], out = [], list, item, name, total, i, j;
        for (i = 1; i < arguments.length; i++) {
          name = unitName(`${arguments[i]}`);
          if (name === null) throw invalidUnit('toSum');
          append(wanted, name);
        }
        list = sumValue(receiver);
        for (i = 0; list !== null && i < list.length; i++) {
          item = single(list[i]);
          if (item === null) list = null;
          else append(found, item);
        }
        if (list === null) refuse('toSum', 'CSSNumericValue', 'Invalid value for conversion');
        if (wanted.length === 0) {
          // The terms in the order of their units' names.
          for (i = 1; i < found.length; i++) {
            item = found[i];
            for (j = i; j > 0 && item.unit < found[j - 1].unit; j--) found[j] = found[j - 1];
            found[j] = item;
          }
          for (i = 0; i < found.length; i++) append(out, unitValue(found[i].value, found[i].unit));
        } else {
          for (i = 0; i < wanted.length; i++) {
            name = wanted[i];
            total = 0;
            for (j = 0; j < found.length; j++) {
              if (found[j] === null || units[found[j].unit].to !== units[name].to) continue;
              total += found[j].value / units[name].factor;
              found[j] = null;
            }
            append(out, unitValue(total, name));
          }
          for (j = 0; j < found.length; j++)
            if (found[j] !== null) refuse('toSum', 'CSSNumericValue', 'There were leftover terms that were not converted');
        }
        return make('CSSMathSum', checked(SUM, out, 'toSum', 'CSSNumericValue'));
      }
    }
  };
})
