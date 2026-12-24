/* Small helpers for building the page. Text always goes in as text nodes, so
 * nothing that comes from a request or a database can become markup. */
import { t, msg } from './i18n.js';

const PROPS = new Set(['value', 'checked', 'disabled', 'selected', 'readOnly', 'open', 'hidden', 'indeterminate', 'required']);

export function h(tag, props, ...kids) {
  const el = document.createElement(tag);
  el.append(...kids.flat(Infinity).filter((k) => k !== null && k !== undefined && k !== false));
  for (const [k, v] of Object.entries(props || {})) {
    if (v === null || v === undefined) continue;
    if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else if (PROPS.has(k)) el[k] = v;
    else if (k === 'class') el.className = v;
    else if (v !== false) el.setAttribute(k, v === true ? '' : v);
  }
  return el;
}

const NS = 'http://www.w3.org/2000/svg';
export function svg(tag, attrs, ...kids) {
  const el = document.createElementNS(NS, tag);
  for (const [k, v] of Object.entries(attrs || {})) el.setAttribute(k, v);
  el.append(...kids);
  return el;
}

const ICONS = {
  overview: 'M2 13h12M3.500 11V7.500M6.500 11V4M9.500 11V6M12.500 11V2.500',
  sites: 'M2 3.500h12v9H2zM2 6.500h12M4 5h.01M6 5h.01',
  database: 'M8 2c3 0 5 .9 5 2s-2 2-5 2-5-.9-5-2 2-2 5-2zM3 4v8c0 1.100 2 2 5 2s5-.9 5-2V4M3 8c0 1.100 2 2 5 2s5-.9 5-2',
  recovery: 'M8 1.800 13.500 4v4c0 3-2.300 5.200-5.500 6.200C4.800 13.200 2.500 11 2.500 8V4zM5.500 8l1.800 1.800L10.700 6.400',
  inspector: 'M2 4h12M2 8h7M2 12h4M11.500 10.500m-2 0a2 2 0 1 0 4 0a2 2 0 1 0-4 0M13 12l1.500 1.500',
  config: 'M9.500 1.800H4v12.400h8.500V4.800zM9.500 1.800v3h3M6 8h4.500M6 10.800h4.500',
  settings: 'M2 4.500h6M12 4.500h2M2 11.500h2M8 11.500h6M10 4.500m-1.800 0a1.800 1.800 0 1 0 3.600 0a1.800 1.800 0 1 0-3.600 0M6 11.500m-1.800 0a1.800 1.800 0 1 0 3.600 0a1.800 1.800 0 1 0-3.600 0',
  play: 'M5 3l8 5-8 5z',
  stop: 'M4 4h8v8H4z',
  restart: 'M13 8a5 5 0 1 1-1.500-3.600M13 2v3h-3',
  plus: 'M8 3v10M3 8h10',
  edit: 'M3 13l.6-2.800L10.800 3l2.200 2.200-7.200 7.200z',
  trash: 'M3 4.500h10M6.500 4.500V3h3v1.500M4.500 4.500l.6 8.700h5.800l.6-8.700',
  open: 'M7 3H3v10h10V9M9.500 3H13v3.500M13 3 7.500 8.500',
  sun: 'M8 8m-2.700 0a2.700 2.700 0 1 0 5.400 0a2.700 2.700 0 1 0-5.400 0M8 1.500v1.400M8 13.100v1.400M1.500 8h1.400M13.100 8h1.400M3.400 3.400l1 1M11.600 11.600l1 1M12.600 3.400l-1 1M4.400 11.600l-1 1',
  moon: 'M13 9.700A5.500 5.500 0 0 1 6.300 3 5.500 5.500 0 1 0 13 9.700z',
  good: 'M8 8m-6 0a6 6 0 1 0 12 0a6 6 0 1 0-12 0M5.300 8.200l1.900 1.900 3.600-4',
  bad: 'M8 8m-6 0a6 6 0 1 0 12 0a6 6 0 1 0-12 0M6 6l4 4M10 6l-4 4',
  warn: 'M8 2.200 14.300 13H1.700zM8 6.500v3M8 11.300h.01',
  wait: 'M8 8m-6 0a6 6 0 1 0 12 0a6 6 0 1 0-12 0M8 4.800V8l2 1.500',
  off: 'M8 8m-6 0a6 6 0 1 0 12 0a6 6 0 1 0-12 0M5.500 8h5',
  chevron: 'M6 4l4 4-4 4',
  pause: 'M5.500 3.500v9M10.500 3.500v9',
  power: 'M8 2v6M4.600 4.400a5 5 0 1 0 6.800 0',
  menu: 'M2 4h12M2 8h12M2 12h12',
};

