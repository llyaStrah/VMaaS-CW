import type {
  AdminFlavor,
  AdminImage,
  AdminProject,
  GlobalRole,
  ProjectMember,
  Quota,
  Session,
  UserSummary,
} from './types';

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

export interface ImageInput {
  providerImageId: string;
  name: string;
  osFamily: string;
  version: string;
}

export interface FlavorInput {
  name: string;
  vcpu: number;
  memoryMb: number;
  diskGb: number;
}

const query = (value: string) => (value ? `?query=${encodeURIComponent(value)}` : '');

export const adminApi = {
  projects: (search = '') =>
    request<{ items: AdminProject[] }>(`/api/v1/admin/projects${query(search)}`),
  createProject: (body: { name: string; ownerEmail?: string }) =>
    request<AdminProject>('/api/v1/admin/projects', { method: 'POST', body }),
  updateProject: (id: number, body: { name?: string; status?: string }) =>
    request<AdminProject>(`/api/v1/admin/projects/${id}`, { method: 'PATCH', body }),
  members: (id: number) =>
    request<{ projectId: number; items: ProjectMember[] }>(`/api/v1/admin/projects/${id}/members`),
  setMember: (projectId: number, userId: string, role: string) =>
    request<{ userId: string; role: string; changed: boolean }>(
      `/api/v1/admin/projects/${projectId}/members/${userId}`,
      { method: 'PUT', body: { role } },
    ),
  removeMember: (projectId: number, userId: string) =>
    request<void>(`/api/v1/admin/projects/${projectId}/members/${userId}`, { method: 'DELETE' }),
  quotas: (id: number) =>
    request<{ projectId: number; items: Quota[] }>(`/api/v1/admin/projects/${id}/quotas`),
  updateQuotas: (id: number, limits: Record<string, number>) =>
    request<{ projectId: number; items: Quota[] }>(`/api/v1/admin/projects/${id}/quotas`, {
      method: 'PATCH',
      body: limits,
    }),
  users: (search = '') => request<{ items: UserSummary[] }>(`/api/v1/admin/users${query(search)}`),
  roles: () => request<{ items: GlobalRole[] }>('/api/v1/admin/roles'),
  updateUser: (id: string, body: { roles?: string[]; status?: string }) =>
    request<UserSummary>(`/api/v1/admin/users/${id}`, { method: 'PATCH', body }),
  images: () => request<{ items: AdminImage[] }>('/api/v1/admin/catalog/images'),
  createImage: (body: ImageInput) =>
    request<AdminImage>('/api/v1/admin/catalog/images', { method: 'POST', body }),
  updateImage: (id: number, body: Partial<ImageInput> & { active?: boolean }) =>
    request<AdminImage>(`/api/v1/admin/catalog/images/${id}`, { method: 'PATCH', body }),
  deleteImage: (id: number) =>
    request<void>(`/api/v1/admin/catalog/images/${id}`, { method: 'DELETE' }),
  flavors: () => request<{ items: AdminFlavor[] }>('/api/v1/admin/catalog/flavors'),
  createFlavor: (body: FlavorInput) =>
    request<AdminFlavor>('/api/v1/admin/catalog/flavors', { method: 'POST', body }),
  updateFlavor: (id: number, body: Partial<FlavorInput> & { active?: boolean }) =>
    request<AdminFlavor>(`/api/v1/admin/catalog/flavors/${id}`, { method: 'PATCH', body }),
  deleteFlavor: (id: number) =>
    request<void>(`/api/v1/admin/catalog/flavors/${id}`, { method: 'DELETE' }),
};
