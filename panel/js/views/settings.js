import { get, post } from '../api.js';
import { t, msg } from '../i18n.js';
import { h, icon, button, run, ask, toast } from '../dom.js';
import { status, refresh } from '../store.js';

/* key, kind, value when the file does not mention it, limits */
const GROUPS = {
  server: [
    ['server.http_port', 'number', 8080, 1, 65535], ['server.https', 'bool', 'on'], ['server.https_port', 'number', 8443, 1, 65535],
    ['server.default_site', 'text', ''], ['server.workers', 'number', 0, 0, 512], ['server.max_body_mb', 'number', 64, 1, 65536],
    ['server.request_timeout', 'number', 60, 1, 86400],
  ],
  php: [
    ['php.enabled', 'bool', 'on'], ['php.php_cgi', 'text', ''], ['php.fastcgi', 'text', ''], ['php.workers', 'number', 4, 1, 64],
    ['php.max_requests', 'number', 500, 1, 1000000], ['php.memory_mb', 'number', 512, 0, 65536],
  ],
  java: [['java.java', 'text', ''], ['java.memory_mb', 'number', 1024, 0, 1048576]],
  database: [
    ['database.autostart', 'bool', 'off'], ['database.dir', 'text', ''], ['database.port', 'number', 3306, 1, 65535],
    ['database.backup_hours', 'number', 24, 0, 8760], ['database.backup_keep', 'number', 7, 1, 1000],
  ],
  panel: [['admin.port', 'number', 8088, 1, 65535], ['admin.bind', 'text', '127.0.0.1']],
};
const isOn = (v) => /^(on|yes|true|1)$/i.test(v);

function group(id, values, reload) {
  const fields = GROUPS[id].map(([key, kind, def, min, max]) => {
    const now = values[key] ?? String(def), fid = `s-${key.replace('.', '-')}`;
    const hint = t(`set.${key}.hint`);
    if (kind === 'bool') {
      const input = h('input', { type: 'checkbox', id: fid, checked: isOn(now) });
      return { key, now: isOn(now) ? 'on' : 'off', get: () => (input.checked ? 'on' : 'off'),
        el: h('label', { class: 'check' }, input, h('span', null, t(`set.${key}`), hint && h('span', { class: 'hint' }, hint))) };
    }
    const input = h('input', { type: kind, id: fid, value: now, min, max, spellcheck: 'false', autocomplete: 'off' });
    return { key, now, get: () => input.value.trim(),
      el: h('div', { class: 'field' }, h('label', { for: fid }, t(`set.${key}`)), input, hint && h('span', { class: 'hint' }, hint)) };
  });
  const save = button(t('save'), { type: 'submit', kind: 'primary', disabled: true });
  const changed = () => Object.fromEntries(fields.filter((f) => f.get() !== f.now).map((f) => [f.key, f.get()]));
  const form = h('form', { class: 'panel block', novalidate: true }, h('h2', null, t(`set.${id}`)), h('div', { class: 'grid2' }, fields.map((f) => f.el)), h('div', null, save));
  const touch = () => { save.disabled = Object.keys(changed()).length === 0; };
  form.addEventListener('input', touch);
  form.addEventListener('submit', async (ev) => {
    ev.preventDefault();
    const send = changed();
    if (!Object.keys(send).length) return;
    if (await run(save, () => post('/api/settings', { values: send }), t('set.saved'))) {
      if (send['admin.port']) setTimeout(() => { location.port = send['admin.port']; }, 1500);
      else if (!send['admin.bind']) reload();
    }
    touch();
  });
  return form;
}

