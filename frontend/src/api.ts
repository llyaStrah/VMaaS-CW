import type { Session } from './types';

const ACCESS_KEY = 'vmaas.accessToken';
const REFRESH_KEY = 'vmaas.refreshToken';

export class ApiError extends Error {
  constructor(
    message: string,
    public readonly status: number,
    public readonly code: string,
  ) {
    super(message);
    this.name = 'ApiError';
  }
}

export const tokens = {
  access: (): string | null => localStorage.getItem(ACCESS_KEY),
  refresh: (): string | null => localStorage.getItem(REFRESH_KEY),
  save(session: Session): void {
    localStorage.setItem(ACCESS_KEY, session.accessToken);
    localStorage.setItem(REFRESH_KEY, session.refreshToken);
  },
  clear(): void {
    localStorage.removeItem(ACCESS_KEY);
    localStorage.removeItem(REFRESH_KEY);
  },
};

let refreshInFlight: Promise<boolean> | null = null;

async function refreshSession(): Promise<boolean> {
  const refreshToken = tokens.refresh();
  if (!refreshToken) return false;
  if (!refreshInFlight) {
    refreshInFlight = fetch('/api/v1/auth/refresh', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ refreshToken }),
    })
      .then(async (response) => {
        if (!response.ok) return false;
        tokens.save((await response.json()) as Session);
        return true;
      })
      .catch(() => false)
      .finally(() => {
        refreshInFlight = null;
      });
  }
  return refreshInFlight;
}

interface RequestOptions {
  method?: string;
  body?: unknown;
  idempotencyKey?: string;
  signal?: AbortSignal;
  anonymous?: boolean;
}

async function raw(path: string, options: RequestOptions, retry: boolean): Promise<Response> {
  const headers: Record<string, string> = {};
  if (options.body !== undefined) headers['Content-Type'] = 'application/json';
  if (options.idempotencyKey) headers['Idempotency-Key'] = options.idempotencyKey;
  const access = tokens.access();
  if (access && !options.anonymous) headers.Authorization = `Bearer ${access}`;

  const response = await fetch(path, {
    method: options.method ?? 'GET',
    headers,
    body: options.body === undefined ? undefined : JSON.stringify(options.body),
    signal: options.signal,
  });

  if (response.status === 401 && retry && !options.anonymous && (await refreshSession())) {
    return raw(path, options, false);
  }
  return response;
}

export async function request<T>(path: string, options: RequestOptions = {}): Promise<T> {
  const response = await raw(path, options, true);
  if (response.status === 204) return undefined as T;
  const text = await response.text();
  let payload: unknown = undefined;
  if (text) {
    try {
      payload = JSON.parse(text);
    } catch {
      payload = undefined;
    }
  }
  if (!response.ok) {
    const body = (payload ?? {}) as { message?: string; code?: string };
    throw new ApiError(
      body.message ?? `Ошибка запроса (${response.status})`,
      response.status,
      body.code ?? 'UNKNOWN',
    );
  }
  return payload as T;
}

export const api = {
  register: (email: string, password: string, displayName: string) =>
    request<Session>('/api/v1/auth/register', {
      method: 'POST',
      anonymous: true,
      body: { email, password, displayName },
    }),
  login: (email: string, password: string) =>
    request<Session>('/api/v1/auth/login', {
      method: 'POST',
      anonymous: true,
      body: { email, password },
    }),
  logout: () =>
    request<void>('/api/v1/auth/logout', {
      method: 'POST',
      body: { refreshToken: tokens.refresh() },
    }),
  me: () => request<{ user: import('./types').User }>('/api/v1/auth/me'),
  runtime: () => request<{ computeProvider: string; metricsProvider: string }>('/api/v1/runtime'),
};
