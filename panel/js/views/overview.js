import { post } from '../api.js';
import { t, msg, num, bytes, duration, percent } from '../i18n.js';
import { h, icon, button, state, run, patch, table, fill, ask } from '../dom.js';
import { history, refresh, status } from '../store.js';
import { tile } from '../spark.js';
import { getSites, siteUrl } from './sites.js';

/* One line per thing a person would start or stop. */
function services(s) {
  const of = (kind) => s.services.filter((v) => v.kind === kind);
  const sum = (list, key) => list.reduce((n, v) => n + (v[key] || 0), 0);
  const usage = (list) => list.reduce((n, v) => n + (s.usage[v.name] || 0), 0);
  const php = of('php'), up = php.filter((v) => v.state === 'running').length;
  const rows = [{
    id: 'http', name: t('svc.http'), state: s.http.state, error: s.http.error,
    detail: `${t('port')} ${s.http.port}${s.http.https ? ` \u00b7 HTTPS ${s.http.httpsPort}` : ''}`,
    rss: s.system.selfRss, cpu: s.usage.core, uptime: s.http.state === 'running' ? s.uptimeMs : 0,
  }, {
    id: 'php', name: 'PHP',
    state: !s.php.installed ? 'missing' : !s.php.running ? 'stopped' : s.php.external ? 'external' : up || !php.length ? 'running'
      : php.some((v) => v.state === 'failed') ? 'failed' : 'starting',
    detail: !s.php.installed ? t('php.missing') : s.php.external ? s.php.external
      : [s.php.version, php.length ? t('php.workers', { up, all: php.length }) : ''].filter(Boolean).join(' \u00b7 '),
    error: up ? '' : php.find((v) => v.error)?.error, rss: sum(php, 'rss'), cpu: usage(php),
    uptime: Math.max(0, ...php.map((v) => v.uptimeMs)), restarts: sum(php, 'restarts'),
  }];
  const db = of('database')[0] || {};
  rows.push({
    id: 'database', name: s.database.family, state: s.database.installed ? s.database.state : 'missing',
    detail: !s.database.installed ? t('db.missing') : `${t('port')} ${s.database.port}` + (s.database.rescue ? ` \u00b7 ${t('db.rescueOn')}` : ''),
    error: s.database.error, rss: db.rss, cpu: s.usage.database, uptime: db.uptimeMs, restarts: db.restarts,
  });
  for (const v of of('java'))
    rows.push({ id: v.name, name: v.name.replace(/^java-/, ''), state: v.state, detail: s.java.version || 'Java',
      error: v.error, rss: v.rss, cpu: s.usage[v.name], uptime: v.uptimeMs, restarts: v.restarts });
  return rows;
}

async function act(btn, name, action) {
  if (action === 'stop' && name === 'database' && !(await ask(t('db.stop'), t('db.stopText'), t('stop')))) return;
  await run(btn, () => post('/api/service', { name, action }));
  await refresh();
}

const CELLS = ['name', 'state', 'cpu', 'rss', 'uptime', 'restarts', 'actions'];
const parts = new WeakMap(); /* row -> its cells and buttons */

function serviceRow(r) {
  const cells = {}, b = {};
  for (const c of CELLS) cells[c] = h('td', { class: c === 'actions' ? 'fit' : ['name', 'state'].includes(c) ? '' : 'num' });
  for (const [action, ico] of [['start', 'play'], ['restart', 'restart'], ['stop', 'stop']])
    b[action] = button(t(action), { onclick: (ev) => act(ev.currentTarget, r.id, action), 'aria-label': `${t(action)}: ${r.name}` }, ico);
  cells.actions.append(h('div', { class: 'btns' }, b.start, b.restart, b.stop));
  const tr = h('tr', null, Object.values(cells));
  parts.set(tr, { cells, b });
  return tr;
}

function updateRow(tr, r) {
  const { cells: c, b } = parts.get(tr);
  const off = ['stopped', 'failed', 'missing'].includes(r.state), alive = r.rss > 0 && !off;
  fill(c.name, h('div', { class: 'name' }, r.name), h('div', { class: 'small muted' }, r.detail),
    r.error && h('div', { class: 'errline' }, msg(r.error)));
  fill(c.state, state(r.state));
  c.cpu.textContent = alive && r.cpu !== undefined ? percent(r.cpu) : '';
  c.rss.textContent = alive ? bytes(r.rss) : '';
  c.uptime.textContent = r.uptime ? duration(r.uptime) : '';
  c.restarts.textContent = r.restarts ? num(r.restarts) : '';
  b.start.hidden = !off || r.state === 'missing';
  b.restart.hidden = b.stop.hidden = off;
}