function reach(reload) {
  const card = (mode) => {
    const input = h('input', { type: 'radio', name: 'mode', value: mode, checked: status.mode === mode });
    input.addEventListener('change', async () => {
      if (mode === 'network' && !(await ask(t('set.network'), t('set.networkAsk'), t('set.networkYes')))) { reload(); return; }
      await run(null, () => post('/api/settings', { values: { 'server.mode': mode } }), t('set.saved'));
      await refresh();
      reload();
    });
    return h('label', { class: 'check' }, input, h('span', null, h('strong', null, t(`set.${mode}`)), h('span', { class: 'hint' }, t(`set.${mode}Hint`))));
  };
  return h('section', { class: 'panel block' }, h('h2', null, t('set.reach')), card('local'), card('network'),
    status.mode === 'network' && status.lan.length > 0 && h('p', { class: 'small' }, t('set.lan'), ' ',
      h('span', { class: 'mono' }, status.lan.map((ip) => `http://${ip.includes(':') ? `[${ip}]` : ip}:${status.http.port}/`).join('  '))));
}

function password() {
  const input = (id, auto) => h('input', { type: 'password', id, autocomplete: auto });
  const now = input('p-now', 'current-password'), next = input('p-new', 'new-password'), again = input('p-again', 'new-password');
  const field = (label, x) => h('div', { class: 'field' }, h('label', { for: x.id }, label), x);
  const save = button(t(status.passwordSet ? 'pw.change' : 'pw.set'), { type: 'submit', kind: 'primary' });
  const off = status.passwordSet && button(t('pw.remove'), { kind: 'danger', onclick: async (ev) => {
    const b = ev.currentTarget;
    if (await ask(t('pw.remove'), t('pw.removeText'), t('pw.remove'), true))
      run(b, () => post('/api/password', { current: now.value, password: '' }), t('pw.removed'));
  } });
  const form = h('form', { class: 'panel block', novalidate: true }, h('h2', null, t('pw.title')),
    h('p', { class: 'small muted' }, t(status.passwordSet ? 'pw.on' : 'pw.off')),
    h('div', { class: 'grid2' }, status.passwordSet && field(t('pw.current'), now), field(t('pw.new'), next), field(t('pw.again'), again)),
    h('div', { class: 'btns' }, save, off));
  form.addEventListener('submit', async (ev) => {
    ev.preventDefault();
    if (next.value !== again.value) { toast(t('pw.differ'), true); return; }
    if (next.value.length < 10) { toast(t('pw.short'), true); return; }
    /* The core then signs everybody out; the panel asks for the new one. */
    if (await run(save, () => post('/api/password', { current: now.value, password: next.value }), t('pw.saved'))) form.reset();
  });
  return form;
}

function credentials() {
  const out = h('div');
  return h('section', { class: 'panel block' }, h('h2', null, t('cred.title')), h('p', { class: 'small muted' }, t('cred.text')),
    h('div', null, button(t('cred.show'), { onclick: async (ev) => {
      const c = await run(ev.currentTarget, () => post('/api/db/credentials'));
      if (c) out.replaceChildren(h('div', { class: 'grid2' }, [['cred.host', c.host], ['port', c.port], ['cred.user', c.user], ['password', c.password]].map(([k, v]) =>
        h('div', null, h('div', { class: 'small muted' }, t(k)), h('div', { class: 'mono' }, String(v))))));
    } })), out);
}

export default function settings(el) {
  async function load() {
    let values;
    try {
      values = await get('/api/settings');
    } catch (e) {
      el.replaceChildren(h('div', { class: 'note bad' }, icon('bad'), h('div', { class: 'text' }, msg(e.message)), h('a', { class: 'btn', href: '#/config' }, t('nav.config'))));
      return;
    }
    el.replaceChildren(reach(load), group('server', values, load), group('php', values, load), group('java', values, load), group('database', values, load), credentials(),
      group('panel', values, load), password(),
      h('section', { class: 'panel block' }, h('h2', null, t('quit.title')), h('p', { class: 'small muted' }, t('quit.text')),
        h('p', { class: 'small muted mono' }, status.home),
        h('div', null, button(t('quit'), { kind: 'danger', onclick: async (ev) => {
          const b = ev.currentTarget;
          if (await ask(t('quit'), t('quit.ask'), t('quit'), true)) run(b, () => post('/api/shutdown'), t('quit.done'));
        } }, 'power'))));
  }
  load();
}
