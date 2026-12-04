import type { InterestStatus, UserSettings } from './types';

export interface AdminMe {
  username: string;
  admin_path: string;
}

export interface AdminCounts {
  users: number;
  devices: number;
  devices_online: number;
  sources: number;
  sources_active: number;
  subscriptions: number;
  items: number;
  items_today: number;
  ratings: number;
  nfc_opens: number;
}

export interface AdminSettings extends UserSettings {
  translation_enabled: boolean;
  registration_open: boolean;
  invite_required: boolean;
  default_interest_threshold: number;
  fetch_interval_minutes: number;
  max_age_hours: number;
  stocks_enabled: boolean;
  stocks_refresh_seconds: number;
  interest_model: string;
}

export interface AdminOverview {
  build: { version: string; revision: string };
  time: string;
  counts: AdminCounts;
  settings: AdminSettings;
  translation: TranslationStatus;
  interest: InterestStatus;
  proxies: ProxyStatus[];
  items_by_day: { day: string; count: number }[];
  storage_bytes: number;
}

export interface AdminUser {
  id: number;
  email: string;
  display_name: string;
  status: string;
  created_at: string;
  last_login_at?: string | null;
  subscriptions: number;
  devices: number;
}

export interface AdminInvite {
  id: number;
  code: string;
  note: string;
  max_uses: number;
  used_count: number;
  expires_at?: string | null;
  revoked_at?: string | null;
  created_by: string;
  created_at: string;
  expired: boolean;
  full: boolean;
}

export interface AdminSource {
  id: number;
  name: string;
  url: string;
  enabled: boolean;
  version: number;
  cover_url: string;
  subscribers: number;
  items: number;
  items_today: number;
  last_success_at?: string | null;
  last_error_at?: string | null;
  last_error: string;
  next_fetch_at?: string | null;
  fetch_state: string;
  last_proxy_id: string;
  image_failures: number;
}

export interface AdminDevice {
  id: number;
  device_id: string;
  name: string;
  model: string;
  firmware_version: string;
  status: string;
  online: boolean;
  last_seen?: string | null;
  bound_at?: string | null;
  created_at: string;
  nfc_slug: string;
  nfc_url: string;
  current_item_id?: number | null;
  current_title: string;
  user_email: string;
  user_name: string;
}

export interface AdminConfig {
  translation_enabled: boolean;
  registration_open: boolean;
  invite_required: boolean;
  default_interest_threshold: number;
  fetch_interval_minutes: number;
  max_age_hours: number;
  stocks_enabled: boolean;
  stocks_refresh_seconds: number;
  stocks: { code: string; name: string }[];
  interest_model: string;
  interest_configured: boolean;
  api_key_configured: boolean;
}

export interface ProxyStatus {
  id: string;
  online: boolean;
  capacity: number;
  running: number;
  last_seen: string;
}

export interface TranslationStatus {
  enabled: boolean;
  running: boolean;
  cooling_down: boolean;
  pending: number;
  processing: number;
  succeeded: number;
  skipped: number;
  failed: number;
  last_success_at?: string | null;
  last_error: string;
  next_retry_at?: string | null;
}

export interface AuditLog {
  id: number;
  admin: string;
  action: string;
  target: string;
  detail: string;
  ip: string;
  created_at: string;
}

export interface FetchJob {
  ID: string;
  Kind: string;
  FeedID: number;
  State: string;
  ProxyID: string;
  CreatedAt: string;
  CompletedAt?: string | null;
  ResultID: string;
}

function detectBase(): string {
  const meta = document.querySelector('meta[name="dibao-admin-base"]')?.getAttribute('content') ?? '';
  if (meta && meta !== '__ADMIN_BASE__') return meta.replace(/\/$/, '');
  const first = window.location.pathname.split('/').filter(Boolean)[0];
  return first ? `/${first}` : '/ops';
}

export const adminBase = detectBase();

