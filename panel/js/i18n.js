/* Texts live in lang/<code>.json. The core answers in English; the Turkish file
 * therefore also carries patterns for the messages it can send. */
const LANGS = ['en', 'tr'];
let texts = {};
let patterns = [];
export let lang = 'en';

function stored() {
  try { return localStorage.getItem('pf-lang'); } catch { return null; }
}

export async function loadLang(want) {
  const pick = want || stored() || (navigator.language || 'en').slice(0, 2);
  lang = LANGS.includes(pick) ? pick : 'en';
  const res = await fetch(`/lang/${lang}.json`, { cache: 'no-cache' });
  const file = await res.json();
  texts = file.texts;
  patterns = (file.messages || []).map(([from, to]) => [new RegExp(from, 'g'), to]);
  document.documentElement.lang = lang;
  if (want) try { localStorage.setItem('pf-lang', want); } catch { /* not remembered */ }
}

export function t(key, vars) {
  const s = texts[key] ?? key;
  return vars ? s.replace(/\{(\w+)\}/g, (all, k) => vars[k] ?? all) : s;
}

/* A message from the core in the user's language. */
export function msg(text) {
  let s = String(text || '');
  for (const [from, to] of patterns) s = s.replace(from, to);
  return s;
}

const locale = () => (lang === 'tr' ? 'tr-TR' : 'en-US');
export const num = (n, digits = 0) =>
  Number(n || 0).toLocaleString(locale(), { maximumFractionDigits: digits, minimumFractionDigits: digits });

export function bytes(n) {
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let i = 0, v = Number(n || 0);
  while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
  return `${num(v, i > 0 && v < 10 ? 1 : 0)} ${units[i]}`;
}

export function duration(ms) {
  const s = Math.floor(ms / 1000);
  const parts = [[86400, 'unit.d'], [3600, 'unit.h'], [60, 'unit.m'], [1, 'unit.s']];
  const i = Math.max(0, parts.findIndex(([size]) => s >= size));
  if (s < 60) return `${s} ${t('unit.s')}`;
  const [size, unit] = parts[i], [next, small] = parts[i + 1];
  const rest = Math.floor((s % size) / next);
  return `${Math.floor(s / size)} ${t(unit)}` + (rest ? ` ${rest} ${t(small)}` : '');
}

export const clock = (iso) => new Date(iso).toLocaleTimeString(locale(), { hour12: false });
export const dateTime = (iso) =>
  new Date(iso).toLocaleString(locale(), { dateStyle: 'medium', timeStyle: 'medium', hour12: false });
export const percent = (v) => (lang === 'tr' ? `%${num(v)}` : `${num(v)}%`);
