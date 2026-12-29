// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The locale data of English, which bind/prelude/intl.js reads (it is one object literal, evaluated when a page first uses the language).
// A pattern is written in the field symbols of UTS #35: G era, y year, M and L month, E and c weekday, d day, a AM or PM, h H K k hour, m minute, s second, S fraction, z O v zone; text in single quotes is literal.
({
  // The regions that have a locale of their own (en-US, en-GB); a locale of any other region resolves to the language alone.
  regions: 'AE AG AI AS AT AU BB BE BI BM BS BW BZ CA CC CH CK CM CX CY DE DG DK DM ER FI FJ FK FM GB GD GG GH GI GM GU GY HK IE IL IM IN IO JE JM KE KI KN KY LC LR LS MG MH MO MP MS MT MU MV MW MY NA NF NG NL NR NU NZ PG PH PK PN PR PW RW SB SC SD SE SG SH SI SL SS SX SZ TC TK TO TT TV TZ UG UM US VC VG VI VU WS ZA ZM ZW',
  // The hour cycle of a locale without the option, and the ones hour12: true and hour12: false stand for.
  hourCycle: 'h12',
  hourCycle12: 'h12',
  hourCycle24: 'h23',
  dates: {
    months: {
      long: ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'],
      short: ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'],
      narrow: ['J', 'F', 'M', 'A', 'M', 'J', 'J', 'A', 'S', 'O', 'N', 'D']
    },
    // From Sunday.
    weekdays: {
      long: ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'],
      short: ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'],
      narrow: ['S', 'M', 'T', 'W', 'T', 'F', 'S']
    },
    dayPeriods: { am: 'AM', pm: 'PM' },
    // Before the common era, then the common era.
    eras: { long: ['Before Christ', 'Anno Domini'], short: ['BC', 'AD'], narrow: ['B', 'A'] },
    dateStyles: { full: 'EEEE, MMMM d, y', long: 'MMMM d, y', medium: 'MMM d, y', short: 'M/d/yy' },
    timeStyles: { full: 'h:mm:ss a zzzz', long: 'h:mm:ss a z', medium: 'h:mm:ss a', short: 'h:mm a' },
    // How a date and a time join: {1} is the date and {0} the time.
    dateTime: { full: "{1} 'at' {0}", long: "{1} 'at' {0}", medium: '{1}, {0}', short: '{1}, {0}' },
    // The patterns of the combinations of fields (a skeleton lists the fields it holds, by the symbols above).
    skeletons: {
      G: 'G', y: 'y', M: 'L', E: 'ccc', d: 'd',
      Gy: 'y G', GyMd: 'M/d/y G', GyMMM: 'MMM y G', GyMMMd: 'MMM d, y G', GyMMMEd: 'E, MMM d, y G',
      yM: 'M/y', yMd: 'M/d/y', yMEd: 'E, M/d/y', yMMM: 'MMM y', yMMMd: 'MMM d, y', yMMMEd: 'E, MMM d, y', yMMMM: 'MMMM y',
      Md: 'M/d', MEd: 'E, M/d', MMM: 'LLL', MMMd: 'MMM d', MMMEd: 'E, MMM d', MMMMd: 'MMMM d',
      Ed: 'd E',
      h: 'h a', H: 'HH', m: 'm', s: 's', S: 'S', z: 'z',
      hm: 'h:mm a', Hm: 'HH:mm', hms: 'h:mm:ss a', Hms: 'HH:mm:ss', ms: 'mm:ss',
      hmv: 'h:mm a v', Hmv: 'HH:mm v', hmsv: 'h:mm:ss a v', Hmsv: 'HH:mm:ss v', hv: 'h a v', Hv: 'HH v',
      Ehm: 'E h:mm a', EHm: 'E HH:mm', Ehms: 'E h:mm:ss a', EHms: 'E HH:mm:ss', Eh: 'E h a'
    },
    // The names of the fields that a pattern appended to another one is told by.
    fieldNames: { G: 'era', y: 'year', M: 'month', E: 'day of the week', d: 'day', h: 'hour', H: 'hour', m: 'minute', s: 'second', S: 'fractional second', z: 'time zone' }
  },
  zones: {
    // The offset from UTC: the pattern of the name of a zone given as an offset, short and long, then the name of zero.
    gmt: 'GMT{0}',
    gmtZero: 'GMT',
    utcShort: 'UTC',
    utcLong: 'Coordinated Universal Time',
    zeroShort: 'GMT',
    zeroLong: 'Greenwich Mean Time',
    // The names of the metazones: [standard, daylight saving].  A zone without a short name is written as its offset.
    short: {
      'eastern': ['EST', 'EDT'], 'central': ['CST', 'CDT'], 'mountain': ['MST', 'MDT'], 'pacific': ['PST', 'PDT'],
      'alaska': ['AKST', 'AKDT'], 'hawaii': ['HST', 'HDT']
    },
    long: {
      'alaska': ['Alaska Standard Time', 'Alaska Daylight Time'],
      'australian-eastern': ['Australian Eastern Standard Time', 'Australian Eastern Daylight Time'],
      'australian-western': ['Australian Western Standard Time', 'Australian Western Daylight Time'],
      'brasilia': ['Brasilia Standard Time', 'Brasilia Summer Time'],
      'central': ['Central Standard Time', 'Central Daylight Time'],
      'central-european': ['Central European Standard Time', 'Central European Summer Time'],
      'china': ['China Standard Time', 'China Daylight Time'],
      'eastern': ['Eastern Standard Time', 'Eastern Daylight Time'],
      'eastern-european': ['Eastern European Standard Time', 'Eastern European Summer Time'],
      'gulf': ['Gulf Standard Time', 'Gulf Daylight Time'],
      'hawaii': ['Hawaii-Aleutian Standard Time', 'Hawaii-Aleutian Daylight Time'],
      'hong-kong': ['Hong Kong Standard Time', 'Hong Kong Summer Time'],
      'india': ['India Standard Time', 'India Daylight Time'],
      'indochina': ['Indochina Time', 'Indochina Time'],
      'japan': ['Japan Standard Time', 'Japan Daylight Time'],
      'korea': ['Korean Standard Time', 'Korean Daylight Time'],
      'london': ['Greenwich Mean Time', 'British Summer Time'],
      'moscow': ['Moscow Standard Time', 'Moscow Summer Time'],
      'mountain': ['Mountain Standard Time', 'Mountain Daylight Time'],
      'new-zealand': ['New Zealand Standard Time', 'New Zealand Daylight Time'],
      'pacific': ['Pacific Standard Time', 'Pacific Daylight Time'],
      'singapore': ['Singapore Standard Time', 'Singapore Daylight Time'],
      'south-africa': ['South Africa Standard Time', 'South Africa Daylight Time'],
      'taipei': ['Taiwan Standard Time', 'Taiwan Daylight Time']
    }
  },
  numbers: {
    decimal: '.',
    group: ',',
    minus: '-',
    plus: '+',
    percent: '%',
    exponent: 'E',
    nan: 'NaN',
    infinity: '\u221e',
    // The fewest digits before the first group that a number is grouped from (1: 1,000; 2: 1000 and 10,000).
    minimumGroupingDigits: 1,
    // The patterns of a number: # and 0 stand for the digits, \u00a4 for the currency and % for the percent sign; what follows a ; is the pattern of a negative number.
    patterns: { decimal: '#,##0.###', percent: '#,##0%', currency: '\u00a4#,##0.00', accounting: '\u00a4#,##0.00;(\u00a4#,##0.00)' },
    // A number with the name of its currency: {0} is the number and {1} the name.
    currencyName: '{0} {1}',
    // The compact forms: the power of ten a number is divided by, and the pattern with the number as 0.
    compactShort: [[3, '0K'], [6, '0M'], [9, '0B'], [12, '0T']],
    compactLong: [
      [3, { one: '0 thousand', other: '0 thousand' }], [6, { one: '0 million', other: '0 million' }],
      [9, { one: '0 billion', other: '0 billion' }], [12, { one: '0 trillion', other: '0 trillion' }]
    ]
  },
  currencies: {
    // The symbols that differ from the code, then the narrow symbols that differ from the symbol, then the names (the singular and the plural).
    symbols: {
      AUD: 'A$', BRL: 'R$', CAD: 'CA$', CNY: 'CN¥', EUR: '€', GBP: '£', HKD: 'HK$', ILS: '₪', INR: '₹', JPY: '¥', KRW: '₩', MXN: 'MX$', NZD: 'NZ$',
      PHP: '₱', TWD: 'NT$', USD: '$', VND: '₫', XAF: 'FCFA', XCD: 'EC$', XOF: 'F\u202fCFA', XPF: 'CFPF'
    },
    narrow: {
      AFN: '؋', AMD: '֏', AOA: 'Kz', ARS: '$', AUD: '$', AZN: '₼', BAM: 'KM', BBD: '$', BDT: '৳', BMD: '$', BND: '$', BOB: 'Bs', BSD: '$', BWP: 'P',
      BZD: '$', CAD: '$', CLP: '$', CNY: '¥', COP: '$', CRC: '₡', CUC: '$', CUP: '$', CZK: 'Kč', DKK: 'kr', DOP: '$', EGP: 'E£', FJD: '$', FKP: '£',
      GEL: '₾', GHS: 'GH₵', GIP: '£', GNF: 'FG', GTQ: 'Q', GYD: '$', HKD: '$', HNL: 'L', HRK: 'kn', HUF: 'Ft', IDR: 'Rp', ISK: 'kr', JMD: '$',
      KGS: '⃀', KHR: '៛', KMF: 'CF', KPW: '₩', KYD: '$', KZT: '₸', LAK: '₭', LBP: 'L£', LKR: 'Rs', LRD: '$', MGA: 'Ar', MMK: 'K', MNT: '₮', MUR: 'Rs',
      MXN: '$', MYR: 'RM', NAD: '$', NGN: '₦', NIO: 'C$', NOK: 'kr', NPR: 'Rs', NZD: '$', PKR: 'Rs', PLN: 'zł', PYG: '₲', RON: 'lei', RUB: '₽',
      RWF: 'RF', SBD: '$', SEK: 'kr', SGD: '$', SHP: '£', SRD: '$', SSP: '£', STN: 'Db', SYP: '£', THB: '฿', TOP: 'T$', TRY: '₺', TTD: '$', TWD: '$',
      UAH: '₴', UYU: '$', XCD: '$', ZAR: 'R', ZMW: 'ZK'
    },
    names: {
      AED: ['UAE dirham', 'UAE dirhams'], AFN: ['Afghan Afghani', 'Afghan Afghanis'], ALL: ['Albanian lek', 'Albanian lekë'],
      AMD: ['Armenian dram', 'Armenian drams'], ANG: ['Netherlands Antillean guilder', 'Netherlands Antillean guilders'],
      AOA: ['Angolan kwanza', 'Angolan kwanzas'], ARS: ['Argentine peso', 'Argentine pesos'], AUD: ['Australian dollar', 'Australian dollars'],
      AWG: ['Aruban florin', 'Aruban florin'], AZN: ['Azerbaijani manat', 'Azerbaijani manats'],
      BAM: ['Bosnia-Herzegovina convertible mark', 'Bosnia-Herzegovina convertible marks'], BBD: ['Barbadian dollar', 'Barbadian dollars'],
      BDT: ['Bangladeshi taka', 'Bangladeshi takas'], BGN: ['Bulgarian lev', 'Bulgarian leva'], BHD: ['Bahraini dinar', 'Bahraini dinars'],
      BIF: ['Burundian franc', 'Burundian francs'], BMD: ['Bermudan dollar', 'Bermudan dollars'], BND: ['Brunei dollar', 'Brunei dollars'],
      BOB: ['Bolivian boliviano', 'Bolivian bolivianos'], BRL: ['Brazilian real', 'Brazilian reals'], BSD: ['Bahamian dollar', 'Bahamian dollars'],
      BTN: ['Bhutanese ngultrum', 'Bhutanese ngultrums'], BWP: ['Botswanan pula', 'Botswanan pulas'], BYN: ['Belarusian ruble', 'Belarusian rubles'],
      BZD: ['Belize dollar', 'Belize dollars'], CAD: ['Canadian dollar', 'Canadian dollars'], CDF: ['Congolese franc', 'Congolese francs'],
      CHF: ['Swiss franc', 'Swiss francs'], CLP: ['Chilean peso', 'Chilean pesos'], CNY: ['Chinese yuan', 'Chinese yuan'],
      COP: ['Colombian peso', 'Colombian pesos'], CRC: ['Costa Rican colón', 'Costa Rican colóns'],
      CUC: ['Cuban convertible peso', 'Cuban convertible pesos'], CUP: ['Cuban peso', 'Cuban pesos'],
      CVE: ['Cape Verdean escudo', 'Cape Verdean escudos'], CZK: ['Czech koruna', 'Czech korunas'], DJF: ['Djiboutian franc', 'Djiboutian francs'],
      DKK: ['Danish krone', 'Danish kroner'], DOP: ['Dominican peso', 'Dominican pesos'], DZD: ['Algerian dinar', 'Algerian dinars'],
      EGP: ['Egyptian pound', 'Egyptian pounds'], ERN: ['Eritrean nakfa', 'Eritrean nakfas'], ETB: ['Ethiopian birr', 'Ethiopian birrs'],
      EUR: ['euro', 'euros'], FJD: ['Fijian dollar', 'Fijian dollars'], FKP: ['Falkland Islands pound', 'Falkland Islands pounds'],
      GBP: ['British pound', 'British pounds'], GEL: ['Georgian lari', 'Georgian laris'], GHS: ['Ghanaian cedi', 'Ghanaian cedis'],
      GIP: ['Gibraltar pound', 'Gibraltar pounds'], GMD: ['Gambian dalasi', 'Gambian dalasis'], GNF: ['Guinean franc', 'Guinean francs'],
      GTQ: ['Guatemalan quetzal', 'Guatemalan quetzals'], GYD: ['Guyanaese dollar', 'Guyanaese dollars'],
      HKD: ['Hong Kong dollar', 'Hong Kong dollars'], HNL: ['Honduran lempira', 'Honduran lempiras'], HRK: ['Croatian kuna', 'Croatian kunas'],
      HTG: ['Haitian gourde', 'Haitian gourdes'], HUF: ['Hungarian forint', 'Hungarian forints'], IDR: ['Indonesian rupiah', 'Indonesian rupiahs'],
      ILS: ['Israeli new shekel', 'Israeli new shekels'], INR: ['Indian rupee', 'Indian rupees'], IQD: ['Iraqi dinar', 'Iraqi dinars'],
      IRR: ['Iranian rial', 'Iranian rials'], ISK: ['Icelandic króna', 'Icelandic krónur'], JMD: ['Jamaican dollar', 'Jamaican dollars'],
      JOD: ['Jordanian dinar', 'Jordanian dinars'], JPY: ['Japanese yen', 'Japanese yen'], KES: ['Kenyan shilling', 'Kenyan shillings'],
      KGS: ['Kyrgyz som', 'Kyrgyz soms'], KHR: ['Cambodian riel', 'Cambodian riels'], KMF: ['Comorian franc', 'Comorian francs'],
      KPW: ['North Korean won', 'North Korean won'], KRW: ['South Korean won', 'South Korean won'], KWD: ['Kuwaiti dinar', 'Kuwaiti dinars'],
      KYD: ['Cayman Islands dollar', 'Cayman Islands dollars'], KZT: ['Kazakhstani tenge', 'Kazakhstani tenges'], LAK: ['Laotian kip', 'Laotian kips'],
      LBP: ['Lebanese pound', 'Lebanese pounds'], LKR: ['Sri Lankan rupee', 'Sri Lankan rupees'], LRD: ['Liberian dollar', 'Liberian dollars'],
      LSL: ['Lesotho loti', 'Lesotho lotis'], LYD: ['Libyan dinar', 'Libyan dinars'], MAD: ['Moroccan dirham', 'Moroccan dirhams'],
      MDL: ['Moldovan leu', 'Moldovan lei'], MGA: ['Malagasy ariary', 'Malagasy ariaries'], MKD: ['Macedonian denar', 'Macedonian denari'],
      MMK: ['Myanmar kyat', 'Myanmar kyats'], MNT: ['Mongolian tugrik', 'Mongolian tugriks'], MOP: ['Macanese pataca', 'Macanese patacas'],
      MRU: ['Mauritanian ouguiya', 'Mauritanian ouguiyas'], MUR: ['Mauritian rupee', 'Mauritian rupees'],
      MVR: ['Maldivian rufiyaa', 'Maldivian rufiyaas'], MWK: ['Malawian kwacha', 'Malawian kwachas'], MXN: ['Mexican peso', 'Mexican pesos'],
      MYR: ['Malaysian ringgit', 'Malaysian ringgits'], MZN: ['Mozambican metical', 'Mozambican meticals'],
      NAD: ['Namibian dollar', 'Namibian dollars'], NGN: ['Nigerian naira', 'Nigerian nairas'], NIO: ['Nicaraguan córdoba', 'Nicaraguan córdobas'],
      NOK: ['Norwegian krone', 'Norwegian kroner'], NPR: ['Nepalese rupee', 'Nepalese rupees'], NZD: ['New Zealand dollar', 'New Zealand dollars'],
      OMR: ['Omani rial', 'Omani rials'], PAB: ['Panamanian balboa', 'Panamanian balboas'], PEN: ['Peruvian sol', 'Peruvian soles'],
      PGK: ['Papua New Guinean kina', 'Papua New Guinean kina'], PHP: ['Philippine peso', 'Philippine pesos'],
      PKR: ['Pakistani rupee', 'Pakistani rupees'], PLN: ['Polish zloty', 'Polish zlotys'], PYG: ['Paraguayan guarani', 'Paraguayan guaranis'],
      QAR: ['Qatari riyal', 'Qatari riyals'], RON: ['Romanian leu', 'Romanian lei'], RSD: ['Serbian dinar', 'Serbian dinars'],
      RUB: ['Russian ruble', 'Russian rubles'], RWF: ['Rwandan franc', 'Rwandan francs'], SAR: ['Saudi riyal', 'Saudi riyals'],
      SBD: ['Solomon Islands dollar', 'Solomon Islands dollars'], SCR: ['Seychellois rupee', 'Seychellois rupees'],
      SDG: ['Sudanese pound', 'Sudanese pounds'], SEK: ['Swedish krona', 'Swedish kronor'], SGD: ['Singapore dollar', 'Singapore dollars'],
      SHP: ['St. Helena pound', 'St. Helena pounds'], SLL: ['Sierra Leonean leone (1964—2022)', 'Sierra Leonean leones (1964—2022)'],
      SOS: ['Somali shilling', 'Somali shillings'], SRD: ['Surinamese dollar', 'Surinamese dollars'],
      SSP: ['South Sudanese pound', 'South Sudanese pounds'], STN: ['São Tomé & Príncipe dobra', 'São Tomé & Príncipe dobras'],
      SVC: ['Salvadoran colón', 'Salvadoran colones'], SYP: ['Syrian pound', 'Syrian pounds'], SZL: ['Swazi lilangeni', 'Swazi emalangeni'],
      THB: ['Thai baht', 'Thai baht'], TJS: ['Tajikistani somoni', 'Tajikistani somonis'], TMT: ['Turkmenistani manat', 'Turkmenistani manat'],
      TND: ['Tunisian dinar', 'Tunisian dinars'], TOP: ['Tongan paʻanga', 'Tongan paʻanga'], TRY: ['Turkish lira', 'Turkish Lira'],
      TTD: ['Trinidad & Tobago dollar', 'Trinidad & Tobago dollars'], TWD: ['New Taiwan dollar', 'New Taiwan dollars'],
      TZS: ['Tanzanian shilling', 'Tanzanian shillings'], UAH: ['Ukrainian hryvnia', 'Ukrainian hryvnias'],
      UGX: ['Ugandan shilling', 'Ugandan shillings'], USD: ['US dollar', 'US dollars'], UYU: ['Uruguayan peso', 'Uruguayan pesos'],
      UZS: ['Uzbekistani som', 'Uzbekistani som'], VES: ['Venezuelan bolívar', 'Venezuelan bolívars'], VND: ['Vietnamese dong', 'Vietnamese dong'],
      VUV: ['Vanuatu vatu', 'Vanuatu vatus'], WST: ['Samoan tala', 'Samoan tala'], XAF: ['Central African CFA franc', 'Central African CFA francs'],
      XCD: ['East Caribbean dollar', 'East Caribbean dollars'], XDR: ['special drawing rights', 'special drawing rights'],
      XOF: ['West African CFA franc', 'West African CFA francs'], XPF: ['CFP franc', 'CFP francs'], XSU: ['Sucre', 'Sucres'],
      YER: ['Yemeni rial', 'Yemeni rials'], ZAR: ['South African rand', 'South African rand'], ZMW: ['Zambian kwacha', 'Zambian kwachas'],
      ZWL: ['Zimbabwean dollar (2009–2024)', 'Zimbabwean dollars (2009–2024)']
    }
  },
  // The plural rules over the operands of a number: n the absolute value, i its integer digits, v the count of its fraction digits (with the zeros), f those digits, t them without the trailing zeros, w their count.
  plurals: {
    cardinalCategories: ['one', 'other'],
    ordinalCategories: ['one', 'two', 'few', 'other'],
    cardinal: function (o) { return o.i === 1 && o.v === 0 ? 'one' : 'other'; },
    ordinal: function (o) {
      var m10 = o.n % 10, m100 = o.n % 100;
      if (m10 === 1 && m100 !== 11) return 'one';
      if (m10 === 2 && m100 !== 12) return 'two';
      if (m10 === 3 && m100 !== 13) return 'few';
      return 'other';
    }
  },
  // The words of a list: [of two, of a middle join, of the last join] by the type and the style.
  list: {
    conjunction: { long: ['{0} and {1}', '{0}, {1}', '{0}, and {1}'], short: ['{0} & {1}', '{0}, {1}', '{0}, & {1}'], narrow: ['{0}, {1}', '{0}, {1}', '{0}, {1}'] },
    disjunction: { long: ['{0} or {1}', '{0}, {1}', '{0}, or {1}'], short: ['{0} or {1}', '{0}, {1}', '{0}, or {1}'], narrow: ['{0} or {1}', '{0}, {1}', '{0}, or {1}'] },
    unit: { long: ['{0}, {1}', '{0}, {1}', '{0}, {1}'], short: ['{0}, {1}', '{0}, {1}', '{0}, {1}'], narrow: ['{0} {1}', '{0} {1}', '{0} {1}'] }
  },
  // The units: each [long, short, narrow], a pattern ({0} the number) or the patterns of one and of the others; per: how a compound without a name of its own is written.
  units: {
    per: ['{0} per {1}', '{0}/{1}', '{0}/{1}'],
    // How some units stand under a numerator: {0} the numerator with its own unit.
    perUnit: {
      'second': ['{0} per second', '{0}/s', '{0}/s'], 'minute': ['{0} per minute', '{0}/min', '{0}/min'], 'hour': ['{0} per hour', '{0}/h', '{0}/h'],
      'day': ['{0} per day', '{0}/d', '{0}/d'], 'week': ['{0} per week', '{0}/w', '{0}/w'], 'month': ['{0} per month', '{0}/m', '{0}/m'],
      'year': ['{0} per year', '{0}/y', '{0}/y']
    },
    names: {
      'acre': [['{0} acre', '{0} acres'], '{0} ac', '{0}ac'],
      'bit': [['{0} bit', '{0} bits'], '{0} bit', '{0}bit'],
      'byte': [['{0} byte', '{0} bytes'], '{0} byte', '{0}B'],
      'celsius': [['{0} degree Celsius', '{0} degrees Celsius'], '{0}°C', '{0}°C'],
      'centimeter': [['{0} centimeter', '{0} centimeters'], '{0} cm', '{0}cm'],
      'day': [['{0} day', '{0} days'], ['{0} day', '{0} days'], '{0}d'],
      'degree': [['{0} degree', '{0} degrees'], '{0} deg', '{0}°'],
      'fahrenheit': [['{0} degree Fahrenheit', '{0} degrees Fahrenheit'], '{0}°F', '{0}°'],
      'fluid-ounce': [['{0} fluid ounce', '{0} fluid ounces'], '{0} fl oz', '{0}fl oz'],
      'foot': [['{0} foot', '{0} feet'], '{0} ft', '{0}′'],
      'gallon': [['{0} gallon', '{0} gallons'], '{0} gal', '{0}gal'],
      'gigabit': [['{0} gigabit', '{0} gigabits'], '{0} Gb', '{0}Gb'],
      'gigabyte': [['{0} gigabyte', '{0} gigabytes'], '{0} GB', '{0}GB'],
      'gram': [['{0} gram', '{0} grams'], '{0} g', '{0}g'],
      'hectare': [['{0} hectare', '{0} hectares'], '{0} ha', '{0}ha'],
      'hour': [['{0} hour', '{0} hours'], '{0} hr', '{0}h'],
      'inch': [['{0} inch', '{0} inches'], '{0} in', '{0}″'],
      'kilobit': [['{0} kilobit', '{0} kilobits'], '{0} kb', '{0}kb'],
      'kilobyte': [['{0} kilobyte', '{0} kilobytes'], '{0} kB', '{0}kB'],
      'kilogram': [['{0} kilogram', '{0} kilograms'], '{0} kg', '{0}kg'],
      'kilometer': [['{0} kilometer', '{0} kilometers'], '{0} km', '{0}km'],
      'kilometer-per-hour': [['{0} kilometer per hour', '{0} kilometers per hour'], '{0} km/h', '{0}km/h'],
      'liter': [['{0} liter', '{0} liters'], '{0} L', '{0}L'],
      'megabit': [['{0} megabit', '{0} megabits'], '{0} Mb', '{0}Mb'],
      'megabyte': [['{0} megabyte', '{0} megabytes'], '{0} MB', '{0}MB'],
      'meter': [['{0} meter', '{0} meters'], '{0} m', '{0}m'],
      'microsecond': [['{0} microsecond', '{0} microseconds'], '{0} μs', '{0}μs'],
      'mile': [['{0} mile', '{0} miles'], '{0} mi', '{0}mi'],
      'mile-per-hour': [['{0} mile per hour', '{0} miles per hour'], '{0} mph', '{0}mph'],
      'mile-scandinavian': [['{0} mile-scandinavian', '{0} miles-scandinavian'], '{0} smi', '{0}smi'],
      'milliliter': [['{0} milliliter', '{0} milliliters'], '{0} mL', '{0}mL'],
      'millimeter': [['{0} millimeter', '{0} millimeters'], '{0} mm', '{0}mm'],
      'millisecond': [['{0} millisecond', '{0} milliseconds'], '{0} ms', '{0}ms'],
      'minute': [['{0} minute', '{0} minutes'], '{0} min', '{0}m'],
      'month': [['{0} month', '{0} months'], ['{0} mth', '{0} mths'], '{0}m'],
      'nanosecond': [['{0} nanosecond', '{0} nanoseconds'], '{0} ns', '{0}ns'],
      'ounce': [['{0} ounce', '{0} ounces'], '{0} oz', '{0}oz'],
      'percent': ['{0} percent', '{0}%', '{0}%'],
      'petabyte': [['{0} petabyte', '{0} petabytes'], '{0} PB', '{0}PB'],
      'pound': [['{0} pound', '{0} pounds'], '{0} lb', '{0}#'],
      'second': [['{0} second', '{0} seconds'], '{0} sec', '{0}s'],
      'stone': [['{0} stone', '{0} stones'], '{0} st', '{0}st'],
      'terabit': [['{0} terabit', '{0} terabits'], '{0} Tb', '{0}Tb'],
      'terabyte': [['{0} terabyte', '{0} terabytes'], '{0} TB', '{0}TB'],
      'week': [['{0} week', '{0} weeks'], ['{0} wk', '{0} wks'], '{0}w'],
      'yard': [['{0} yard', '{0} yards'], '{0} yd', '{0}yd'],
      'year': [['{0} year', '{0} years'], ['{0} yr', '{0} yrs'], '{0}y']
    }
  },
  // The text of a time relative to now, by unit and style: [the future of one, the future of the others, the past of one, the past of the others, what the words stand for at -1, 0, 1]; {0} is the number.
  relative: {
    second: {
      long: ['in {0} second', 'in {0} seconds', '{0} second ago', '{0} seconds ago', { 0: 'now' }],
      short: ['in {0} sec.', 'in {0} sec.', '{0} sec. ago', '{0} sec. ago', { 0: 'now' }],
      narrow: ['in {0}s', 'in {0}s', '{0}s ago', '{0}s ago', { 0: 'now' }]
    },
    minute: {
      long: ['in {0} minute', 'in {0} minutes', '{0} minute ago', '{0} minutes ago', { 0: 'this minute' }],
      short: ['in {0} min.', 'in {0} min.', '{0} min. ago', '{0} min. ago', { 0: 'this minute' }],
      narrow: ['in {0}m', 'in {0}m', '{0}m ago', '{0}m ago', { 0: 'this minute' }]
    },
    hour: {
      long: ['in {0} hour', 'in {0} hours', '{0} hour ago', '{0} hours ago', { 0: 'this hour' }],
      short: ['in {0} hr.', 'in {0} hr.', '{0} hr. ago', '{0} hr. ago', { 0: 'this hour' }],
      narrow: ['in {0}h', 'in {0}h', '{0}h ago', '{0}h ago', { 0: 'this hour' }]
    },
    day: {
      long: ['in {0} day', 'in {0} days', '{0} day ago', '{0} days ago', { '-1': 'yesterday', 0: 'today', 1: 'tomorrow' }],
      short: ['in {0} day', 'in {0} days', '{0} day ago', '{0} days ago', { '-1': 'yesterday', 0: 'today', 1: 'tomorrow' }],
      narrow: ['in {0}d', 'in {0}d', '{0}d ago', '{0}d ago', { '-1': 'yesterday', 0: 'today', 1: 'tomorrow' }]
    },
    week: {
      long: ['in {0} week', 'in {0} weeks', '{0} week ago', '{0} weeks ago', { '-1': 'last week', 0: 'this week', 1: 'next week' }],
      short: ['in {0} wk.', 'in {0} wk.', '{0} wk. ago', '{0} wk. ago', { '-1': 'last wk.', 0: 'this wk.', 1: 'next wk.' }],
      narrow: ['in {0}w', 'in {0}w', '{0}w ago', '{0}w ago', { '-1': 'last wk.', 0: 'this wk.', 1: 'next wk.' }]
    },
    month: {
      long: ['in {0} month', 'in {0} months', '{0} month ago', '{0} months ago', { '-1': 'last month', 0: 'this month', 1: 'next month' }],
      short: ['in {0} mo.', 'in {0} mo.', '{0} mo. ago', '{0} mo. ago', { '-1': 'last mo.', 0: 'this mo.', 1: 'next mo.' }],
      narrow: ['in {0}mo', 'in {0}mo', '{0}mo ago', '{0}mo ago', { '-1': 'last mo.', 0: 'this mo.', 1: 'next mo.' }]
    },
    quarter: {
      long: ['in {0} quarter', 'in {0} quarters', '{0} quarter ago', '{0} quarters ago', { '-1': 'last quarter', 0: 'this quarter', 1: 'next quarter' }],
      short: ['in {0} qtr.', 'in {0} qtrs.', '{0} qtr. ago', '{0} qtrs. ago', { '-1': 'last qtr.', 0: 'this qtr.', 1: 'next qtr.' }],
      narrow: ['in {0}q', 'in {0}q', '{0}q ago', '{0}q ago', { '-1': 'last qtr.', 0: 'this qtr.', 1: 'next qtr.' }]
    },
    year: {
      long: ['in {0} year', 'in {0} years', '{0} year ago', '{0} years ago', { '-1': 'last year', 0: 'this year', 1: 'next year' }],
      short: ['in {0} yr.', 'in {0} yr.', '{0} yr. ago', '{0} yr. ago', { '-1': 'last yr.', 0: 'this yr.', 1: 'next yr.' }],
      narrow: ['in {0}y', 'in {0}y', '{0}y ago', '{0}y ago', { '-1': 'last yr.', 0: 'this yr.', 1: 'next yr.' }]
    }
  }
})
