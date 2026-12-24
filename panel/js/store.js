/* The shared status: polled once, used by every view. */
import { get } from './api.js';

const SAMPLES = 90;
export const history = { cpu: [], mem: [], conns: [], rate: [] };
export let status = null;
const listeners = new Set();
let running = null;

export function subscribe(fn) {
  listeners.add(fn);
  if (status) fn(status);
  return () => listeners.delete(fn);
}

function push(name, value) {
  const list = history[name];
  list.push({ at: Date.now(), value });
  if (list.length > SAMPLES) list.shift();
}

/* Counters become rates by comparing two samples. */
function derive(s, old) {
  s.at = performance.now();
  s.cpu = null;
  s.rate = null;
  s.usage = {};
  if (!old || s.uptimeMs < old.uptimeMs) return;
  const span = s.at - old.at, total = s.system.cpuTotal - old.system.cpuTotal;
  if (span < 200 || total <= 0) return;
  const share = (now, before) => Math.max(0, ((now - before) / span / s.system.cpus) * 100);
  s.cpu = Math.min(100, ((s.system.cpuBusy - old.system.cpuBusy) / total) * 100);
  s.rate = Math.max(0, ((s.http.requests - old.http.requests) / span) * 1000);
  s.usage.core = share(s.system.selfCpuMs, old.system.selfCpuMs);
  for (const v of s.services) {
    const b = old.services.find((x) => x.name === v.name && x.pid === v.pid);
    if (b) s.usage[v.name] = share(v.cpuMs, b.cpuMs);
  }
}

async function load() {
  const s = await get('/api/status');
  derive(s, status);
  if (s.cpu === null && status) {
    s.cpu = status.cpu;
    s.rate = status.rate;
  }
  status = s;
  if (s.cpu !== null) push('cpu', s.cpu);
  if (s.rate !== null) push('rate', s.rate);
  push('mem', s.system.memTotal ? (s.system.memUsed / s.system.memTotal) * 100 : 0);
  push('conns', s.http.connections);
  for (const fn of listeners) fn(s);
}

export function refresh() {
  if (!running) running = load().finally(() => { running = null; });
  return running;
}
