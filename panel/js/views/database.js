import { get, post, query } from '../api.js';
import { t, msg, num, bytes, duration } from '../i18n.js';
import { h, icon, button, state, run, table, tabs, empty } from '../dom.js';
import { status, refresh } from '../store.js';

const PAGE = 100;

function cell(v) {
  if (v === null) return h('td', { class: 'null' }, 'NULL');
  return h('td', { title: v.length > 40 ? v : null }, v.length > 500 ? `${v.slice(0, 500)}\u2026` : v);
}

/* A result set as a table: {columns, rows}. */
export function grid(r) {
  if (!r.columns.length) return h('p', { class: 'muted' }, t('db.noRows'));
  return table(r.columns, h('tbody', null, r.rows.map((row) => h('tr', null, row.map(cell)))), 'result');
}

const asObjects = (r) => (r ? r.rows.map((row) => Object.fromEntries(r.columns.map((c, i) => [c, row[i]]))) : []);

export default function database(el, ctx) {
  let schema = '', shown = null;
  const tree = h('div', { class: 'tree' }), content = h('div', { class: 'block' });
  const page = h('div', { class: 'split' }, tree, content);
  const gate = h('div');
  el.append(gate, page);

  ctx.onStatus((s) => {
    const d = s.database, up = d.state === 'running';
    const now = `${d.installed}/${d.state}`;
    if (now === shown) return;
    shown = now;
    page.hidden = !up;
    gate.hidden = up;
    if (up) loadTree();
    else gate.replaceChildren(empty(state(d.installed ? d.state : 'missing'),
      h('p', null, d.installed ? (d.error ? msg(d.error) : t('db.offText')) : t('db.missingText')),
      d.installed && (d.state === 'stopped' || d.state === 'failed') && button(t('db.start'), { kind: 'primary', onclick: (ev) =>
        run(ev.currentTarget, async () => { await post('/api/service', { name: 'database', action: 'start' }); await refresh(); }) }, 'play')));
  });

  /* ---- left: databases and tables ---- */
  const mark = (b) => {
    for (const x of tree.querySelectorAll('[aria-current]')) x.removeAttribute('aria-current');
    b?.setAttribute('aria-current', 'true');
  };

  async function loadTree() {
    const data = await get('/api/db/schemas');
    tree.replaceChildren(...asObjects(data.results[0]).map((s) => {
      const tables = h('div', { hidden: true });
      const b = h('button', { type: 'button', 'aria-expanded': 'false', onclick: async () => {
        const open = tables.hidden;
        tables.hidden = !open;
        b.setAttribute('aria-expanded', String(open));
        schema = s.name;
        if (open) await loadTables(s.name, tables);
      } }, icon('chevron'), s.name, h('span', { class: 'count' }, s.tables));
      return h('div', null, b, tables);
    }));
    if (!content.childElementCount) consoleView();
  }

  async function loadTables(name, box) {
    const data = await get(`/api/db/tables?${query({ schema: name })}`);
    const list = asObjects(data.results[0]);
    box.replaceChildren(...list.map((x) => {
      const b = h('button', { type: 'button', class: 'leaf', onclick: () => { mark(b); rowsView(name, x.name, 0); } }, x.name);
      return b;
    }));
    if (!list.length) box.append(h('p', { class: 'leaf small muted' }, t('db.noTables')));
  }

  /* ---- right ---- */
  const bar = () => {
    const x = tabs([['console', t('db.console')], ['health', t('db.health')]], (id) => {
      mark(null);
      if (id === 'console') consoleView();
      else healthView();
    });
    return x.bar;
  };
  function show(active, ...kids) {
    const b = bar();
    for (const x of b.children) x.setAttribute('aria-selected', String(x.dataset.id === active));
    content.replaceChildren(b, ...kids);
  }

  async function rowsView(db, name, offset) {
    schema = db;
    const data = await get(`/api/db/rows?${query({ schema: db, table: name, offset })}`);
    const [columns, rows] = data.results;
    const more = rows && rows.rows.length === PAGE;
    show('', h('div', { class: 'head' }, h('h2', { class: 'grow' }, `${db}.${name}`),
      offset > 0 && button(t('previous'), { onclick: () => rowsView(db, name, offset - PAGE) }),
      more && button(t('next'), { onclick: () => rowsView(db, name, offset + PAGE) })),
    h('p', { class: 'small muted' }, rows?.rows.length ? t('db.rowRange', { from: num(offset + 1), to: num(offset + rows.rows.length) }) : t('db.noRows')),
    rows?.rows.length ? grid(rows) : null,
    h('h3', null, t('db.structure')), columns ? grid(columns) : null);
  }

  let draft = '';
  function consoleView() {
    const sql = h('textarea', { rows: 7, spellcheck: 'false', 'aria-label': 'SQL', placeholder: 'SELECT \u2026', value: draft });
    const target = h('input', { type: 'text', value: schema, placeholder: t('db.schema'), 'aria-label': t('db.schema') });
    const write = h('input', { type: 'checkbox' });
    const out = h('div', { class: 'block' });
    const go = button(t('db.run'), { kind: 'primary', onclick: () => exec() }, 'play');
    async function exec() {
      draft = sql.value;
      go.disabled = true;
      out.replaceChildren(h('p', { class: 'muted' }, t('working')));
      try {
        const r = await post('/api/db/query', { sql: sql.value, schema: target.value.trim(), write: write.checked });
        const count = r.results.reduce((n, x) => n + x.rows.length, 0);
        out.replaceChildren(h('p', { class: 'small muted' }, t('db.done', { ms: num(r.ms), rows: num(count) }),
          r.truncated || r.results.some((x) => x.rows.length >= r.maxRows) ? ` ${t('db.cut', { n: num(r.maxRows) })}` : ''), ...r.results.map(grid));
        if (write.checked) loadTree();
      } catch (e) {
        out.replaceChildren(h('div', { class: 'note bad' }, icon('bad'), h('div', { class: 'text pre mono' }, msg(e.message))));
      }
      go.disabled = false;
    }
    sql.addEventListener('keydown', (ev) => {
      if (ev.key === 'Enter' && (ev.ctrlKey || ev.metaKey)) {
        ev.preventDefault();
        exec();
      }
    });
    show('console', sql, h('div', { class: 'bar' }, h('div', null, target),
      h('label', { class: 'check' }, write, h('span', null, t('db.write'))), h('span', { class: 'grow' }), h('span', { class: 'small muted' }, t('db.keys')), go),
    h('p', { class: 'small muted' }, t('db.readonly')), out);
  }

  async function healthView() {
    const data = await get('/api/db/health');
    const v = asObjects(data.results[0])[0] || {};
    const st = Object.fromEntries((data.results[1]?.rows || []).map(([k, x]) => [k, x]));
    const hits = Number(st.Innodb_buffer_pool_read_requests || 0), reads = Number(st.Innodb_buffer_pool_reads || 0);
    const facts = [
      [t('db.version'), v.version],
      [t('uptime'), st.Uptime && duration(Number(st.Uptime) * 1000)],
      [t('connections'), st.Threads_connected && `${num(st.Threads_connected)} / ${num(v.max_connections)}`],
      [t('db.queries'), st.Questions && num(st.Questions)],
      [t('db.slow'), st.Slow_queries && num(st.Slow_queries)],
      [t('db.aborted'), st.Aborted_connects && num(st.Aborted_connects)],
      [t('db.buffer'), v.buffer_pool && bytes(v.buffer_pool)],
      /* The counters are too rough to compare right after a start. */
      [t('db.hit'), hits > 10000 && reads <= hits && `${num((1 - reads / hits) * 100, 1)} %`],
      [t('db.free'), status && bytes(status.database.diskFree)],
    ].filter(([, x]) => x);
    show('health', h('div', { class: 'panel' }, h('div', { class: 'grid2' }, facts.map(([k, x]) =>
      h('div', null, h('div', { class: 'small muted' }, k), h('div', null, x))))),
    h('h3', null, t('db.processes')), data.results[2] ? grid(data.results[2]) : null,
    h('div', null, button(t('refresh'), { onclick: () => healthView() }, 'restart')));
  }
}
