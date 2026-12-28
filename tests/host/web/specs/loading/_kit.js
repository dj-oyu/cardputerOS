// What the pages of this area share.
const f = (key, more = {}, what = "f") => `/loading/${what}?` + new URLSearchParams([["key", key], ...Object.entries(more).flatMap(([k, v]) => Array.isArray(v) ? v.map(x => [k, x]) : [[k, v]])]);
const log = async key => (await fetch("/loading/log?key=" + key, {cache: "no-store"})).json();
/** The most requests that were under way at the same time. */
const together = all => Math.max(0, ...all.map(a => all.filter(b => b.start <= a.start && b.end >= a.start).length));
const text = async (url, init) => (await fetch(url, init)).text();
