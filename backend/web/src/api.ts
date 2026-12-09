import type {
  AuthPayload,
  Device,
  Feed,
  FeedItemList,
  FeedPreview,
  InterestStatus,
  InterestView,
  Overview,
  PomodoroOverview,
  PomodoroPairing,
  PomodoroSettings,
  StockItem,
  User,
  UserSettings,
} from './types';

export class ApiError extends Error {
  readonly status: number;
  readonly code: string;

  constructor(message: string, status: number, code = '') {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.code = code;
  }
}

async function parse<T>(res: Response): Promise<T> {
  if (res.status === 204) return null as T;
  const text = await res.text();
  let data: unknown = null;
  if (text) {
    try {
      data = JSON.parse(text);
    } catch {
      data = null;
    }
  }
  if (!res.ok) {
    const body = data as { error?: unknown; code?: unknown } | null;
    throw new ApiError(
      body && typeof body.error === 'string' ? body.error : `请求失败（HTTP ${res.status}）`,
      res.status,
      body && typeof body.code === 'string' ? body.code : '',
    );
  }
  return data as T;
}

async function request<T>(path: string, init?: RequestInit): Promise<T> {
  return parse<T>(await fetch(path, { credentials: 'same-origin', ...init }));
}

function json<T>(path: string, method: string, body: unknown): Promise<T> {
  return request<T>(path, {
    method,
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
}

export const api = {
  authConfig: () => request<{ registration_open: boolean; invite_required: boolean }>('/api/auth/config'),
  login: (email: string, password: string) => json<AuthPayload>('/api/auth/login', 'POST', { email, password }),
  register: (input: { invite_code: string; email: string; password: string; display_name: string }) =>
    json<AuthPayload>('/api/auth/register', 'POST', input),
  logout: () => request<{ ok: boolean }>('/api/auth/logout', { method: 'POST' }),
  me: () => request<AuthPayload>('/api/me'),
  changePassword: (current_password: string, new_password: string) =>
    json<{ ok: boolean }>('/api/me/password', 'POST', { current_password, new_password }),

  overview: () => request<Overview>('/api/overview'),
  feeds: () => request<{ feeds: Feed[] }>('/api/feeds'),
  previewFeed: (url: string) => json<FeedPreview>('/api/feeds/preview', 'POST', { url }),
  createFeed: (input: { url: string; name?: string; alias?: string; enabled?: boolean; interest_filter_enabled?: boolean }) =>
    json<Feed>('/api/feeds', 'POST', input),
  updateFeed: (id: number, patch: { alias?: string; enabled?: boolean; interest_filter_enabled?: boolean }) =>
    json<Feed>(`/api/feeds/${id}`, 'PATCH', patch),
  deleteFeed: (id: number) => request<{ ok: boolean }>(`/api/feeds/${id}`, { method: 'DELETE' }),
  refreshFeed: (id: number) => request<{ ok: boolean }>(`/api/feeds/${id}/refresh`, { method: 'POST' }),
  feedItems: (id: number, opts: { offset?: number; limit?: number; q?: string; hideFiltered?: boolean } = {}) => {
    const params = new URLSearchParams({
      offset: String(opts.offset ?? 0),
      limit: String(opts.limit ?? 30),
    });
    if (opts.q) params.set('q', opts.q);
    if (opts.hideFiltered) params.set('hide_filtered', 'true');
    return request<FeedItemList>(`/api/feeds/${id}/items?${params}`);
  },
  uploadCover: async (id: number, file: File) => {
    const form = new FormData();
    form.append('image', file);
    return request<Feed>(`/api/feeds/${id}/cover`, { method: 'POST', body: form });
  },
  clearCover: (id: number) => request<Feed>(`/api/feeds/${id}/cover`, { method: 'DELETE' }),

  devices: () => request<{ devices: Device[] }>('/api/devices'),
  claimDevice: (code: string, name: string) => json<Device>('/api/devices/claim', 'POST', { code, name }),
  updateDevice: (id: number, name: string) => json<Device>(`/api/devices/${id}`, 'PATCH', { name }),
  unbindDevice: (id: number) => request<{ ok: boolean }>(`/api/devices/${id}/unbind`, { method: 'POST' }),

  devicePomodoro: (id: number) => request<PomodoroOverview>(`/api/devices/${id}/pomodoro`),
  updateDevicePomodoro: (id: number, patch: Partial<PomodoroSettings>) =>
    json<PomodoroOverview>(`/api/devices/${id}/pomodoro`, 'PUT', patch),
  startPomodoroEnroll: (id: number) =>
    json<PomodoroPairing>(`/api/devices/${id}/pomodoro/enroll`, 'POST', {}),
  cancelPomodoroEnroll: (id: number) =>
    request<PomodoroPairing>(`/api/devices/${id}/pomodoro/enroll`, { method: 'DELETE' }),
  clearPomodoroPairing: (id: number) =>
    request<PomodoroPairing>(`/api/devices/${id}/pomodoro/pairing`, { method: 'DELETE' }),

  interest: () => request<InterestView>('/api/interest'),
  updateInterest: (patch: { preferences?: string; threshold?: number; rescore?: boolean }) =>
    json<InterestView>('/api/interest', 'PUT', patch),
  interestStatus: () => request<InterestStatus>('/api/interest/status'),
  retryInterest: () => request<InterestStatus>('/api/interest/retry', { method: 'POST' }),
  rescoreInterest: () => request<InterestStatus>('/api/interest/rescore', { method: 'POST' }),

  settings: () => request<{ translation_display: boolean; translation_enabled: boolean }>('/api/settings'),
  updateSettings: (translation_display: boolean) =>
    json<{ translation_display: boolean; translation_enabled: boolean }>('/api/settings', 'PUT', { translation_display }),

  stocks: () => request<{ refresh_seconds: number; stocks: StockItem[] }>('/api/stocks'),
  addStock: (market: string, code: string, alias = '') =>
    json<StockItem>('/api/stocks', 'POST', { market, code, alias }),
  updateStockAlias: (id: number, alias: string) => json<StockItem>(`/api/stocks/${id}`, 'PATCH', { alias }),
  deleteStock: (id: number) => request<{ ok: boolean }>(`/api/stocks/${id}`, { method: 'DELETE' }),
};

export type { User, UserSettings };
