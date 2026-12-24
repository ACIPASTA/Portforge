import { get, post, query } from '../api.js';
import { t, msg, bytes, dateTime } from '../i18n.js';
import { h, icon, button, run, dialog, tabs, ask } from '../dom.js';
import { refresh } from '../store.js';

/* Line by line comparison (longest common subsequence). */
export function diff(a, b) {
  const x = a.split('\n'), y = b.split('\n'), out = [];
  if (x.length * y.length > 4e6) return [...x.map((l) => ['del', l]), ...y.map((l) => ['add', l])];
  const w = y.length + 1, len = new Uint32Array((x.length + 1) * w);
  for (let i = x.length - 1; i >= 0; i--)
    for (let j = y.length - 1; j >= 0; j--)
      len[i * w + j] = x[i] === y[j] ? len[(i + 1) * w + j + 1] + 1 : Math.max(len[(i + 1) * w + j], len[i * w + j + 1]);
  let i = 0, j = 0;
  while (i < x.length || j < y.length) {
    if (i < x.length && j < y.length && x[i] === y[j]) { out.push(['', x[i++]]); j++; }
    else if (j >= y.length || (i < x.length && len[(i + 1) * w + j] >= len[i * w + j + 1])) out.push(['del', x[i++]]);
    else out.push(['add', y[j++]]);
  }
  return out;
}

const SIGN = { add: '+ ', del: '- ', '': '  ' };
const diffView = (a, b) => h('div', { class: 'diff' }, diff(a, b).map(([k, l]) => h('div', { class: k }, SIGN[k] + l)));

export default function config(el, ctx) {
  const text = h('textarea', { spellcheck: 'false', autocapitalize: 'off', wrap: 'off', 'aria-label': t('config.text') });
  const path = h('div', { class: 'small muted mono' }), result = h('div'), versions = h('div', { class: 'versions' });
  const save = button(t('config.save'), { kind: 'primary', onclick: (ev) => store(ev.currentTarget) });
  const undo = button(t('config.undo'), { onclick: () => { text.value = saved; verdict(null); touched(); } });
  let file = 'portforge', saved = '', timer = null, turn = 0;

  const dirty = () => text.value !== saved;
  const touched = () => { save.disabled = undo.disabled = !dirty(); };

  function verdict(problems) {
    if (problems === null) { result.replaceChildren(); return; }
    if (!problems) {
      result.replaceChildren(h('div', { class: 'state good' }, icon('good'), t('config.valid')));
      return;
    }
    result.replaceChildren(h('div', { class: 'note bad' }, icon('bad'), h('ul', { class: 'problems text' }, problems.trim().split('\n').map((p) => {
      const line = Number((p.match(/line (\d+)/i) || [])[1]);
      return h('li', null, line ? h('button', { type: 'button', class: 'plain', onclick: () => jump(line) }, msg(p)) : msg(p));
    }))));
  }

  function jump(n) {
    const lines = text.value.split('\n'), from = lines.slice(0, n - 1).join('\n').length + (n > 1 ? 1 : 0);
    text.focus();
    text.setSelectionRange(from, from + (lines[n - 1] || '').length);
    text.scrollTop = Math.max(0, (n - 8) * (text.scrollHeight / lines.length));
  }

  async function check() {
    const mine = ++turn;
    try {
      await post('/api/config', { file, text: text.value, check: true });
      if (mine === turn) verdict('');
    } catch (e) {
      if (mine === turn && e.status === 422) verdict(e.message);
    }
  }
  text.addEventListener('input', () => {
    touched();
    clearTimeout(timer);
    turn++;
    if (dirty()) timer = setTimeout(check, 700);
    else verdict(null);
  });

  async function store(btn) {
    clearTimeout(timer);
    turn++;
    btn.disabled = true;
    result.replaceChildren(h('p', { class: 'muted' }, t(file === 'mysql' ? 'config.applying' : 'working')));
    try {
      await post('/api/config', { file, text: text.value });
      await load();
      result.replaceChildren(h('div', { class: 'state good' }, icon('good'), t('config.saved')));
      refresh();
    } catch (e) {
      verdict(e.message);
    }
    touched();
  }

  async function version(v) {
    const old = await get(`/api/config?${query({ file, version: v.version })}`);
    const back = button(t('config.back'), { kind: 'primary', onclick: async (ev) => {
      if (await run(ev.currentTarget, () => post('/api/config', { file, version: v.version }), t('config.saved'))) {
        box.close();
        await load();
        refresh();
      }
    } });
    const same = old.text === saved;
    const box = dialog(t('config.version', { when: dateTime(v.time) }), same ? h('p', null, t('config.same')) : [h('p', { class: 'small muted' }, t('config.diff')), diffView(saved, old.text)],
      [button(t('close'), { onclick: () => box.close() }), !same && back], true);
  }

  async function load() {
    const data = await get(`/api/config?${query({ file })}`);
    saved = text.value = data.text;
    path.textContent = data.path;
    versions.replaceChildren(...data.versions.map((v) => h('button', { type: 'button', onclick: (ev) => run(ev.currentTarget, () => version(v)) },
      h('span', null, dateTime(v.time)), h('span', { class: 'muted' }, bytes(v.size)))));
    if (!data.versions.length) versions.append(h('p', { class: 'small muted' }, t('config.noVersions')));
    verdict(null);
    touched();
  }

  const bar = tabs([['portforge', 'portforge.ini'], ['php', 'php.ini'], ['mysql', 'my.ini']], async (id) => {
    if (id !== file && dirty() && !(await ask(t('config.leave'), t('config.leaveText'), t('config.discard'), true))) {
      for (const b of bar.bar.children) b.setAttribute('aria-selected', String(b.dataset.id === file));
      return;
    }
    file = id;
    clearTimeout(timer);
    turn++;
    load();
  });
  const warn = (ev) => { if (dirty()) ev.preventDefault(); };
  window.addEventListener('beforeunload', warn);
  ctx.onLeave(() => { window.removeEventListener('beforeunload', warn); clearTimeout(timer); });
  el.append(bar.bar, h('div', { class: 'editor' },
    h('div', { class: 'block' }, path, text, result, h('div', { class: 'bar' }, save, undo, h('span', { class: 'small muted' }, t('config.safe')))),
    h('aside', { class: 'block' }, h('h2', null, t('config.versions')), versions)));
  bar.pick('portforge');
}
