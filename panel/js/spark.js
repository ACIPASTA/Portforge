/* A tile with a number and its last three minutes. Moving along the line shows
 * the earlier values in place of the current one. */
import { h, svg } from './dom.js';
import { t, duration } from './i18n.js';

const W = 200, H = 44;

export function tile(label, format, { max, meter } = {}) {
  const value = h('div', { class: 'value' }, '\u2013'), sub = h('div', { class: 'sub' });
  const line = svg('path', { class: 'line' }), area = svg('path', { class: 'area' });
  const cross = svg('line', { class: 'cross', y1: 0, y2: H, visibility: 'hidden' });
  const chart = svg('svg', { class: 'spark', viewBox: `0 0 ${W} ${H}`, preserveAspectRatio: 'none', role: 'img' },
    svg('line', { class: 'base', x1: 0, x2: W, y1: H - 0.5, y2: H - 0.5 }), area, line, cross);
  const fillBar = meter && h('i');
  const bar = meter && h('div', { class: 'meter', role: 'meter', 'aria-label': label, 'aria-valuemin': '0', 'aria-valuemax': '100' }, fillBar);
  const el = h('div', { class: 'tile' }, h('div', { class: 'label' }, label), value, bar, sub, chart);
  let points = [], note = '', hover = null;

  const draw = () => {
    if (hover !== null && hover >= points.length) hover = null;
    const last = points.at(-1), shown = hover === null ? last : points[hover];
    value.textContent = shown ? format(shown.value) : '\u2013';
    sub.textContent = hover === null || !last ? note : t('ago', { time: duration(last.at - shown.at) });
    cross.setAttribute('visibility', hover === null ? 'hidden' : 'visible');
    if (hover !== null) {
      const x = (hover / Math.max(1, points.length - 1)) * W;
      cross.setAttribute('x1', x);
      cross.setAttribute('x2', x);
    }
  };
  chart.addEventListener('pointermove', (ev) => {
    if (points.length < 2) return;
    const box = chart.getBoundingClientRect();
    hover = Math.max(0, Math.min(points.length - 1, Math.round(((ev.clientX - box.left) / box.width) * (points.length - 1))));
    draw();
  });
  chart.addEventListener('pointerleave', () => { hover = null; draw(); });

  return {
    el,
    update(list, text) {
      points = list;
      note = text || '';
      const top = max || Math.max(4, ...points.map((p) => p.value)) * 1.15;
      const xy = points.map((p, i) => [(i / Math.max(1, points.length - 1)) * W, H - 2 - (Math.min(p.value, top) / top) * (H - 5)]);
      const d = xy.map(([x, y], i) => `${i ? 'L' : 'M'}${x.toFixed(1)} ${y.toFixed(1)}`).join('');
      line.setAttribute('d', points.length > 1 ? d : '');
      area.setAttribute('d', points.length > 1 ? `${d}L${W} ${H}L0 ${H}Z` : '');
      const last = points.at(-1)?.value ?? 0;
      chart.setAttribute('aria-label', `${label}: ${format(last)}`);
      if (meter) {
        bar.className = `meter ${last >= 90 ? 'full' : last >= 75 ? 'high' : ''}`;
        bar.setAttribute('aria-valuenow', String(Math.round(last)));
        fillBar.style.width = `${Math.min(100, last)}%`;
      }
      draw();
    },
  };
}
