import { get, post } from '../api.js';
import { t, msg } from '../i18n.js';
import { h, icon, button, run, table, toggle, dialog, ask, empty, toast } from '../dom.js';
import { status, refresh } from '../store.js';
import { movePort } from './overview.js';

export const getSites = () => get('/api/sites');
const names = (site) => site.domains.split(',').map((d) => d.trim()).filter(Boolean);

export function siteUrl(site, s, domain) {
  const name = domain || names(site).find((d) => !d.startsWith('*')) || 'localhost';
  const tls = site.force_https && s?.http.https;
  const port = tls ? s.http.httpsPort : s?.http.port;
  return `${tls ? 'https' : 'http'}://${name}${port && port !== (tls ? 443 : 80) ? `:${port}` : ''}/`;
}

/* ---- the form ---- */
function field(id, label, value, hint, props = {}) {
  const input = h('input', { type: 'text', id: `f-${id}`, value: value ?? '', spellcheck: 'false', autocomplete: 'off', ...props });
  const el = h('div', { class: 'field' }, h('label', { for: `f-${id}` }, label), input, hint && h('span', { class: 'hint' }, hint));
  return { el, input };
}

function check(label, on, hint) {
  const input = h('input', { type: 'checkbox', checked: !!on });
  return { el: h('label', { class: 'check' }, input, h('span', null, label, hint && h('span', { class: 'hint' }, hint))), input };
}

function edit(site, done) {
  const fresh = !site;
  const s = site || { name: '', domains: '', root: '', runtime: 'static', enabled: true, network: false, https: true };
  const f = {
    name: field('name', t('site.name'), s.name, t('site.nameHint'), { maxlength: 40 }),
    domains: field('domains', t('site.domains'), s.domains, t('site.domainsHint')),
    root: field('root', t('site.root'), s.root, t('site.rootHint')),
    index: field('index', t('site.index'), s.index),
    fallback: field('fallback', t('site.fallback'), s.fallback, t('site.fallbackHint'), { placeholder: '/index.php' }),
    cert: field('cert', t('site.cert'), s.cert, t('site.certHint')),
    key: field('key', t('site.key'), s.key),
    jar: field('jar', t('site.jar'), s.jar, t('site.jarHint')),
    java_args: field('java_args', t('site.javaArgs'), s.java_args, null, { placeholder: '-Xmx512m' }),
    app_args: field('app_args', t('site.appArgs'), s.app_args, t('site.appArgsHint'), { placeholder: '--server.port={port}' }),
    health_path: field('health_path', t('site.health'), s.health_path, t('site.healthHint'), { placeholder: '/health' }),
    stop_path: field('stop_path', t('site.stopPath'), s.stop_path, t('site.stopHint')),
    upstream: field('upstream', t('site.upstream'), s.upstream, null, { placeholder: 'http://127.0.0.1:3000' }),
  };
  const c = {
    create: check(t('site.create'), fresh),
    enabled: check(t('site.enabled'), s.enabled),
    network: check(t('site.network'), s.network, t('site.networkHint')),
    https: check('HTTPS', s.https, t('site.httpsHint')),
    force_https: check(t('site.force'), s.force_https),
    listing: check(t('site.listing'), s.listing),
    livereload: check(t('site.reload'), s.livereload, t('site.reloadHint')),
  };
  if (!status?.tlsAvailable) c.https.input.disabled = c.force_https.input.disabled = true;

  const radios = ['static', 'php', 'java', 'proxy'].map((r) =>
    h('label', null, h('input', { type: 'radio', name: 'runtime', value: r, checked: s.runtime === r }), t(`runtime.${r}`)));
  const runtime = () => radios.map((l) => l.firstChild).find((i) => i.checked).value;
  const files = h('div', { class: 'block' }, f.root.el, fresh && c.create.el);
  const java = h('div', { class: 'block' }, f.jar.el, h('div', { class: 'grid2' }, f.java_args.el, f.app_args.el, f.health_path.el, f.stop_path.el));
  const more = h('div', { class: 'grid2' }, f.index.el, f.fallback.el, c.listing.el, c.livereload.el);
  const show = () => {
    const r = runtime(), disk = r === 'static' || r === 'php';
    files.hidden = more.hidden = !disk;
    java.hidden = r !== 'java';
    f.upstream.el.hidden = r !== 'proxy';
  };
  for (const l of radios) l.firstChild.addEventListener('change', show);
  show();
  if (fresh) {
    /* Sensible values follow the name until the person changes them. */
    let last = '';
    f.name.input.addEventListener('input', () => {
      const n = f.name.input.value.trim().toLowerCase();
      if (f.domains.input.value === (last && `${last}.test`)) f.domains.input.value = n && `${n}.test`;
      if (f.root.input.value === (last && `sites/${last}`)) f.root.input.value = n && `sites/${n}`;
      last = n;
    });
  }
  const error = h('p', { class: 'errline pre', role: 'alert' });
  const save = button(t('save'), { type: 'submit', kind: 'primary' });
  const box = dialog(fresh ? t('site.add') : t('site.edit', { name: s.name }), [
    h('div', { class: 'field' }, h('span', { class: 'label' }, t('site.runtime')), h('div', null, h('div', { class: 'segments' }, radios))),
    h('div', { class: 'grid2' }, f.name.el, f.domains.el), files, java, f.upstream.el,
    h('div', { class: 'grid2' }, c.enabled.el, c.network.el, c.https.el, c.force_https.el),
    h('details', { open: !!(s.cert || s.fallback) }, h('summary', null, t('more')),
      h('div', { class: 'block' }, more, h('div', { class: 'grid2' }, f.cert.el, f.key.el))),
    error,
  ], [button(t('cancel'), { onclick: () => box.close() }), save], true);
  box.querySelector('form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    const body = { original: fresh ? '' : s.name, runtime: runtime(), create: fresh && c.create.input.checked };
    for (const [k, v] of Object.entries(f)) body[k] = v.input.value.trim();
    for (const k of ['enabled', 'network', 'https', 'force_https', 'listing', 'livereload']) body[k] = c[k].input.checked;
    save.disabled = true;
    try {
      await post('/api/sites', body);
      box.close();
      toast(t('site.saved'));
      done();
    } catch (e) {
      error.textContent = msg(e.message);
    }
    save.disabled = false;
  });
  f.name.input.focus();
}

