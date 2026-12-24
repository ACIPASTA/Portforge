import { get, query } from '../api.js';
import { t, num, bytes, clock } from '../i18n.js';
import { h, icon, button, tabs } from '../dom.js';

const KEEP = 1000;

/* A list that grows at the top while it is not paused. */
function feed(ctx, { heads, fetch, row, match }) {
  const body = h('tbody');
  const box = h('div', { class: 'feed' }, h('table', null, h('thead', null, h('tr', null, heads.map((x) =>
    h('th', { scope: 'col', class: x.class || '' }, x.text ?? x)))), body));
  const none = h('p', { class: 'muted', hidden: true });
  let since = 0, entries = [], paused = false, turn = 0;

  const draw = () => {
    const seen = entries.filter(match);
    body.replaceChildren(...seen.map((e) => (e.el ||= row(e))).reverse());
    none.textContent = t(entries.length ? 'insp.noMatch' : 'insp.empty');
    none.hidden = seen.length > 0;
  };
  const load = async () => {
    if (paused) return;
    const mine = turn, data = await fetch(since);
    if (mine !== turn) return;
    if (data.next < since) { /* the core was restarted */
      since = 0;
      entries = [];
      return;
    }
    since = data.next;
    if (!data.entries.length && entries.length) return;
    entries = entries.concat(data.entries).slice(-KEEP);
    draw();
  };
  ctx.every(1000, load);
  const pause = button(t('insp.pause'), { 'aria-pressed': 'false', onclick: () => {
    paused = !paused;
    pause.setAttribute('aria-pressed', String(paused));
    pause.replaceChildren(icon(paused ? 'play' : 'pause'), h('span', null, t(paused ? 'insp.resume' : 'insp.pause')));
  } }, 'pause');
  const clear = button(t('insp.clear'), { onclick: () => { entries = []; draw(); } });
  return { box, none, pause, clear, draw, entries: () => entries,
    reload() { turn++; since = 0; entries = []; load(); } };
}

const option = (value, text) => h('option', { value }, text);

function headers(title, lines) {
  return h('dl', null, h('dt', null, h('strong', null, title)), h('dd', null, ''), lines.map((l) => {
    const i = l.indexOf(':');
    return i > 0 ? [h('dt', null, l.slice(0, i)), h('dd', null, l.slice(i + 1).trim())] : null;
  }));
}

function traffic(ctx) {
  const search = h('input', { type: 'search', placeholder: t('insp.search'), 'aria-label': t('insp.search') });
  const kind = h('select', { 'aria-label': t('status') }, option('0', t('insp.all')), option('400', t('insp.errors')), option('500', t('insp.server')));
  const list = feed(ctx, {
    heads: [t('time'), t('insp.method'), t('insp.address'), t('status'), { text: t('insp.latency'), class: 'num' }, { text: t('size'), class: 'num' }, t('site.site')],
    fetch: (since) => get(`/api/traffic?${query({ since })}`),
    match: (e) => e.status >= Number(kind.value) && `${e.method} ${e.host}${e.target} ${e.status} ${e.client}`.toLowerCase().includes(search.value.trim().toLowerCase()),
    row(e) {
      let more = null;
      const tr = h('tr', { class: 'pick', tabindex: '0', 'aria-expanded': 'false' },
        h('td', { class: 'fit' }, clock(e.time)), h('td', { class: 'fit' }, e.method), h('td', { class: 'target' }, h('span', { class: 'muted' }, e.host), e.target),
        h('td', { class: 'fit' }, h('span', { class: `code c${Math.floor(e.status / 100)}` }, String(e.status))),
        h('td', { class: 'num' }, e.latencyUs < 1000 ? `${num(e.latencyUs)} \u00b5s` : `${num(e.latencyUs / 1000, e.latencyUs < 10000 ? 1 : 0)} ms`),
        h('td', { class: 'num' }, bytes(e.bytesOut)), h('td', { class: 'fit' }, e.site, e.runtime && h('span', { class: 'muted' }, ` ${e.runtime}`)));
      const flip = () => {
        if (more) {
          more.remove();
          more = null;
        } else {
          more = h('tr', null, h('td', { colspan: 7 }, h('div', { class: 'headers' }, h('h3', null, t('insp.from', { client: e.client, size: bytes(e.bytesIn) })),
            headers(t('insp.request'), e.requestHeaders), headers(t('insp.response'), e.responseHeaders))));
          tr.after(more);
        }
        tr.setAttribute('aria-expanded', String(!!more));
      };
      tr.addEventListener('click', flip);
      tr.addEventListener('keydown', (ev) => {
        if (ev.key === 'Enter' || ev.key === ' ') {
          ev.preventDefault();
          flip();
        }
      });
      return tr;
    },
  });
  search.addEventListener('input', list.draw);
  kind.addEventListener('change', list.draw);
  return [h('div', { class: 'bar' }, search, kind, h('span', { class: 'grow' }), list.pause, list.clear), list.box, list.none];
}

const LEVEL = { debug: 'off', info: 'off', warn: 'warn', error: 'bad' };

function logs(ctx) {
  const search = h('input', { type: 'search', placeholder: t('insp.search'), 'aria-label': t('insp.search') });
  const level = h('select', { 'aria-label': t('insp.level') }, ['debug', 'info', 'warn', 'error'].map((l) => option(l, t(`level.min.${l}`))));
  level.value = 'info';
  const source = h('select', { 'aria-label': t('insp.source') }, option('', t('insp.allSources')));
  const known = new Set();
  const list = feed(ctx, {
    heads: [t('time'), t('insp.level'), t('insp.source'), t('insp.message')],
    async fetch(since) {
      const data = await get(`/api/logs?${query({ since, level: level.value })}`);
      for (const e of data.entries) {
        if (known.has(e.source)) continue;
        known.add(e.source);
        source.append(option(e.source, e.source));
      }
      return data;
    },
    match: (e) => (!source.value || e.source === source.value) && e.message.toLowerCase().includes(search.value.trim().toLowerCase()),
    row: (e) => h('tr', null, h('td', { class: 'fit' }, clock(e.time)),
      h('td', { class: 'fit' }, h('span', { class: `state ${LEVEL[e.level]}` }, icon(LEVEL[e.level] === 'off' ? 'off' : LEVEL[e.level]), t(`level.${e.level}`))),
      h('td', { class: 'fit' }, e.source), h('td', { class: 'message' }, e.message)),
  });
  search.addEventListener('input', list.draw);
  source.addEventListener('change', list.draw);
  level.addEventListener('change', list.reload);
  return [h('div', { class: 'bar' }, search, level, source, h('span', { class: 'grow' }), list.pause, list.clear), list.box, list.none];
}

export default function inspector(el, ctx) {
  const views = { traffic: h('div', { class: 'block' }), logs: h('div', { class: 'block', hidden: true }) };
  const bar = tabs([['traffic', t('insp.traffic')], ['logs', t('insp.logs')]], (id) => {
    for (const [k, v] of Object.entries(views)) v.hidden = k !== id;
    if (!views[id].childElementCount) views[id].append(...(id === 'logs' ? logs(ctx) : traffic(ctx)));
  });
  el.append(bar.bar, views.traffic, views.logs);
  bar.pick('traffic');
}