export function icon(name, cls = '') {
  return svg('svg', { viewBox: '0 0 16 16', class: `icon ${cls}`, 'aria-hidden': 'true' }, svg('path', { d: ICONS[name] }));
}

export function button(label, props = {}, ico) {
  const { kind, ...rest } = props;
  return h('button', { type: 'button', class: `btn ${kind || ''}`, ...rest }, ico && icon(ico), h('span', null, label));
}

const STATES = {
  running: 'good', external: 'good', starting: 'wait', backoff: 'wait', stopping: 'wait',
  failed: 'bad', stopped: 'off', missing: 'off',
};
/* Icon and words together: color never carries the meaning alone. */
export const state = (name) =>
  h('span', { class: `state ${STATES[name] || 'off'}` }, icon(STATES[name] || 'off'), t(`state.${name}`));

export function toast(text, bad) {
  const el = h('div', { class: `toast ${bad ? 'bad' : 'good'}` }, icon(bad ? 'bad' : 'good'), h('span', null, text),
    h('button', { type: 'button', class: 'plain', 'aria-label': t('close'), onclick: () => el.remove() }, '\u00d7'));
  document.getElementById('toasts').append(el);
  setTimeout(() => el.remove(), bad ? 12000 : 4000);
}

/* Runs an action behind a button: no double clicks, errors are shown. */
export async function run(btn, fn, done) {
  if (btn) { btn.disabled = true; btn.classList.add('busy'); }
  try {
    const r = await fn();
    if (done) toast(done);
    return r === undefined ? true : r;
  } catch (e) {
    if (e.status !== 401) toast(msg(e.message), true);
    return null;
  } finally {
    if (btn) { btn.disabled = false; btn.classList.remove('busy'); }
  }
}

export function dialog(title, body, buttons, wide) {
  const box = h('dialog', { class: wide ? 'wide' : '', 'aria-label': title },
    h('form', { method: 'dialog', novalidate: true },
      h('header', null, h('h2', null, title),
        h('button', { type: 'button', class: 'plain', 'aria-label': t('close'), onclick: () => box.close() }, '\u00d7')),
      h('div', { class: 'body' }, body),
      buttons && h('footer', null, buttons)));
  box.addEventListener('close', () => box.remove());
  document.body.append(box);
  box.showModal();
  return box;
}

export function ask(title, text, action, danger) {
  return new Promise((resolve) => {
    /* The close event may come late (it waits for a repaint), so a click does not rely on it. */
    const end = (yes) => { resolve(yes); box.close(); };
    const ok = button(action, { kind: danger ? 'danger' : 'primary', onclick: () => end(true) });
    const no = button(t('cancel'), { onclick: () => end(false) });
    const box = dialog(title, h('p', { class: 'pre' }, text), [no, ok]);
    box.addEventListener('close', () => resolve(false));
    (danger ? no : ok).focus();
  });
}

/* Updates a list in place, so focus and selection survive each refresh. */
export function patch(parent, items, key, create, update) {
  const have = new Map([...parent.children].map((el) => [el.dataset.key, el]));
  let at = parent.firstElementChild;
  for (const item of items) {
    const k = String(key(item));
    let el = have.get(k);
    if (el) have.delete(k);
    else {
      el = create(item);
      el.dataset.key = k;
    }
    update(el, item);
    if (el !== at) parent.insertBefore(el, at);
    else at = at.nextElementSibling;
  }
  for (const el of have.values()) el.remove();
}

/* Replaces the content only when it differs. */
export function fill(el, ...kids) {
  const box = h('div', null, ...kids);
  if (el.innerHTML !== box.innerHTML) el.replaceChildren(...box.childNodes);
}

export function toggle(label, on, onchange, disabled) {
  const box = h('input', { type: 'checkbox', role: 'switch', checked: on, disabled: !!disabled, 'aria-label': label });
  box.addEventListener('change', () => onchange(box.checked, box));
  return h('span', { class: 'switch' }, box, h('span', { class: 'knob' }));
}

export const empty = (...kids) => h('div', { class: 'empty' }, ...kids);
export const table = (heads, body, cls = '') =>
  h('div', { class: `scroll ${cls}` }, h('table', null,
    h('thead', null, h('tr', null, heads.map((x) =>
      (typeof x === 'string' ? h('th', { scope: 'col' }, x) : h('th', { scope: 'col', class: x.class }, x.text))))), body));

export function tabs(items, onpick) {
  const bar = h('div', { class: 'tabs', role: 'tablist' });
  const pick = (id) => {
    for (const b of bar.children) b.setAttribute('aria-selected', String(b.dataset.id === id));
    onpick(id);
  };
  for (const [id, label] of items)
    bar.append(h('button', { type: 'button', role: 'tab', 'data-id': id, onclick: () => pick(id) }, label));
  return { bar, pick };
}