/* ---- the page ---- */
export default function sites(el) {
  const list = h('div', { class: 'block' }), hosts = h('section', { class: 'block' }), ports = h('section', { class: 'block' });
  const add = button(t('site.add'), { kind: 'primary', onclick: () => edit(null, load) }, 'plus');
  el.append(h('section', { class: 'block' }, h('div', { class: 'head' }, h('p', { class: 'muted grow' }, t('sites.intro')), add), list), hosts, ports);

  const change = (site, values) => run(null, () => post('/api/sites', { name: site.name, original: site.name, runtime: site.runtime, ...values }));

  function row(site) {
    const flip = (key) => async (on, box) => {
      if (key === 'network' && on && !(await ask(t('site.network'), t('site.networkAsk', { name: site.name }), t('site.networkYes')))) {
        box.checked = false;
        return;
      }
      if (!(await change(site, { [key]: on }))) box.checked = !on;
      load();
    };
    const where = site.runtime === 'java' ? site.jar : site.runtime === 'proxy' ? site.upstream : site.root;
    return h('tr', null,
      h('td', null, h('div', { class: 'name' }, site.name), h('div', { class: 'small muted mono' }, where),
        (site.runtime === 'static' || site.runtime === 'php') && !site.folderExists && h('div', { class: 'errline' }, t('site.noFolder'))),
      h('td', null, names(site).map((d) => h('div', null, d.startsWith('*') ? d
        : h('a', { href: siteUrl(site, status, d), target: '_blank', rel: 'noopener' }, d)))),
      h('td', null, t(`runtime.${site.runtime}`)),
      h('td', { class: 'fit' }, toggle(`HTTPS: ${site.name}`, site.https, flip('https'), !status?.tlsAvailable)),
      h('td', { class: 'fit' }, toggle(`${t('site.network')}: ${site.name}`, site.network, flip('network'))),
      h('td', { class: 'fit' }, toggle(`${t('site.enabled')}: ${site.name}`, site.enabled, flip('enabled'))),
      h('td', { class: 'fit' }, h('div', { class: 'btns' },
        button(t('edit'), { onclick: () => edit(site, load), 'aria-label': `${t('edit')}: ${site.name}` }, 'edit'),
        button(t('remove'), { kind: 'danger', 'aria-label': `${t('remove')}: ${site.name}`, onclick: async () => {
          if (await ask(t('site.remove', { name: site.name }), t('site.removeText'), t('remove'), true) &&
              await run(null, () => post('/api/sites/delete', { name: site.name }), t('site.removed'))) load();
        } }, 'trash'))));
  }

  function drawHosts(x) {
    if (!x.names) {
      hosts.replaceChildren();
      return;
    }
    hosts.replaceChildren(h('h2', null, t('hosts.title')),
      h('div', { class: `note ${x.current ? 'info' : 'warn'}` }, icon(x.current ? 'good' : 'warn'),
        h('div', { class: 'text' }, h('div', null, t(x.current ? 'hosts.current' : 'hosts.needed')),
          h('div', { class: 'small mono' }, x.names.split(',').join(', ')),
          !x.ok && h('div', { class: 'small' }, msg(x.message), ' ', t('hosts.command'), ' ', h('code', null, x.command))),
        !x.current && button(t('hosts.apply'), { kind: 'primary', onclick: (ev) => run(ev.currentTarget, async () => {
          const r = await post('/api/hosts');
          drawHosts(r);
          if (r.ok) toast(t('hosts.done'));
        }) })),
      h('p', { class: 'small muted' }, t('hosts.explain', { path: x.path })));
  }

  function drawPorts(items) {
    ports.replaceChildren(h('h2', null, t('ports.title')), table([t('service'), { text: t('port'), class: 'num' }, t('status'), ''],
      h('tbody', null, items.map((p) => h('tr', null,
        h('td', null, p.name === 'Panel' ? t('panel') : p.name), h('td', { class: 'num' }, String(p.port)),
        h('td', null, p.ours ? h('span', { class: 'state good' }, icon('good'), t('ports.ours'))
          : p.free ? h('span', { class: 'state off' }, icon('off'), t('ports.free'))
            : h('span', { class: 'state bad' }, icon('bad'), p.ownerName ? t('ports.taken', { name: p.ownerName, pid: p.ownerPid }) : t('ports.takenUnknown'))),
        h('td', { class: 'fit' }, !p.ours && !p.free && p.suggestion > 0 && button(t('ports.use', { port: p.suggestion }), {
          onclick: async (ev) => { await movePort(ev.currentTarget, p.setting); load(); } })))))));
  }

  async function load() {
    const [data, hostState, portState] = await Promise.all([getSites(), get('/api/hosts'), get('/api/ports'), refresh()]);
    list.replaceChildren();
    if (data.problems)
      list.append(h('div', { class: 'note bad' }, icon('bad'),
        h('div', { class: 'text' }, h('strong', null, t('config.broken')), h('div', { class: 'pre' }, msg(data.problems))),
        h('a', { class: 'btn', href: '#/config' }, t('nav.config'))));
    list.append(data.sites.length
      ? table([t('site.site'), t('site.domains'), t('site.runtime'), 'HTTPS', t('site.networkShort'), t('site.enabledShort'), ''], h('tbody', null, data.sites.map(row)))
      : empty(h('p', null, t('sites.none')), button(t('site.add'), { kind: 'primary', onclick: () => edit(null, load) }, 'plus')));
    drawHosts(hostState);
    drawPorts(portState);
  }
  load();
}
