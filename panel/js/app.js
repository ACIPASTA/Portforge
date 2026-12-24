/* Shell: sign-in, navigation, theme, language and the status poll. */
import { session, login, post } from './api.js';
import { t, msg, loadLang, lang } from './i18n.js';
import { h, icon, button, toast, run } from './dom.js';
import { refresh, subscribe, status } from './store.js';
import overview from './views/overview.js';
import sites from './views/sites.js';
import database from './views/database.js';
import recovery from './views/recovery.js';
import inspector from './views/inspector.js';
import config from './views/config.js';
import settings from './views/settings.js';

const VIEWS = { overview, sites, database, recovery, inspector, config, settings };
const root = document.getElementById('app');
let leave = [];   /* clean-up of the open view */
let info = null;  /* session: version, password */
let online = true;

function setTheme(name) {
  document.documentElement.dataset.theme = name;
  try { localStorage.setItem('pf-theme', name); } catch { /* not remembered */ }
}

const brand = () => h('div', { class: 'brand' }, h('img', { src: '/img/icon.svg', alt: '' }), 'PortForge');

function langButtons() {
  return [['en', 'English'], ['tr', 'Türkçe']].map(([code, name]) =>
    h('button', { type: 'button', lang: code, 'aria-pressed': String(lang === code), title: name,
      onclick: async () => { await loadLang(code); start(); } }, code.toUpperCase()));
}

function themeButton() {
  const dark = () => document.documentElement.dataset.theme === 'dark';
  const b = h('button', { type: 'button' });
  const draw = () => {
    b.replaceChildren(icon(dark() ? 'sun' : 'moon'));
    b.title = t(dark() ? 'theme.light' : 'theme.dark');
    b.setAttribute('aria-label', b.title);
  };
  b.addEventListener('click', () => { setTheme(dark() ? 'light' : 'dark'); draw(); });
  draw();
  return b;
}

/* What needs attention, shown as a number next to the menu entry. */
function alarms(s) {
  return {
    overview: (s.http.state === 'failed' ? 1 : 0) + s.services.filter((v) => v.kind === 'java' && v.state === 'failed').length,
    recovery: s.database.corrupt || s.database.crashedTables || s.database.state === 'failed' ? 1 : 0,
  };
}

function open(name) {
  for (const fn of leave.splice(0)) fn();
  const title = t(`nav.${name}`);
  document.title = `${title} \u00b7 PortForge`;
  const body = h('div', { class: 'view' });
  const chip = h('a', { class: 'chip', href: '#/settings' });
  const lost = h('div', { class: 'note bad', id: 'lost', hidden: online }, icon('bad'), h('div', { class: 'text' }, t('offline')));
  const main = h('main', { id: 'main', tabindex: '-1' }, h('div', { class: 'top' }, h('h1', null, title), chip), lost, body);
  const nav = h('nav', { 'aria-label': t('menu') }, Object.keys(VIEWS).map((id) =>
    h('a', { href: `#/${id}`, 'aria-current': id === name ? 'page' : null, 'data-id': id }, icon(id), t(`nav.${id}`))));
  const foot = h('div', { class: 'foot' },
    h('div', { class: 'row' }, langButtons(), themeButton(),
      info.passwordNeeded && h('button', { type: 'button', title: t('signout'), 'aria-label': t('signout'),
        onclick: async () => { await run(null, () => post('/api/logout')); start(); } }, icon('power'))),
    h('div', null, `v${info.version}`));
  root.replaceChildren(h('div', { class: 'shell' }, h('aside', { class: 'side' }, brand(), nav, foot), main));

  const ctx = {
    /* Repeats while the view is open and the page is visible. */
    every(ms, fn) {
      let timer = null, stopped = false;
      const tick = async () => {
        if (!document.hidden && online) await Promise.resolve(fn()).catch(() => {});
        if (!stopped) timer = setTimeout(tick, ms);
      };
      tick();
      leave.push(() => { stopped = true; clearTimeout(timer); });
    },
    onStatus(fn) { leave.push(subscribe(fn)); },
    onLeave(fn) { leave.push(fn); },
  };
  leave.push(subscribe((s) => {
    chip.replaceChildren(icon(s.mode === 'network' ? 'sites' : 'off'), t(s.mode === 'network' ? 'mode.network' : 'mode.local'));
    const n = alarms(s);
    for (const a of nav.children) {
      a.querySelector('.badge')?.remove();
      if (n[a.dataset.id]) a.append(h('span', { class: 'badge', title: t('attention') }, String(n[a.dataset.id])));
    }
  }));
  /* On a narrow screen the menu is one scrolling row. */
  const here = nav.querySelector('[aria-current]');
  nav.scrollLeft = here.offsetLeft - nav.offsetLeft - (nav.clientWidth - here.offsetWidth) / 2;
  VIEWS[name](body, ctx);
}

function route() {
  if (!info?.authenticated) return;
  const name = location.hash.replace(/^#\/?/, '');
  open(VIEWS[name] ? name : 'overview');
  window.scrollTo(0, 0);
}

function signIn() {
  for (const fn of leave.splice(0)) fn();
  const field = h('input', { type: 'password', id: 'password', autocomplete: 'current-password', required: true });
  const error = h('p', { class: 'errline', role: 'alert' });
  const send = button(t('signin'), { type: 'submit', kind: 'primary' });
  const form = h('form', null, brand(),
    h('div', { class: 'field' }, h('label', { for: 'password' }, t('password')), field), error, send,
    h('div', { class: 'btns' }, langButtons().map((b) => { b.className = 'btn quiet'; return b; })));
  form.addEventListener('submit', async (ev) => {
    ev.preventDefault();
    send.disabled = true;
    try {
      info = { ...info, ...(await login(field.value)) };
      await begin();
    } catch (e) {
      error.textContent = msg(e.message);
      field.select();
    }
    send.disabled = false;
  });
  document.title = `${t('signin')} \u00b7 PortForge`;
  root.replaceChildren(h('div', { class: 'login' }, form));
  field.focus();
}

async function begin() {
  await refresh();
  online = true;
  route();
}

let asking = false;
async function start() {
  if (asking) return;
  asking = true;
  try {
    info = await session();
    if (info.authenticated) await begin();
    else signIn();
  } catch {
    if (!root.firstChild)
      root.replaceChildren(h('div', { class: 'login' }, h('div', { class: 'block' }, brand(), h('p', null, t('offline')))));
    setTimeout(start, 2000);
  } finally {
    asking = false;
  }
}

/* The core was restarted, perhaps as a newer version with a newer panel. */
async function returned() {
  const now = await session().catch(() => null);
  if (now && now.version !== info.version) location.reload();
  else if (now && !now.authenticated) signIn();
}

async function poll() {
  if (!document.hidden && info?.authenticated) {
    const was = online;
    try {
      await refresh();
      online = true;
    } catch (e) {
      online = e.status !== 0;
    }
    document.getElementById('lost')?.toggleAttribute('hidden', online);
    if (online && !was) await returned();
  }
  setTimeout(poll, 2000);
}

document.addEventListener('pf:signin', () => { if (!asking && info?.authenticated) start(); });
document.addEventListener('visibilitychange', () => { if (!document.hidden && status) refresh().catch(() => {}); });
window.addEventListener('hashchange', route);
window.addEventListener('unhandledrejection', (ev) => {
  if (ev.reason?.status === undefined) return;
  ev.preventDefault();
  if (ev.reason.status !== 401 && ev.reason.status !== 0) toast(msg(ev.reason.message), true);
});
await loadLang();
await start();
poll();
