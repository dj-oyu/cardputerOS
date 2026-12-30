// Intl for the pages of the Web app, in English and Japanese; every other language falls back to English, and
// resolvedOptions() says so.  Time zones: the device's (an offset, "+09:00"), UTC, other offsets and Asia/Tokyo.
// apis.js runs this when a page first asks for Intl or for one of the toLocale...String functions.
(() => {
"use strict";
const LOCALES = ["en", "en-US", "ja", "ja-JP"], USUAL = "en";
const own = new WeakMap();                         // what an object of here was made with
const of = (o, C) => { const s = own.get(o); if (!s || !(o instanceof C)) throw new TypeError(`Not an Intl.${C.name}`); return s; };
const pick = (o, name, choices, usual) => {
    const v = o[name];
    if (v === undefined) return usual;
    const s = String(v);
    if (!choices.includes(s)) throw new RangeError(`Value ${s.slice(0, 40)} out of range for Intl options property ${name}`);
    return s;
};
const whole = (o, name, low, high, usual) => {
    const v = o[name];
    if (v === undefined) return usual;
    if (!(+v >= low && +v <= high)) throw new RangeError(`${name} value is out of range`);
    return Math.floor(+v);
};
const optionsOf = o => { if (o === undefined) return {}; if (o === null) throw new TypeError("Options are an object"); return Object(o); };
function tag(text) {
    const m = /^([a-z]{2,3}|[a-z]{5,8})(?:-([a-z]{4}))?(?:-([a-z]{2}|\d{3}))?((?:-(?:[a-z\d]{5,8}|\d[a-z\d]{3}))*)((?:-[a-z\d](?:-[a-z\d]{2,8})+)*)$/i.exec(text);
    if (!m) throw new RangeError(`Incorrect locale information provided: ${text.slice(0, 40)}`);
    const language = m[1].toLowerCase(), script = m[2] && m[2][0].toUpperCase() + m[2].slice(1).toLowerCase(), region = m[3]?.toUpperCase();
    const base = [language, script, region].filter(Boolean).join("-") + m[4].toLowerCase();
    return {language, script, region, base, all: base + m[5].toLowerCase()};
}
function tags(v) {
    if (v === undefined) return [];
    if (v === null) throw new TypeError("null is no locale");
    const list = typeof v === "string" || v instanceof Locale ? [v] : Array.from(Object(v));
    return list.map(t => {
        if (typeof t !== "string" && typeof t !== "object") throw new TypeError("Incorrect locale information provided");
        return tag(String(t));
    });
}
function known(t) {
    for (let s = t.base; ; s = s.slice(0, s.lastIndexOf("-"))) {
        if (LOCALES.includes(s)) return s;
        if (!s.includes("-")) return null;
    }
}
const localeOf = v => { for (const t of tags(v)) { const s = known(t); if (s) return s; } return USUAL; };
const ja = s => s.locale.startsWith("ja");
const shared = C => {
    Object.defineProperty(C, "supportedLocalesOf", {value: v => tags(v).filter(known).map(t => t.all), configurable: true, writable: true});
    Object.defineProperty(C.prototype, Symbol.toStringTag, {value: `Intl.${C.name}`, configurable: true});
    return C;
};
const joined = parts => { let s = ""; for (const p of parts) s += p.value; return s; };

// ---- numbers ----
// As decimal digits, so that 1.005 is rounded as it is written: 0.DIGITS * 10^point
function decimal(v) {
    if (typeof v === "string") v = v.trim() === "" ? 0 : /^[-+]?(\d+\.?\d*|\.\d+)(e[-+]?\d{1,3})?$/i.test(v.trim()) && v.length < 1000 ? v.trim() : Number(v);
    if (typeof v !== "bigint" && typeof v !== "string") v = Number(v);
    if (typeof v === "number" && !isFinite(v)) return {odd: isNaN(v) ? "NaN" : "∞", neg: v < 0, digits: "", point: 0};
    const neg = Object.is(v, -0) || String(v)[0] === "-";
    const m = /^[-+]?(\d*)\.?(\d*)(?:e([-+]?\d+))?$/i.exec(String(v));
    const all = m[1] + m[2], zeros = /^0*/.exec(all)[0].length;
    const digits = all.slice(zeros).replace(/0+$/, "");
    return {neg, digits, point: digits ? m[1].length - zeros + +(m[3] ?? 0) : 0};
}
// Keeps `n` digits of it, half away from zero.
function cut(d, n) {
    if (n >= d.digits.length) return d;
    if (n < 0) return {...d, digits: "", point: 0};
    let s = d.digits.slice(0, n), {point} = d;
    if (d.digits[n] >= "5") {
        const nines = /9*$/.exec(s)[0].length;
        s = s.slice(0, s.length - nines);
        if (s) s = s.slice(0, -1) + (+s.at(-1) + 1); else { s = "1"; point++; }
    }
    s = s.replace(/0+$/, "");
    return {...d, digits: s, point: s ? point : 0};
}
const SYMBOLS = {USD: "$", EUR: "€", GBP: "£", JPY: "¥", CNY: "CN¥", KRW: "₩", INR: "₹", AUD: "A$", CAD: "CA$", NZD: "NZ$", HKD: "HK$", TWD: "NT$", BRL: "R$", MXN: "MX$", VND: "₫", ILS: "₪", PHP: "₱"};
const NAMES = {USD: ["US dollar", "US dollars", "米ドル"], EUR: ["euro", "euros", "ユーロ"], JPY: ["Japanese yen", "Japanese yen", "円"], GBP: ["British pound", "British pounds", "英国ポンド"]};
const NO_CENTS = "BIF CLP DJF GNF ISK JPY KMF KRW PYG RWF UGX UYI VND VUV XAF XOF XPF".split(" "), MILS = "BHD IQD JOD KWD LYD OMR TND".split(" ");
// short, narrow (null: like short without the space), long
const UNITS = {
    bit: ["bit"], kilobit: ["kb"], megabit: ["Mb"], gigabit: ["Gb"], byte: ["byte", "B"], kilobyte: ["kB"], megabyte: ["MB"], gigabyte: ["GB"], terabyte: ["TB"], petabyte: ["PB"],
    millimeter: ["mm"], centimeter: ["cm"], meter: ["m"], kilometer: ["km"], inch: ["in", "″", "inches"], foot: ["ft", "′", "feet"], yard: ["yd"], mile: ["mi"],
    gram: ["g"], kilogram: ["kg"], ounce: ["oz"], pound: ["lb", "#"], milliliter: ["mL"], liter: ["L"], celsius: ["°C", "°C", "degrees Celsius"], fahrenheit: ["°F", "°", "degrees Fahrenheit"],
    degree: ["deg", "°"], percent: ["%", "%", "percent"], millisecond: ["ms"], second: ["sec", "s"], minute: ["min", "m"], hour: ["hr", "h"], day: ["day", "d"], week: ["wk", "w"], month: ["mth", "m"], year: ["yr", "y"],
    "kilometer-per-hour": ["km/h", null, "kilometers per hour"], "mile-per-hour": ["mph", null, "miles per hour"], "meter-per-second": ["m/s", null, "meters per second"]};
const PLURAL = ["byte", "bit", "day", "week", "month", "year"];
const JA_UNITS = {second: "秒", minute: "分", hour: "時間", day: "日", week: "週間", month: "か月", year: "年", byte: "バイト", percent: "%"};
const SCALES = {en: [[3, "K", "thousand"], [6, "M", "million"], [9, "B", "billion"], [12, "T", "trillion"]], ja: [[4, "万"], [8, "億"], [12, "兆"]]};

function numberState(locales, given) {
    const o = optionsOf(given), s = {locale: localeOf(locales), numberingSystem: "latn"};
    s.style = pick(o, "style", ["decimal", "percent", "currency", "unit"], "decimal");
    let low = 0, high = s.style === "percent" ? 0 : 3;
    if (o.currency !== undefined && !/^[a-z]{3}$/i.test(o.currency)) throw new RangeError("Invalid currency code");
    if (s.style === "currency") {
        if (o.currency === undefined) throw new TypeError("Currency code is required with currency style.");
        s.currency = String(o.currency).toUpperCase();
        s.currencyDisplay = pick(o, "currencyDisplay", ["code", "symbol", "narrowSymbol", "name"], "symbol");
        s.currencySign = pick(o, "currencySign", ["standard", "accounting"], "standard");
        low = high = NO_CENTS.includes(s.currency) ? 0 : MILS.includes(s.currency) ? 3 : 2;
    }
    if (s.style === "unit") {
        if (o.unit === undefined) throw new TypeError("Unit is required with unit style.");
        s.unit = pick(o, "unit", Object.keys(UNITS));
        s.unitDisplay = pick(o, "unitDisplay", ["short", "narrow", "long"], "short");
    }
    s.notation = pick(o, "notation", ["standard", "scientific", "engineering", "compact"], "standard");
    if (s.notation === "scientific" || s.notation === "engineering") s.notation = "standard";       // resolvedOptions() says so
    if (s.notation === "compact") { s.compactDisplay = pick(o, "compactDisplay", ["short", "long"], "short"); low = high = 0; }
    s.minimumIntegerDigits = whole(o, "minimumIntegerDigits", 1, 21, 1);
    const a = whole(o, "minimumFractionDigits", 0, 100), b = whole(o, "maximumFractionDigits", 0, 100);
    if (o.minimumSignificantDigits !== undefined || o.maximumSignificantDigits !== undefined) {
        s.minimumSignificantDigits = whole(o, "minimumSignificantDigits", 1, 21, 1);
        s.maximumSignificantDigits = whole(o, "maximumSignificantDigits", s.minimumSignificantDigits, 21, 21);
    } else if (s.notation === "compact" && a === undefined && b === undefined) {
        Object.assign(s, {minimumFractionDigits: 0, maximumFractionDigits: 0, minimumSignificantDigits: 1, maximumSignificantDigits: 2, roundingPriority: "morePrecision"});
    } else {
        if (a !== undefined && b !== undefined && a > b) throw new RangeError("maximumFractionDigits value is out of range");
        s.minimumFractionDigits = a ?? Math.min(low, b ?? low);
        s.maximumFractionDigits = b ?? Math.max(high, s.minimumFractionDigits);
    }
    const g = o.useGrouping;
    s.useGrouping = g === undefined || g === "auto" || g === "true" || g === "false" ? s.notation === "compact" ? "min2" : "auto" : g === true || g === "always" ? "always" : g === "min2" ? g : g ? "auto" : false;
    s.signDisplay = pick(o, "signDisplay", ["auto", "never", "always", "exceptZero", "negative"], "auto");
    s.roundingIncrement = 1;
    s.roundingMode = "halfExpand";
    s.roundingPriority ??= "auto";
    s.trailingZeroDisplay = "auto";
    return s;
}
function rounded(s, d) {
    if (s.roundingPriority === "morePrecision") return cut(d, Math.max(d.point, s.maximumSignificantDigits));
    return cut(d, s.maximumSignificantDigits ?? d.point + s.maximumFractionDigits);
}
function numberParts(s, v) {
    let d = decimal(v), scale = null;
    const out = [], put = (type, value) => { if (value) out.push({type, value}); };
    if (s.style === "percent" && d.digits) d = {...d, point: d.point + 2};
    if (s.notation === "compact" && d.digits) {
        const at = d.point, scales = SCALES[ja(s) ? "ja" : "en"];
        const fit = point => scales.findLast(x => point > x[0]);
        scale = fit(at);
        let r = rounded(s, {...d, point: at - (scale?.[0] ?? 0)});
        const up = fit(r.point + (scale?.[0] ?? 0));                 // 999,999 is 1M
        if (up !== scale) r = rounded(s, {...d, point: at - (scale = up)[0]});
        d = r;
    } else if (!d.odd) d = rounded(s, d);
    const zero = !d.digits && !d.odd;
    const minus = d.neg && (s.signDisplay === "auto" || s.signDisplay === "always" || (!zero && s.signDisplay !== "never")) && d.odd !== "NaN";
    const plus = !minus && (s.signDisplay === "always" || (s.signDisplay === "exceptZero" && !zero && !d.neg && d.odd !== "NaN"));
    const book = minus && s.currencySign === "accounting";
    let sign = "", unit = null;
    if (s.style === "currency") {
        if (s.currencyDisplay === "name") {
            const names = NAMES[s.currency];
            unit = ["currency", (names ? names[ja(s) ? 2 : d.digits === "1" && d.point === 1 && !s.minimumFractionDigits ? 0 : 1] : s.currency)];
        } else {
            sign = s.currencyDisplay === "code" ? s.currency : ja(s) && s.currency === "JPY" ? "￥" : ja(s) && s.currency === "CNY" ? "元" : SYMBOLS[s.currency] ?? s.currency;
            if (s.currencyDisplay === "narrowSymbol") sign = sign.replace(/^[A-Z]+(?=[^A-Z])/, "");
        }
    }
    if (book) put("literal", "(");
    else if (minus) put("minusSign", "-");
    else if (plus) put("plusSign", "+");
    if (sign) { put("currency", sign); if (/[A-Z]$/.test(sign)) put("literal", "\u00a0"); }
    if (d.odd) put(d.odd === "NaN" ? "nan" : "infinity", d.odd);
    else {
        const {digits, point} = d;
        const left = (point > 0 ? digits.slice(0, point).padEnd(point, "0") : "").padStart(s.minimumIntegerDigits, "0");
        let right = point < 0 ? "0".repeat(-point) + digits : digits.slice(point);
        const least = s.minimumSignificantDigits > 1 ? s.minimumSignificantDigits - (point > 0 ? point : Math.min(point, 0) + (zero ? 1 : 0)) : s.minimumFractionDigits ?? 0;
        right = right.padEnd(Math.min(least, 200), "0");
        if (s.useGrouping && left.length > (s.useGrouping === "min2" ? 4 : 3)) {
            const first = left.length % 3 || 3;
            put("integer", left.slice(0, first));
            for (let i = first; i < left.length; i += 3) { put("group", ","); put("integer", left.slice(i, i + 3)); }
        } else put("integer", left);
        if (right) { put("decimal", "."); put("fraction", right); }
    }
    if (scale) { if (s.compactDisplay === "long" && scale[2]) put("literal", " "); put("compact", s.compactDisplay === "long" ? scale[2] ?? scale[1] : scale[1]); }
    if (s.style === "percent") put("percentSign", "%");
    if (s.style === "unit") {
        const [short, narrow = null, long] = UNITS[s.unit], one = joined(out) === "1";
        let name = short;
        if (ja(s) && JA_UNITS[s.unit]) name = JA_UNITS[s.unit];
        else if (s.unitDisplay === "long") name = one ? s.unit.replace(/-/g, " ") : long ?? s.unit + "s";
        else if (s.unitDisplay === "narrow") name = narrow ?? short;
        else if (PLURAL.includes(s.unit) && !one && s.unit !== "byte" && s.unit !== "bit") name += "s";
        if (s.unitDisplay !== "narrow" && !/^[°%]/.test(name)) put("literal", " ");
        put("unit", name);
    }
    if (unit) { put("literal", ja(s) ? "" : " "); out.push({type: unit[0], value: unit[1]}); }
    if (book) put("literal", ")");
    return out;
}
function NumberFormat(locales, options) {
    if (!new.target) return new NumberFormat(locales, options);
    own.set(this, numberState(locales, options));
}
Object.defineProperties(NumberFormat.prototype, {
    format: {configurable: true, get() { const s = of(this, NumberFormat); return s.bound ??= v => joined(numberParts(s, v)); }},
    formatToParts: {configurable: true, writable: true, value(v) { return numberParts(of(this, NumberFormat), v); }},
    resolvedOptions: {configurable: true, writable: true, value() { const {bound, ...s} = of(this, NumberFormat); return s; }},
});

// ---- dates ----
const MONTHS = "January February March April May June July August September October November December".split(" ");
const DAYS = "Sunday Monday Tuesday Wednesday Thursday Friday Saturday".split(" "), JA_DAYS = "日月火水木金土";
const two = n => String(n).padStart(2, "0");
const offsetName = (min, wide = true) => min < 0 ? "-" + offsetName(-min, wide).slice(1) : "+" + (wide ? two(Math.floor(min / 60)) + ":" + two(min % 60) : Math.floor(min / 60) + (min % 60 ? ":" + two(min % 60) : ""));
function zoneOf(v) {
    if (v === undefined) { const min = -new Date().getTimezoneOffset(); return min ? {name: offsetName(min), min} : {name: "UTC", min: 0}; }
    const s = String(v), m = /^([-+])([01]\d|2[0-3])(?::?([0-5]\d))?$/.exec(s);
    if (m) { const min = (m[1] === "-" ? -1 : 1) * (m[2] * 60 + +(m[3] ?? 0)); return {name: offsetName(min), min}; }
    if (/^(utc|gmt|etc\/(utc|gmt))$/i.test(s)) return {name: "UTC", min: 0};
    if (/^(asia\/tokyo|japan)$/i.test(s)) return {name: "Asia/Tokyo", min: 540};
    throw new RangeError(`Invalid time zone specified: ${s.slice(0, 40)} (only UTC, offsets and the device's are known)`);
}
const DATE = {weekday: ["narrow", "short", "long"], year: ["2-digit", "numeric"], month: ["2-digit", "numeric", "narrow", "short", "long"], day: ["2-digit", "numeric"]};
const TIME = {hour: ["2-digit", "numeric"], minute: ["2-digit", "numeric"], second: ["2-digit", "numeric"]};
const STYLES = ["full", "long", "medium", "short"];
// need, fill: "date", "time" or "any"/"all", as toLocaleDateString() and the others have it
function dateState(locales, given, need = "any", fill = "date") {
    const o = optionsOf(given), locale = localeOf(locales), s = {locale, calendar: "gregory", numberingSystem: "latn"};
    const zone = zoneOf(o.timeZone), f = {};
    s.timeZone = zone.name;
    const half = o.hour12, cycle = pick(o, "hourCycle", ["h11", "h12", "h23", "h24"]);
    for (const all of [DATE, TIME]) for (const k in all) { const v = pick(o, k, all[k]); if (v) f[k] = v; }
    const fraction = whole(o, "fractionalSecondDigits", 1, 3), zoneName = pick(o, "timeZoneName", ["short", "long", "shortOffset", "longOffset", "shortGeneric", "longGeneric"]);
    if (fraction) f.fractionalSecondDigits = fraction;
    const dateStyle = pick(o, "dateStyle", STYLES), timeStyle = pick(o, "timeStyle", STYLES);
    if (dateStyle || timeStyle) {
        if (Object.keys(f).length || zoneName) throw new TypeError("Parts of a date and dateStyle or timeStyle exclude each other");
        if ((need === "date" && timeStyle) || (need === "time" && dateStyle)) throw new TypeError("Invalid option");
        if (dateStyle) Object.assign(f, ja({locale}) ?
            {full: {weekday: "long", year: "numeric", month: "long", day: "numeric"}, long: {year: "numeric", month: "long", day: "numeric"}}[dateStyle] ?? {year: "numeric", month: "2-digit", day: "2-digit"} :
            {full: {weekday: "long", year: "numeric", month: "long", day: "numeric"}, long: {year: "numeric", month: "long", day: "numeric"},
             medium: {year: "numeric", month: "short", day: "numeric"}, short: {year: "2-digit", month: "numeric", day: "numeric"}}[dateStyle]);
        if (timeStyle) Object.assign(f, {hour: "numeric", minute: "2-digit"}, timeStyle === "short" ? {} : {second: "2-digit"}, timeStyle === "full" ? {timeZoneName: "long"} : timeStyle === "long" ? {timeZoneName: "short"} : {});
    } else {
        const has = all => Object.keys(all).some(k => f[k]) || (all === TIME && !!fraction);
        if (!((need !== "time" && has(DATE)) || (need !== "date" && has(TIME)))) {
            if (fill !== "time") Object.assign(f, {year: "numeric", month: "numeric", day: "numeric"});
            if (fill !== "date") Object.assign(f, {hour: "numeric", minute: "2-digit", second: "2-digit"});
        }
        if (zoneName) f.timeZoneName = zoneName;
    }
    if (f.hour) {
        s.hourCycle = half !== undefined ? half ? "h12" : "h23" : cycle ?? (ja({locale}) ? "h23" : "h12");
        s.hour12 = s.hourCycle === "h12" || s.hourCycle === "h11";
    }
    const shown = dateStyle || timeStyle ? {...(dateStyle && {dateStyle}), ...(timeStyle && {timeStyle})} : f;
    return {locale, zone, f, style: dateStyle, h12: !!s.hour12, cycle: s.hourCycle, options: {...s, ...shown}};
}
function dateParts(s, when) {
    const t = when === undefined ? Date.now() : Number(when);
    if (!(Math.abs(t) <= 8.64e15)) throw new RangeError("Invalid time value");
    const d = new Date(t + s.zone.min * 60000), {f} = s, japanese = ja(s), out = [];
    const put = (type, value) => { if (value !== "") out.push({type, value: String(value)}); };
    const lit = v => { const last = out.at(-1); if (last?.type === "literal") last.value += v; else put("literal", v); };
    const year = d.getUTCFullYear(), y = f.year && (f.year === "2-digit" ? two(((year % 100) + 100) % 100) : year > 0 ? year : 1 - year);
    const words = f.month && !/numeric|2-digit/.test(f.month), month = d.getUTCMonth(), dow = d.getUTCDay();
    const m = !f.month ? null : words && !japanese ? f.month === "long" ? MONTHS[month] : MONTHS[month].slice(0, f.month === "short" ? 3 : 1) : f.month === "2-digit" ? two(month + 1) : month + 1;
    const day = f.day && (f.day === "2-digit" ? two(d.getUTCDate()) : d.getUTCDate());
    const dates = [f.year && ["year", y], f.month && ["month", m], f.day && ["day", day]].filter(Boolean);
    const row = (list, between) => list.forEach(([type, v], i) => { if (i) lit(between); put(type, v); });
    if (japanese) {
        if (words || dates.length === 1) dates.forEach(([type, v]) => { put(type, v); lit({year: "年", month: "月", day: "日"}[type]); });
        else row(dates, "/");
        if (f.weekday) {
            const short = JA_DAYS[dow];
            if (f.weekday === "long") put("weekday", short + "曜日");
            else if (dates.length) { lit("("); put("weekday", short); lit(")"); } else put("weekday", short);
        }
    } else {
        const name = f.weekday && (f.weekday === "long" ? DAYS[dow] : DAYS[dow].slice(0, f.weekday === "short" ? 3 : 1));
        if (name && dates.length === 1 && f.day) { put("day", day); lit(" "); put("weekday", name); }
        else {
            if (name) { put("weekday", name); if (dates.length) lit(", "); }
            if (words) {
                put("month", m);
                if (f.day) { lit(" "); put("day", day); }
                if (f.year) { lit(f.day ? ", " : " "); put("year", y); }
            } else row([...dates.filter(p => p[0] !== "year"), ...dates.filter(p => p[0] === "year")], "/");
        }
    }
    if (f.hour || f.minute || f.second || f.fractionalSecondDigits) {
        if (out.length) lit(japanese ? " " : f.month === "long" && s.style !== "medium" ? " at " : ", ");
        const h = d.getUTCHours(), min = d.getUTCMinutes(), sec = d.getUTCSeconds(), period = japanese ? h < 12 ? "午前" : "午後" : h < 12 ? "AM" : "PM";
        if (f.hour) {
            const v = s.cycle === "h11" ? h % 12 : s.cycle === "h12" ? h % 12 || 12 : s.cycle === "h24" ? h || 24 : h;
            if (s.h12 && japanese) put("dayPeriod", period);
            put("hour", f.hour === "2-digit" || (!s.h12 && !japanese) ? two(v) : v);
            if (japanese && !s.h12 && !f.minute) lit("時");
        }
        if (f.minute) { if (f.hour) lit(":"); put("minute", f.hour || f.second ? two(min) : min); }
        if (f.second) { if (f.minute) lit(":"); put("second", f.minute || f.second === "2-digit" ? two(sec) : sec); }
        if (f.fractionalSecondDigits) { if (f.second) lit("."); put("fractionalSecond", String(d.getUTCMilliseconds()).padStart(3, "0").slice(0, f.fractionalSecondDigits)); }
        if (s.h12 && f.hour && !japanese) { lit(" "); put("dayPeriod", period); }
    }
    if (f.timeZoneName) {
        if (out.length) lit(f.hour ? " " : ", ");
        const {min, name} = s.zone, long = /^long/.test(f.timeZoneName);
        put("timeZoneName", name === "UTC" ? /Offset/.test(f.timeZoneName) ? "GMT" : long && !japanese ? "Coordinated Universal Time" : "UTC" : "GMT" + offsetName(min, long));
    }
    return out;
}
function DateTimeFormat(locales, options) {
    if (!new.target) return new DateTimeFormat(locales, options);
    own.set(this, dateState(locales, options));
}
Object.defineProperties(DateTimeFormat.prototype, {
    format: {configurable: true, get() { const s = of(this, DateTimeFormat); return s.bound ??= v => joined(dateParts(s, v)); }},
    formatToParts: {configurable: true, writable: true, value(v) { return dateParts(of(this, DateTimeFormat), v); }},
    formatRange: {configurable: true, writable: true, value(a, b) {
        if (a === undefined || b === undefined) throw new TypeError("Two dates");
        const s = of(this, DateTimeFormat), from = joined(dateParts(s, a)), to = joined(dateParts(s, b));
        return from === to ? from : from + (ja(s) ? "～" : " – ") + to;
    }},
    resolvedOptions: {configurable: true, writable: true, value() { return {...of(this, DateTimeFormat).options}; }},
});

// ---- words ----
// The order of signs, digits and letters; everything beyond ASCII comes after them by its number (kana, then kanji).
const RANK = new Map([..." _-,;:!?.'\"()[]{}@*/\\&#%`^+<=>|~$0123456789abcdefghijklmnopqrstuvwxyz"].map((c, i) => [c, String.fromCharCode(i + 1)]));
const MARK = /^\p{M}$/u;
function sortKey(s, text) {
    const old = s.keys.get(text);
    if (old) return old;
    let base = "", accent = "", letter = "";
    const plain = /^[ -~]*$/.test(text) ? text : text.normalize("NFD");
    for (const c of plain) {
        if (c > "~" && MARK.test(c)) { accent = accent.slice(0, -1) + c + "\x01"; continue; }
        if (s.ignorePunctuation && /[\s\p{P}]/u.test(c)) continue;
        const low = c.toLowerCase(), kata = c >= "ァ" && c <= "ヶ";
        const v = kata ? String.fromCharCode(c.charCodeAt(0) - 0x60) : low;
        base += c < " " ? "\x01" : RANK.get(v) ?? v;
        accent += "\x01";
        letter += (low !== c || kata) !== (s.caseFirst === "upper") ? "1" : "0";
    }
    // Numbers: the longer one is larger.
    if (s.numeric) {
        const zero = RANK.get("0"), nine = RANK.get("9");
        base = base.replace(new RegExp(`[${zero}-${nine}]+`, "g"), n => { const v = n.replace(new RegExp(`^${zero}+(?=.)`), ""); return zero + String.fromCharCode(0x80 + Math.min(v.length, 0x4000)) + v; });
    }
    const key = [base, accent, letter];
    if (s.keys.size > 2000) s.keys.clear();
    if (text.length < 200) s.keys.set(text, key);
    return key;
}
function collate(s, a, b) {
    a = String(a);
    b = String(b);
    if (a === b) return 0;
    const x = sortKey(s, a), y = sortKey(s, b);
    for (const i of {base: [0], accent: [0, 1], case: [0, 2], variant: [0, 1, 2]}[s.sensitivity]) if (x[i] !== y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
function Collator(locales, options) {
    if (!new.target) return new Collator(locales, options);
    const o = optionsOf(options), s = {locale: localeOf(locales)};
    s.usage = pick(o, "usage", ["sort", "search"], "sort");
    s.sensitivity = pick(o, "sensitivity", ["base", "accent", "case", "variant"], "variant");
    s.ignorePunctuation = !!o.ignorePunctuation;
    s.collation = "default";
    s.numeric = o.numeric !== undefined ? !!o.numeric : /-u-(?:.*-)?kn(?:-true)?(?:-|$)/.test(tags(locales)[0]?.all ?? "");
    s.caseFirst = pick(o, "caseFirst", ["upper", "lower", "false"], "false");
    own.set(this, {...s, keys: new Map(), options: s});
}
Object.defineProperties(Collator.prototype, {
    compare: {configurable: true, get() { const s = of(this, Collator); return s.bound ??= (a, b) => collate(s, a, b); }},
    resolvedOptions: {configurable: true, writable: true, value() { return {...of(this, Collator).options}; }},
});
class PluralRules {
    constructor(locales, options) {
        const o = optionsOf(options), n = numberState(locales, {...o, style: undefined, currency: undefined});
        own.set(this, {...n, type: pick(o, "type", ["cardinal", "ordinal"], "cardinal")});
    }
    select(v) {
        const s = of(this, PluralRules), text = joined(numberParts({...s, useGrouping: false, signDisplay: "never"}, v)), n = +text;
        if (ja(s) || (s.type === "ordinal" && !Number.isInteger(n))) return "other";
        if (s.type === "cardinal") return text === "1" ? "one" : "other";
        const teen = Math.floor(n / 10) % 10 === 1;
        return teen ? "other" : {1: "one", 2: "two", 3: "few"}[n % 10] ?? "other";
    }
    resolvedOptions() {
        const s = of(this, PluralRules), out = {locale: s.locale, type: s.type};
        for (const k of ["minimumIntegerDigits", "minimumFractionDigits", "maximumFractionDigits", "minimumSignificantDigits", "maximumSignificantDigits"]) if (s[k] !== undefined) out[k] = s[k];
        return {...out, pluralCategories: ja(s) ? ["other"] : s.type === "ordinal" ? ["few", "one", "two", "other"] : ["one", "other"]};
    }
}
const SPANS = {second: ["second", "sec.", "s", "秒"], minute: ["minute", "min.", "min", "分"], hour: ["hour", "hr.", "h", "時間"], day: ["day", "day", "d", "日"], week: ["week", "wk.", "w", "週間"],
               month: ["month", "mo.", "mo", "か月"], quarter: ["quarter", "qtr.", "q", "四半期"], year: ["year", "yr.", "y", "年"]};
const NEAR = {
    ja: {second: {0: "今"}, minute: {0: "1 分以内"}, hour: {0: "1 時間以内"}, day: {"-2": "一昨日", "-1": "昨日", 0: "今日", 1: "明日", 2: "明後日"}, week: {"-1": "先週", 0: "今週", 1: "来週"},
         month: {"-1": "先月", 0: "今月", 1: "来月"}, quarter: {"-1": "前四半期", 0: "今四半期", 1: "翌四半期"}, year: {"-1": "昨年", 0: "今年", 1: "来年"}},
    en: {second: {0: "now"}, minute: {0: "this minute"}, hour: {0: "this hour"}, day: {"-1": "yesterday", 0: "today", 1: "tomorrow"}},
};
class RelativeTimeFormat {
    constructor(locales, options) {
        const o = optionsOf(options), locale = localeOf(locales);
        own.set(this, {locale, style: pick(o, "style", ["long", "short", "narrow"], "long"), numeric: pick(o, "numeric", ["always", "auto"], "always"), numberingSystem: "latn"});
    }
    formatToParts(value, unit) {
        const s = of(this, RelativeTimeFormat), n = Number(value), u = String(unit).replace(/s$/, "");
        if (!Object.hasOwn(SPANS, u)) throw new RangeError(`Invalid unit argument for format() '${String(unit).slice(0, 40)}'`);
        if (!isFinite(n)) throw new RangeError("Invalid time value");
        const past = n < 0 || Object.is(n, -0), how = ["long", "short", "narrow"].indexOf(s.style);
        if (s.numeric === "auto") {
            const near = NEAR[ja(s) ? "ja" : "en"][u] ?? {}, word = near[n] ?? (!ja(s) && ["week", "month", "quarter", "year"].includes(u) ? {"-1": "last ", 0: "this ", 1: "next "}[n] : undefined);
            if (word) return [{type: "literal", value: word.endsWith(" ") ? word + SPANS[u][how === 0 ? 0 : 1] : word}];
        }
        const digits = numberParts(numberState(s.locale), Math.abs(n)).map(p => ({...p, unit: u}));
        const lit = value => ({type: "literal", value});
        if (ja(s)) return [...digits, lit((how === 2 ? "" : " ") + SPANS[u][3] + (past ? "前" : "後"))];
        let name = SPANS[u][how];
        if (joined(digits) !== "1" && (how === 0 || (how === 1 && (u === "day" || u === "quarter")))) name = u === "quarter" && how ? "qtrs." : name + "s";
        name = (how === 2 ? "" : " ") + name;
        return past ? [...digits, lit(name + " ago")] : [lit("in "), ...digits, lit(name)];
    }
    format(value, unit) { return joined(this.formatToParts(value, unit)); }
    resolvedOptions() { return {...of(this, RelativeTimeFormat)}; }
}
class ListFormat {
    constructor(locales, options) {
        const o = optionsOf(options);
        own.set(this, {locale: localeOf(locales), type: pick(o, "type", ["conjunction", "disjunction", "unit"], "conjunction"), style: pick(o, "style", ["long", "short", "narrow"], "long")});
    }
    formatToParts(list = []) {
        const s = of(this, ListFormat), all = [...list], out = [];
        for (const v of all) if (typeof v !== "string") throw new TypeError("Iterable yielded a value that is not a string");
        const unit = s.type === "unit", tight = unit && s.style === "narrow";
        const word = s.type === "disjunction" ? "or" : s.style === "long" ? "and" : s.style === "short" ? "&" : "";
        const between = ja(s) ? unit ? tight ? "" : " " : "、" : tight ? " " : ", ";
        const last = ja(s) ? s.type === "disjunction" ? all.length > 2 ? "、または" : "または" : between : unit || !word ? between : all.length > 2 ? `, ${word} ` : ` ${word} `;
        all.forEach((value, i) => {
            if (i && (i < all.length - 1 ? between : last)) out.push({type: "literal", value: i < all.length - 1 ? between : last});
            out.push({type: "element", value});
        });
        return out;
    }
    format(list) { return joined(this.formatToParts(list)); }
    resolvedOptions() { return {...of(this, ListFormat)}; }
}
let cluster = null;
class Segmenter {
    constructor(locales, options) {
        const o = optionsOf(options), granularity = pick(o, "granularity", ["grapheme", "word", "sentence"], "grapheme");
        // To find words takes a dictionary for Japanese; a wrong answer would be worse than none.
        if (granularity !== "grapheme") throw new RangeError(`Intl.Segmenter knows graphemes only, not ${granularity}s`);
        own.set(this, {locale: localeOf(locales), granularity});
    }
    segment(text) {
        of(this, Segmenter);
        const input = String(text);
        cluster ??= /\r\n|[\0-\x1f\x7f-\x9f]|(?:\p{RI}\p{RI}|\p{ExtPict}(?:[\p{M}\u{1f3fb}-\u{1f3ff}]*\u200d\p{ExtPict})*|[\u1100-\u115f\ua960-\ua97c]*(?:[\uac00-\ud7a3]|[\u1160-\u11a7]+)[\u1160-\u11ff]*|[^])[\p{M}\u200c\u200d\uff9e\uff9f\u{1f3fb}-\u{1f3ff}\u{e0020}-\u{e007f}]*/gu;
        const cuts = function* () { for (const m of input.matchAll(cluster)) yield {segment: m[0], index: m.index, input}; };
        return {
            containing(at = 0) {
                at = Math.trunc(at) || 0;
                if (at < 0 || at >= input.length) return undefined;
                for (const s of cuts()) if (at < s.index + s.segment.length) return s;
            },
            [Symbol.iterator]: cuts,
        };
    }
    resolvedOptions() { return {...of(this, Segmenter)}; }
}
class Locale {
    #t;
    constructor(text, options) {
        if (typeof text !== "string" && typeof text !== "object" || text === null) throw new TypeError("First argument to Intl.Locale constructor can't be empty or missing");
        const o = optionsOf(options), t = tag(String(text));
        this.#t = tag([o.language ?? t.language, o.script ?? t.script, o.region ?? t.region].filter(Boolean).join("-") + t.all.slice([t.language, t.script, t.region].filter(Boolean).join("-").length));
    }
    get language() { return this.#t.language; }
    get script() { return this.#t.script; }
    get region() { return this.#t.region; }
    get baseName() { return this.#t.base; }
    toString() { return this.#t.all; }
}
Object.defineProperty(Locale.prototype, Symbol.toStringTag, {value: "Intl.Locale", configurable: true});
const Intl = {getCanonicalLocales: v => [...new Set(tags(v).map(t => t.all))]};
for (const C of [Collator, DateTimeFormat, ListFormat, NumberFormat, PluralRules, RelativeTimeFormat, Segmenter]) Object.defineProperty(Intl, C.name, {value: shared(C), writable: true, configurable: true});
Object.defineProperty(Intl, "Locale", {value: Locale, writable: true, configurable: true});
Object.defineProperty(Intl, Symbol.toStringTag, {value: "Intl", configurable: true});

// The functions of numbers, dates and strings.  The last formats stay: pages ask for the same one again and again.
const kept = new Map();
function format(kind, locales, options, make) {
    const plain = (locales === undefined || typeof locales === "string") && (options === undefined || (typeof options === "object" && options !== null));
    const key = plain && `${kind} ${locales} ${options && JSON.stringify(options)}`;
    let s = key && kept.get(key);
    if (s) return s;
    s = make();
    if (kept.size > 50) kept.clear();
    if (key) kept.set(key, s);
    return s;
}
return {
    Intl,
    number: (v, l, o) => joined(numberParts(format("n", l, o, () => numberState(l, o)), v)),
    date: (v, l, o, need, fill) => isNaN(v) ? "Invalid Date" : joined(dateParts(format(need + fill, l, o, () => dateState(l, o, need, fill)), v)),
    compare: (a, b, l, o) => collate(format("c", l, o, () => own.get(new Collator(l, o))), a, b),
};
})
