// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The locale data of French, which bind/prelude/intl.js reads (see en.js for the form).
({
  regions: 'BE BF BI BJ BL CA CD CF CG CH CI CM DJ DZ FR GA GF GN GP GQ HT KM LU MA MC MF MG ML MQ MR MU NC NE PF PM RE RW SC SN SY TD TG TN VU WF YT',
  hourCycle: 'h23',
  hourCycle12: 'h12',
  hourCycle24: 'h23',
  dates: {
    months: {
      long: ['janvier', 'février', 'mars', 'avril', 'mai', 'juin', 'juillet', 'août', 'septembre', 'octobre', 'novembre', 'décembre'],
      short: ['janv.', 'févr.', 'mars', 'avr.', 'mai', 'juin', 'juil.', 'août', 'sept.', 'oct.', 'nov.', 'déc.'],
      narrow: ['J', 'F', 'M', 'A', 'M', 'J', 'J', 'A', 'S', 'O', 'N', 'D']
    },
    weekdays: {
      long: ['dimanche', 'lundi', 'mardi', 'mercredi', 'jeudi', 'vendredi', 'samedi'],
      short: ['dim.', 'lun.', 'mar.', 'mer.', 'jeu.', 'ven.', 'sam.'],
      narrow: ['D', 'L', 'M', 'M', 'J', 'V', 'S']
    },
    dayPeriods: { am: 'AM', pm: 'PM' },
    eras: { long: ['avant Jésus-Christ', 'après Jésus-Christ'], short: ['av. J.-C.', 'ap. J.-C.'], narrow: ['av. J.-C.', 'ap. J.-C.'] },
    dateStyles: { full: 'EEEE d MMMM y', long: 'd MMMM y', medium: 'd MMM y', short: 'dd/MM/y' },
    timeStyles: { full: 'HH:mm:ss zzzz', long: 'HH:mm:ss z', medium: 'HH:mm:ss', short: 'HH:mm' },
    dateTime: { full: "{1} 'à' {0}", long: "{1} 'à' {0}", medium: '{1}, {0}', short: '{1} {0}' },
    skeletons: {
      G: 'G', y: 'y', M: 'L', E: 'ccc', d: 'd',
      Gy: 'y G', GyMd: 'dd/MM/y G', GyMMM: 'MMM y G', GyMMMd: 'd MMM y G', GyMMMEd: 'E d MMM y G',
      yM: 'MM/y', yMd: 'dd/MM/y', yMEd: 'E dd/MM/y', yMMM: 'MMM y', yMMMd: 'd MMM y', yMMMEd: 'E d MMM y', yMMMM: 'MMMM y',
      Md: 'dd/MM', MEd: 'E dd/MM', MMM: 'LLL', MMMd: 'd MMM', MMMEd: 'E d MMM', MMMMd: 'd MMMM',
      Ed: 'E d',
      h: 'h a', H: "HH 'h'", m: 'm', s: 's', S: 'S', z: 'z',
      hm: 'h:mm a', Hm: 'H:mm', hms: 'h:mm:ss a', Hms: 'HH:mm:ss', ms: 'mm:ss',
      Ehm: 'E h:mm a', EHm: 'E HH:mm', Ehms: 'E h:mm:ss a', EHms: 'E HH:mm:ss', Eh: 'E h a'
    },
    fieldNames: { G: 'ère', y: 'année', M: 'mois', E: 'jour de la semaine', d: 'jour', h: 'heure', H: 'heure', m: 'minute', s: 'seconde', S: 'fraction de seconde', z: 'fuseau horaire' }
  },
  zones: {
    gmt: 'UTC{0}',
    gmtZero: 'UTC',
    // The minus sign of an offset.
    minus: '−',
    utcShort: 'UTC',
    utcLong: 'temps universel coordonné',
    zeroShort: 'UTC+0',
    zeroLong: 'temps moyen de Greenwich',
    short: {},
    long: {
      'alaska': ['heure normale de l’Alaska', 'heure d’été de l’Alaska'],
      'australian-eastern': ['heure normale de l’Est de l’Australie', 'heure d’été de l’Est de l’Australie'],
      'australian-western': ['heure normale de l’Ouest de l’Australie', 'heure d’été de l’Ouest de l’Australie'],
      'brasilia': ['heure normale de Brasilia', 'heure d’été de Brasilia'],
      'central': ['heure normale du centre nord-américain', 'heure d’été du centre nord-américain'],
      'central-european': ['heure normale d’Europe centrale', 'heure d’été d’Europe centrale'],
      'china': ['heure normale de la Chine', 'heure d’été de Chine'],
      'eastern': ['heure normale de l’Est nord-américain', 'heure d’été de l’Est nord-américain'],
      'eastern-european': ['heure normale d’Europe de l’Est', 'heure d’été d’Europe de l’Est'],
      'gulf': ['heure du Golfe', 'heure d’été du Golfe'],
      'hawaii': ['heure normale d’Hawaii - Aléoutiennes', 'heure d’été d’Hawaii - Aléoutiennes'],
      'hong-kong': ['heure normale de Hong Kong', 'heure d’été de Hong Kong'],
      'india': ['heure de l’Inde', 'heure d’été de l’Inde'],
      'indochina': ['heure d’Indochine', 'heure d’Indochine'],
      'japan': ['heure normale du Japon', 'heure d’été du Japon'],
      'korea': ['heure normale de la Corée', 'heure d’été de Corée'],
      'london': ['heure moyenne de Greenwich', 'heure d’été britannique'],
      'moscow': ['heure normale de Moscou', 'heure d’été de Moscou'],
      'mountain': ['heure normale des Rocheuses', 'heure d’été des Rocheuses'],
      'new-zealand': ['heure normale de la Nouvelle-Zélande', 'heure d’été de la Nouvelle-Zélande'],
      'pacific': ['heure normale du Pacifique nord-américain', 'heure d’été du Pacifique nord-américain'],
      'singapore': ['heure de Singapour', 'heure d’été de Singapour'],
      'south-africa': ['heure normale d’Afrique méridionale', 'heure d’été d’Afrique méridionale'],
      'taipei': ['heure normale de Taipei', 'heure d’été de Taipei']
    }
  },
  numbers: {
    decimal: ',',
    group: '\u202f',
    minus: '-',
    plus: '+',
    percent: '%',
    exponent: 'E',
    nan: 'NaN',
    infinity: '\u221e',
    minimumGroupingDigits: 1,
    patterns: { decimal: '#,##0.###', percent: '#,##0\u00a0%', currency: '#,##0.00\u00a0\u00a4', accounting: '#,##0.00\u00a0\u00a4;(#,##0.00\u00a0\u00a4)' },
    currencyName: '{0} {1}',
    compactShort: [[3, '0\u00a0k'], [6, '0\u00a0M'], [9, '0\u00a0Md'], [12, '0\u00a0Bn']],
    compactLong: [
      [3, { one: '0 millier', other: '0 mille' }], [6, { one: '0 million', other: '0 millions' }],
      [9, { one: '0 milliard', other: '0 milliards' }], [12, { one: '0 billion', other: '0 billions' }]
    ]
  },
  currencies: {
    symbols: {
      AUD: '$AU', BRL: 'R$', CAD: '$CA', CNY: 'CNY', EUR: '€', GBP: '£GB', HKD: 'HKD', ILS: '₪', INR: '₹', JPY: 'JPY', KRW: '₩', MXN: '$MX', NZD: '$NZ',
      SGD: '$SG', TWD: 'TWD', USD: '$US', VND: '₫', XAF: 'FCFA', XCD: 'XCD', XOF: 'F\u202fCFA', XPF: 'FCFP'
    },
    narrow: { USD: '$', EUR: '€', GBP: '£', JPY: '¥', CNY: '¥', CAD: '$', AUD: '$', CHF: 'CHF', INR: '₹', KRW: '₩', MXN: '$', BRL: 'R$', HKD: '$', NZD: '$', SGD: '$', TWD: 'NT$', RUB: '₽', SEK: 'kr' },
    names: {
      AUD: ['dollar australien', 'dollars australiens'], BRL: ['réal brésilien', 'réals brésiliens'], CAD: ['dollar canadien', 'dollars canadiens'],
      CHF: ['franc suisse', 'francs suisses'], CNY: ['yuan renminbi chinois', 'yuans renminbi chinois'], EUR: ['euro', 'euros'],
      GBP: ['livre sterling', 'livres sterling'], HKD: ['dollar de Hong Kong', 'dollars de Hong Kong'], INR: ['roupie indienne', 'roupies indiennes'],
      JPY: ['yen japonais', 'yens japonais'], KRW: ['won sud-coréen', 'wons sud-coréens'], MXN: ['peso mexicain', 'pesos mexicains'],
      NZD: ['dollar néo-zélandais', 'dollars néo-zélandais'], RUB: ['rouble russe', 'roubles russes'], SEK: ['couronne suédoise', 'couronnes suédoises'],
      SGD: ['dollar de Singapour', 'dollars de Singapour'], TWD: ['nouveau dollar taïwanais', 'nouveaux dollars taïwanais'],
      USD: ['dollar des États-Unis', 'dollars des États-Unis']
    }
  },
  plurals: {
    cardinalCategories: ['one', 'many', 'other'],
    ordinalCategories: ['one', 'other'],
    cardinal: function (o) {
      if (o.i === 0 || o.i === 1) return 'one';
      if (o.e === 0 && o.v === 0 && o.i % 1000000 === 0 || o.e !== 0 && (o.e < 0 || o.e > 5)) return 'many';
      return 'other';
    },
    ordinal: function (o) { return o.n === 1 ? 'one' : 'other'; },
    range: function (a, b) { return a === 'one' && b === 'one' ? 'one' : b === 'many' ? 'many' : 'other'; }
  },
  list: {
    conjunction: { long: ['{0} et {1}', '{0}, {1}', '{0} et {1}'], short: ['{0} et {1}', '{0}, {1}', '{0} et {1}'], narrow: ['{0}, {1}', '{0}, {1}', '{0}, {1}'] },
    disjunction: { long: ['{0} ou {1}', '{0}, {1}', '{0} ou {1}'], short: ['{0} ou {1}', '{0}, {1}', '{0} ou {1}'], narrow: ['{0} ou {1}', '{0}, {1}', '{0} ou {1}'] },
    unit: { long: ['{0} et {1}', '{0}, {1}', '{0} et {1}'], short: ['{0} et {1}', '{0}, {1}', '{0} et {1}'], narrow: ['{0} {1}', '{0} {1}', '{0} {1}'] }
  },
  units: {
    per: ['{0} par {1}', '{0}/{1}', '{0}/{1}'],
    perUnit: { 'second': ['{0} par seconde', '{0}/s', '{0}/s'] },
    names: {
      'acre': [['{0}\u00a0acre anglo-saxonne', '{0}\u00a0acres anglo-saxonnes'], '{0}\u202fac', '{0}ac'],
      'bit': [['{0}\u00a0bit', '{0}\u00a0bits'], '{0}\u202fbit', '{0}bit'],
      'byte': [['{0}\u00a0octet', '{0}\u00a0octets'], '{0}\u202fo', '{0}o'],
      'celsius': [['{0}\u00a0degré Celsius', '{0}\u00a0degrés Celsius'], '{0}\u202f°C', '{0}°C'],
      'centimeter': [['{0}\u00a0centimètre', '{0}\u00a0centimètres'], '{0}\u202fcm', '{0}cm'],
      'day': [['{0}\u00a0jour', '{0}\u00a0jours'], '{0}\u202fj', '{0}j'],
      'degree': [['{0}\u00a0degré', '{0}\u00a0degrés'], '{0}°', '{0}°'],
      'fahrenheit': [['{0}\u00a0degré Fahrenheit', '{0}\u00a0degrés Fahrenheit'], '{0}\u202f°F', '{0}°F'],
      'fluid-ounce': [['{0} once liquide', '{0} onces liquides'], '{0} fl oz', '{0}fl oz'],
      'foot': [['{0}\u00a0pied', '{0}\u00a0pieds'], '{0}\u202fpi', '{0}′'],
      'gallon': [['{0} gallon', '{0} gallons'], '{0} gal', '{0}gal'],
      'gigabit': [['{0}\u00a0gigabit', '{0}\u00a0gigabits'], '{0}\u202fGbit', '{0}Gbit'],
      'gigabyte': [['{0}\u00a0gigaoctet', '{0}\u00a0gigaoctets'], '{0}\u202fGo', '{0}Go'],
      'gram': [['{0}\u00a0gramme', '{0}\u00a0grammes'], '{0}\u202fg', '{0}g'],
      'hectare': [['{0}\u00a0hectare', '{0}\u00a0hectares'], '{0}\u202fha', '{0}ha'],
      'hour': [['{0}\u00a0heure', '{0}\u00a0heures'], '{0}\u202fh', '{0}h'],
      'inch': [['{0}\u00a0pouce', '{0}\u00a0pouces'], '{0}\u202fpo', '{0}″'],
      'kilobit': [['{0}\u00a0kilobit', '{0}\u00a0kilobits'], '{0}\u202fkbit', '{0}kbit'],
      'kilobyte': [['{0}\u00a0kilooctet', '{0}\u00a0kilooctets'], '{0}\u202fko', '{0}ko'],
      'kilogram': [['{0}\u00a0kilogramme', '{0}\u00a0kilogrammes'], '{0}\u202fkg', '{0}kg'],
      'kilometer': [['{0}\u00a0kilomètre', '{0}\u00a0kilomètres'], '{0}\u202fkm', '{0}km'],
      'kilometer-per-hour': [['{0}\u00a0kilomètre par heure', '{0}\u00a0kilomètres par heure'], '{0}\u202fkm/h', '{0}km/h'],
      'liter': [['{0}\u00a0litre', '{0}\u00a0litres'], '{0}\u202fl', '{0}l'],
      'megabit': [['{0}\u00a0mégabit', '{0}\u00a0mégabits'], '{0}\u202fMbit', '{0}Mbit'],
      'megabyte': [['{0}\u00a0mégaoctet', '{0}\u00a0mégaoctets'], '{0}\u202fMo', '{0}Mo'],
      'meter': [['{0}\u00a0mètre', '{0}\u00a0mètres'], '{0}\u202fm', '{0}m'],
      'microsecond': [['{0}\u00a0microseconde', '{0}\u00a0microsecondes'], '{0}\u202fμs', '{0}μs'],
      'mile': [['{0}\u00a0mile', '{0}\u00a0miles'], '{0}\u202fmi', '{0}mi'],
      'mile-per-hour': [['{0}\u00a0mile par heure', '{0}\u00a0miles par heure'], '{0}\u202fmi/h', '{0}\u202fmi/h'],
      'mile-scandinavian': [['{0}\u00a0mille scandinave', '{0}\u00a0milles scandinaves'], '{0}\u202fsmi', '{0}\u202fsmi'],
      'milliliter': [['{0} millilitre', '{0} millilitres'], '{0} ml', '{0}ml'],
      'millimeter': [['{0}\u00a0millimètre', '{0}\u00a0millimètres'], '{0}\u202fmm', '{0}mm'],
      'millisecond': [['{0}\u00a0milliseconde', '{0}\u00a0millisecondes'], '{0}\u202fms', '{0}ms'],
      'minute': [['{0} minute', '{0} minutes'], '{0}\u00a0min', '{0}min'],
      'month': [['{0}\u00a0mois', '{0}\u00a0mois'], '{0}\u202fm.', '{0}m.'],
      'nanosecond': [['{0}\u00a0nanoseconde', '{0}\u00a0nanosecondes'], '{0}\u202fns', '{0}ns'],
      'ounce': [['{0}\u00a0once', '{0}\u00a0onces'], '{0}\u202foz', '{0}oz'],
      'percent': [['{0} pour cent', '{0} pour cent'], '{0}\u00a0%', '{0}\u00a0%'],
      'petabyte': [['{0}\u00a0pétaoctet', '{0}\u00a0pétaoctets'], '{0}\u202fPo', '{0}Po'],
      'pound': [['{0}\u00a0livre', '{0}\u00a0livres'], '{0}\u202flb', '{0}lb'],
      'second': [['{0}\u00a0seconde', '{0}\u00a0secondes'], '{0}\u202fs', '{0}s'],
      'stone': [['{0} stone', '{0} stones'], '{0} st', '{0} st'],
      'terabit': [['{0}\u00a0térabit', '{0}\u00a0térabits'], '{0}\u202fTbit', '{0}Tbit'],
      'terabyte': [['{0}\u00a0téraoctet', '{0}\u00a0téraoctets'], '{0}\u202fTo', '{0}To'],
      'week': [['{0}\u00a0semaine', '{0}\u00a0semaines'], '{0}\u202fsem.', '{0}sem.'],
      'yard': [['{0}\u00a0yard', '{0}\u00a0yards'], '{0}\u202fyd', '{0}yd'],
      'liter-per-kilometer': [['{0} litre au kilomètre', '{0} litres au kilomètre'], '{0}\u202fl/km', '{0}l/km'],
      'year': [['{0}\u00a0an', '{0} ans'], ['{0}\u00a0an', '{0}\u00a0ans'], '{0}a'],
      'year': [['{0}\u00a0an', '{0}\u00a0ans'], ['{0}\u00a0an', '{0}\u00a0ans'], '{0}a']
    }
  },
  relative: {
    second: {
      long: ['dans {0} seconde', 'dans {0} secondes', 'il y a {0} seconde', 'il y a {0} secondes', { 0: 'maintenant' }],
      short: ['dans {0}\u00a0s', 'dans {0}\u00a0s', 'il y a {0}\u00a0s', 'il y a {0}\u00a0s', { 0: 'maintenant' }],
      narrow: ['+{0} s', '+{0} s', '-{0} s', '-{0} s', { 0: 'maintenant' }]
    },
    minute: {
      long: ['dans {0} minute', 'dans {0} minutes', 'il y a {0} minute', 'il y a {0} minutes', { 0: 'cette minute-ci' }],
      short: ['dans {0}\u00a0min', 'dans {0}\u00a0min', 'il y a {0}\u00a0min', 'il y a {0}\u00a0min', { 0: 'cette minute-ci' }],
      narrow: ['+{0} min', '+{0} min', '-{0} min', '-{0} min', { 0: 'cette minute-ci' }]
    },
    hour: {
      long: ['dans {0} heure', 'dans {0} heures', 'il y a {0} heure', 'il y a {0} heures', { 0: 'cette heure-ci' }],
      short: ['dans {0}\u00a0h', 'dans {0}\u00a0h', 'il y a {0}\u00a0h', 'il y a {0}\u00a0h', { 0: 'cette heure-ci' }],
      narrow: ['+{0} h', '+{0} h', '-{0} h', '-{0} h', { 0: 'cette heure-ci' }]
    },
    day: {
      long: ['dans {0} jour', 'dans {0} jours', 'il y a {0} jour', 'il y a {0} jours', { '-2': 'avant-hier', '-1': 'hier', 0: 'aujourd’hui', 1: 'demain', 2: 'après-demain' }],
      short: ['dans {0}\u00a0j', 'dans {0}\u00a0j', 'il y a {0}\u00a0j', 'il y a {0}\u00a0j', { '-2': 'avant-hier', '-1': 'hier', 0: 'aujourd’hui', 1: 'demain', 2: 'après-demain' }],
      narrow: ['+{0} j', '+{0} j', '-{0} j', '-{0} j', { '-2': 'avant-hier', '-1': 'hier', 0: 'aujourd’hui', 1: 'demain', 2: 'après-demain' }]
    },
    week: {
      long: ['dans {0} semaine', 'dans {0} semaines', 'il y a {0} semaine', 'il y a {0} semaines', { '-1': 'la semaine dernière', 0: 'cette semaine', 1: 'la semaine prochaine' }],
      short: ['dans {0} sem.', 'dans {0} sem.', 'il y a {0} sem.', 'il y a {0} sem.', { '-1': 'la semaine dernière', 0: 'cette semaine', 1: 'la semaine prochaine' }],
      narrow: ['+{0} sem.', '+{0} sem.', '-{0} sem.', '-{0} sem.', { '-1': 'la semaine dernière', 0: 'cette semaine', 1: 'la semaine prochaine' }]
    },
    month: {
      long: ['dans {0} mois', 'dans {0} mois', 'il y a {0} mois', 'il y a {0} mois', { '-1': 'le mois dernier', 0: 'ce mois-ci', 1: 'le mois prochain' }],
      short: ['dans {0} m.', 'dans {0} m.', 'il y a {0} m.', 'il y a {0} m.', { '-1': 'le mois dernier', 0: 'ce mois-ci', 1: 'le mois prochain' }],
      narrow: ['+{0} m.', '+{0} m.', '-{0} m.', '-{0} m.', { '-1': 'le mois dernier', 0: 'ce mois-ci', 1: 'le mois prochain' }]
    },
    quarter: {
      long: ['dans {0} trimestre', 'dans {0} trimestres', 'il y a {0} trimestre', 'il y a {0} trimestres', { '-1': 'le trimestre dernier', 0: 'ce trimestre', 1: 'le trimestre prochain' }],
      short: ['dans {0} trim.', 'dans {0} trim.', 'il y a {0} trim.', 'il y a {0} trim.', { '-1': 'le trimestre dernier', 0: 'ce trimestre', 1: 'le trimestre prochain' }],
      narrow: ['+{0} trim.', '+{0} trim.', '-{0} trim.', '-{0} trim.', { '-1': 'le trimestre dernier', 0: 'ce trimestre', 1: 'le trimestre prochain' }]
    },
    year: {
      long: ['dans {0} an', 'dans {0} ans', 'il y a {0} an', 'il y a {0} ans', { '-1': 'l’année dernière', 0: 'cette année', 1: 'l’année prochaine' }],
      short: ['dans {0} a', 'dans {0} a', 'il y a {0} a', 'il y a {0} a', { '-1': 'l’an dernier', 0: 'cette année', 1: 'l’an prochain' }],
      narrow: ['+{0} a', '+{0} a', '-{0} a', '-{0} a', { '-1': 'l’an dernier', 0: 'cette année', 1: 'l’an prochain' }]
    }
  }
})