export async function movePort(btn, setting) {
  await run(btn, async () => {
    const r = await post('/api/ports', { setting });
    if (setting === 'admin.port') setTimeout(() => { location.port = r.port; }, 1500);
    else await refresh();
  }, t('ports.moved'));
}

function notes(s) {
  const list = [];
  if (s.http.state === 'failed')
    list.push(h('div', { class: 'note bad' }, icon('bad'),
      h('div', { class: 'text' }, h('strong', null, t('note.http')), ' ', msg(s.http.error)),
      h('button', { type: 'button', class: 'btn primary', 'data-act': 'port' }, t('ports.move'))));
  if (s.database.corrupt || s.database.crashedTables)
    list.push(h('div', { class: 'note bad' }, icon('bad'), h('div', { class: 'text pre' }, msg(s.database.findings.trim())),
      h('a', { class: 'btn', href: '#/recovery' }, t('nav.recovery'))));
  if (s.http.state === 'running' && s.http.rejected > 0)
    list.push(h('div', { class: 'note warn' }, icon('warn'), h('div', { class: 'text' }, t('note.rejected', { n: num(s.http.rejected) }))));
  return list;
}

export default function overview(el, ctx) {
  const top = h('div', { class: 'block' });
  const cpu = tile(t('cpu'), percent, { max: 100, meter: true });
  const mem = tile(t('memory'), percent, { max: 100, meter: true });
  const conns = tile(t('connections'), (v) => num(v));
  const rate = tile(t('rate'), (v) => num(v, v > 0 && v < 10 ? 1 : 0));
  const body = h('tbody'), links = h('div', { class: 'sitelinks' });
  const all = h('div', { class: 'btns' },
    button(t('startAll'), { onclick: (ev) => act(ev.currentTarget, 'all', 'start') }, 'play'),
    button(t('stopAll'), { onclick: async (ev) => {
      const b = ev.currentTarget;
      if (await ask(t('stopAll'), t('stopAllText'), t('stopAll'))) act(b, 'all', 'stop');
    } }, 'stop'));
  top.addEventListener('click', (ev) => {
    const b = ev.target.closest('[data-act="port"]');
    if (b) movePort(b, 'server.http_port');
  });
  el.append(top,
    h('div', { class: 'tiles' }, cpu.el, mem.el, conns.el, rate.el),
    h('section', { class: 'block' }, h('div', { class: 'head' }, h('h2', { class: 'grow' }, t('services')), all),
      table([t('service'), t('status'), { text: t('cpu'), class: 'num' }, { text: t('memory'), class: 'num' },
        { text: t('uptime'), class: 'num' }, { text: t('restarts'), class: 'num' }, ''], body)),
    h('section', { class: 'block' }, h('div', { class: 'head' }, h('h2', { class: 'grow' }, t('nav.sites')),
      h('a', { class: 'btn', href: '#/sites' }, t('manage'))), links));

  ctx.onStatus((s) => {
    const n = notes(s);
    top.hidden = n.length === 0;
    fill(top, n);
    cpu.update(history.cpu, t('cpu.sub', { n: s.system.cpus }));
    mem.update(history.mem, t('mem.sub', { used: bytes(s.system.memUsed), all: bytes(s.system.memTotal) }));
    conns.update(history.conns, t('conns.sub', { busy: num(s.http.busy), all: num(s.http.workers) }));
    rate.update(history.rate, t('rate.sub', { n: num(s.http.requests), size: bytes(s.http.bytesOut) }));
    patch(body, services(s), (r) => r.id, serviceRow, updateRow);
  });
  getSites().then(({ sites }) => {
    const on = sites.filter((x) => x.enabled);
    links.replaceChildren(...on.map((x) => h('a', { class: 'btn', href: siteUrl(x, status), target: '_blank', rel: 'noopener' }, icon('open'), x.name)));
    if (!on.length) links.append(h('span', { class: 'muted' }, t('sites.none')));
  }).catch(() => {});
}
