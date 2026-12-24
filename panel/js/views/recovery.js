import { get, post, query } from '../api.js';
import { t, msg, bytes, dateTime } from '../i18n.js';
import { h, icon, button, state, run, table, ask, dialog, fill } from '../dom.js';
import { refresh } from '../store.js';

const GOOD = new Set(['recovered', 'adopted', 'aria-repaired', 'rebuilt', 'config-rollback']);
const BAD = new Set(['crash', 'gave-up', 'hang', 'memory-limit', 'start-failed', 'aria-repair-failed', 'rebuild-failed']);

async function report(name) {
  const r = await get(`/api/crash?${query({ name })}`);
  dialog(t('crash.title', { name: r.service }), [
    h('p', null, `${dateTime(r.time)} \u00b7 ${msg(r.detail)}`),
    h('h3', null, t('crash.log')),
    h('pre', { class: 'diff' }, r.log ? r.log.split('\n').map((l) => h('div', null, l || ' ')) : h('div', null, t('crash.empty'))),
  ], null, true);
}

export default function recovery(el, ctx) {
  const summary = h('div', { class: 'block' }), backups = h('div'), events = h('div');
  const checked = h('div', { class: 'block' });
  let up = false, rescue = 0, list = [];

  async function command(btn, path, body, done) {
    const r = await run(btn, () => post(path, body), done);
    await Promise.all([load(), refresh()]);
    return r;
  }

  const actions = {
    check: button(t('rec.check'), { onclick: async (ev) => {
      const r = await run(ev.currentTarget, () => post('/api/db/check'));
      if (r) checked.replaceChildren(h('h3', null, t('rec.result')), h('pre', { class: 'diff' }, r.report.trim().split('\n').map((l) => h('div', null, l || ' '))));
    } }, 'good'),
    backup: button(t('rec.backup'), { kind: 'primary', onclick: (ev) => command(ev.currentTarget, '/api/db/backup', {}, t('rec.backupDone')) }, 'plus'),
    rescue: button(t('rec.rescue'), { onclick: async (ev) => {
      const b = ev.currentTarget;
      const level = h('select', { id: 'level' }, [1, 2, 3].map((n) => h('option', { value: n }, t(`rec.level${n}`))));
      const go = button(t('rec.rescue'), { kind: 'primary', onclick: () => { box.close(); command(b, '/api/db/rescue', { level: Number(level.value) }); } });
      const box = dialog(t('rec.rescue'), [h('p', null, t('rec.rescueText')), h('div', { class: 'field' }, h('label', { for: 'level' }, t('rec.level')), level)],
        [button(t('cancel'), { onclick: () => box.close() }), go]);
    } }, 'recovery'),
    normal: button(t('rec.normal'), { onclick: (ev) => command(ev.currentTarget, '/api/db/rescue', { level: 0 }) }, 'restart'),
  };

  el.append(
    h('section', { class: 'block' }, h('div', { class: 'head' }, h('h2', { class: 'grow' }, t('rec.database')),
      h('div', { class: 'btns' }, actions.check, actions.rescue, actions.normal)), summary, checked),
    h('section', { class: 'block' }, h('div', { class: 'head' }, h('h2', { class: 'grow' }, t('rec.backups')), actions.backup),
      h('p', { class: 'small muted', id: 'plan' }), backups),
    h('section', { class: 'block' }, h('h2', null, t('rec.history')), events));

  ctx.onStatus((s) => {
    const d = s.database;
    up = d.state === 'running';
    if (d.rescue !== rescue) { rescue = d.rescue; drawBackups(); }
    actions.check.hidden = actions.backup.hidden = !up;
    actions.rescue.hidden = !d.installed || rescue > 0;
    actions.normal.hidden = !rescue;
    el.querySelector('#plan').textContent = d.backupHours ? t('rec.plan', { hours: d.backupHours, keep: d.backupKeep }) : t('rec.noPlan');
    const damaged = d.corrupt || d.crashedTables, text = d.findings.trim();
    fill(summary,
      h('div', { class: `note ${damaged || d.state === 'failed' ? 'bad' : rescue ? 'warn' : 'info'}` },
        icon(damaged || d.state === 'failed' ? 'bad' : rescue ? 'warn' : up ? 'good' : 'off'),
        h('div', { class: 'text' },
          h('div', null, h('strong', null, damaged ? t('rec.damaged') : rescue ? t('rec.inRescue') : d.state === 'failed' ? t('rec.failed')
            : d.recovered ? t('rec.recovered') : up ? t('rec.healthy') : d.installed ? t('rec.off') : t('db.missing')),
            up || !d.installed || d.state === 'stopped' || d.state === 'failed' ? null : [' ', state(d.state)]),
          text && h('div', { class: 'pre small' }, msg(text)),
          d.error && h('div', { class: 'pre small' }, msg(d.error)),
          rescue > 0 && h('div', { class: 'small' }, t('rec.rescueNext')))));
  });

  function drawBackups() {
    if (!list.length) {
      backups.replaceChildren(h('p', { class: 'muted' }, t('rec.noBackups')));
      return;
    }
    backups.replaceChildren(table([t('rec.when'), t('rec.kind'), { text: t('size'), class: 'num' }, ''], h('tbody', null, list.map((b) => h('tr', null,
      h('td', null, h('div', null, dateTime(b.time)), h('div', { class: 'small muted mono' }, b.name)),
      h('td', null, t(`rec.kind.${b.kind}`)), h('td', { class: 'num' }, bytes(b.size)),
      h('td', { class: 'fit' }, h('div', { class: 'btns' },
        !rescue && button(t('rec.restore'), { onclick: async (ev) => {
          const btn = ev.currentTarget;
          if (await ask(t('rec.restore'), t('rec.restoreText', { when: dateTime(b.time) }), t('rec.restore'), true))
            command(btn, '/api/db/restore', { name: b.name }, t('rec.restored'));
        } }, 'restart'),
        rescue > 0 && button(t('rec.rebuild'), { kind: 'primary', onclick: async (ev) => {
          const btn = ev.currentTarget;
          if (await ask(t('rec.rebuild'), t('rec.rebuildText', { when: dateTime(b.time) }), t('rec.rebuild'), true))
            command(btn, '/api/db/rebuild', { name: b.name }, t('rec.rebuilt'));
        } }, 'recovery'),
        button(t('delete'), { kind: 'danger', 'aria-label': `${t('delete')}: ${b.name}`, onclick: async (ev) => {
          const btn = ev.currentTarget;
          if (await ask(t('rec.deleteTitle'), t('rec.deleteText', { name: b.name }), t('delete'), true)) command(btn, '/api/db/backup/delete', { name: b.name });
        } }, 'trash'))))))));
  }

  async function load() {
    const [db, history] = await Promise.all([get('/api/db'), get('/api/history')]);
    if (JSON.stringify(db.backups) !== JSON.stringify(list)) {
      list = db.backups;
      drawBackups();
    }
    if (!list.length) drawBackups();
    if (!history.length) {
      fill(events, h('p', { class: 'muted' }, t('rec.noHistory')));
      return;
    }
    const rows = history.map((x) => h('tr', null,
      h('td', { class: 'fit' }, dateTime(x.time)), h('td', { class: 'fit' }, x.service),
      h('td', { class: 'fit' }, h('span', { class: `state ${GOOD.has(x.event) ? 'good' : BAD.has(x.event) ? 'bad' : 'warn'}` },
        icon(GOOD.has(x.event) ? 'good' : BAD.has(x.event) ? 'bad' : 'warn'), t(`event.${x.event}`))),
      h('td', { class: 'small pre' }, msg(x.detail.trim())),
      h('td', { class: 'fit' }, x.report && h('button', { type: 'button', class: 'btn', 'data-report': x.report }, t('crash.open')))));
    fill(events, table([t('time'), t('service'), t('rec.event'), t('details'), ''], h('tbody', null, rows)));
  }
  events.addEventListener('click', (ev) => {
    const b = ev.target.closest('[data-report]');
    if (b) run(b, () => report(b.dataset.report));
  });
  ctx.every(4000, load);
}
