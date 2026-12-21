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
    short: {},
    long: { 'Asia/Tokyo': 'Japan Standard Time' }
  }
})