export class AdminApiError extends Error {
  readonly status: number;
  constructor(message: string, status: number) {
    super(message);
    this.name = 'AdminApiError';
    this.status = status;
  }
}

async function parse<T>(res: Response): Promise<T> {
  if (res.status === 204) return null as T;
  const text = await res.text();
  let data: unknown = null;
  if (text) {
    try { data = JSON.parse(text); } catch { data = null; }
  }
  if (!res.ok) {
    const body = data as { error?: unknown } | null;
    throw new AdminApiError(
      body && typeof body.error === 'string' ? body.error : `请求失败（HTTP ${res.status}）`,
      res.status,
    );
  }
  return data as T;
}

async function request<T>(path: string, init?: RequestInit): Promise<T> {
  return parse<T>(await fetch(`${adminBase}/api${path}`, { credentials: 'same-origin', ...init }));
}

function json<T>(path: string, method: string, body: unknown): Promise<T> {
  return request<T>(path, { method, headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
}

export const adminApi = {
  login: (username: string, password: string) => json<AdminMe>('/login', 'POST', { username, password }),
  logout: () => request<{ ok: boolean }>('/logout', { method: 'POST' }),
  me: () => request<AdminMe>('/me'),
  overview: () => request<AdminOverview>('/overview'),
  users: (q = '') => request<{ users: AdminUser[] }>(`/users${q ? `?q=${encodeURIComponent(q)}` : ''}`),
  updateUser: (id: number, patch: { status?: string; password_reset?: boolean }) =>
    json<{ ok: boolean; temporary_password?: string }>(`/users/${id}`, 'PATCH', patch),
  invites: () => request<{ invites: AdminInvite[] }>('/invites'),
  createInvite: (input: { note: string; max_uses: number; expires_days: number }) => json<AdminInvite>('/invites', 'POST', input),
  revokeInvite: (id: number) => request<{ ok: boolean }>(`/invites/${id}`, { method: 'DELETE' }),
  sources: (q = '') => request<{ sources: AdminSource[] }>(`/sources${q ? `?q=${encodeURIComponent(q)}` : ''}`),
  updateSource: (id: number, name: string) => json<{ ok: boolean }>(`/sources/${id}`, 'PATCH', { name }),
  refreshSource: (id: number) => request<{ ok: boolean }>(`/sources/${id}/refresh`, { method: 'POST' }),
  deleteSource: (id: number, force = false) => request<{ ok: boolean }>(`/sources/${id}${force ? '?force=true' : ''}`, { method: 'DELETE' }),
  sourceItems: (id: number, offset = 0, limit = 30, q = '') =>
    request<{ items: { id: number; title: string; translated_title: string; url: string; published_at?: string | null; created_at: string; translation_status: string }[]; total: number; has_more: boolean }>(
      `/sources/${id}/items?offset=${offset}&limit=${limit}${q ? `&q=${encodeURIComponent(q)}` : ''}`,
    ),
  config: () => request<AdminConfig>('/config'),
  updateConfig: (patch: Partial<AdminConfig>) => json<AdminConfig>('/config', 'PUT', patch),
  proxies: () => request<{ proxies: ProxyStatus[] }>('/proxies'),
  translationStatus: () => request<TranslationStatus>('/translation/status'),
  translationRetry: () => request<TranslationStatus>('/translation/retry', { method: 'POST' }),
  interestStatus: () => request<InterestStatus>('/interest/status'),
  interestRetry: () => request<InterestStatus>('/interest/retry', { method: 'POST' }),
  interestRescore: () => request<InterestStatus>('/interest/rescore', { method: 'POST' }),
  devices: () => request<{ devices: AdminDevice[] }>('/devices'),
  unbindDevice: (id: number) => request<{ ok: boolean }>(`/devices/${id}/unbind`, { method: 'POST' }),
  audit: () => request<{ logs: AuditLog[] }>('/audit'),
  jobs: () => request<{ jobs: FetchJob[] }>('/jobs'),
};
