/* The only place that talks to the core. */
let csrf = '';

export class ApiError extends Error {
  constructor(status, message) {
    super(message);
    this.status = status;
  }
}

async function call(method, path, body, again) {
  const headers = {};
  if (method === 'POST') {
    headers['Content-Type'] = 'application/json';
    headers['X-CSRF-Token'] = csrf;
  }
  let res;
  try {
    res = await fetch(path, {
      method, headers, cache: 'no-store', credentials: 'same-origin',
      body: method === 'POST' ? JSON.stringify(body || {}) : undefined,
    });
  } catch {
    throw new ApiError(0, 'PortForge does not answer');
  }
  const data = await res.json().catch(() => ({}));
  if (res.ok) return data;
  if (res.status === 401 && path !== '/api/login') {
    /* Sessions end when the core restarts; without a password a new one just opens. */
    if (!again && (await session()).authenticated) return call(method, path, body, true);
    document.dispatchEvent(new Event('pf:signin'));
  }
  throw new ApiError(res.status, data.error || res.statusText);
}

export const get = (path) => call('GET', path);
export const post = (path, body) => call('POST', path, body);

export async function session() {
  const s = await get('/api/session');
  csrf = s.csrf;
  return s;
}

export async function login(password) {
  const s = await post('/api/login', { password });
  csrf = s.csrf;
  return s;
}

export const query = (params) => new URLSearchParams(params).toString();
