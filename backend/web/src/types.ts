export interface User {
  id: number;
  email: string;
  display_name: string;
}

export interface StockItem {
  id: number;
  code: string;
  name: string;
  alias: string;
  has_quote: boolean;
  change_pct?: number;
}

export interface UserSettings {
  interest_preferences: string;
  interest_threshold: number;
  translation_display: boolean;
  updated_at?: string;
}

export interface BuildInfo {
  version: string;
  revision: string;
}

export interface AuthPayload {
  user: User;
  settings: UserSettings;
  build?: BuildInfo;
}

export interface Feed {
  id: number;
  source_id: number;
  name: string;
  source_name: string;
  alias: string;
  url: string;
  site_url: string;
  description: string;
  enabled: boolean;
  source_enabled: boolean;
  interest_filter_enabled: boolean;
  cover_url: string;
  created_at: string;
  last_success_at?: string | null;
  last_error_at?: string | null;
  last_error: string;
  next_fetch_at?: string | null;
  fetch_state: string;
  item_count: number;
  today_count: number;
}

export interface Device {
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
}

export interface PomodoroSettings {
  enabled: boolean;
  focus_minutes: number;
  break_minutes: number;
  away_timeout_seconds: number;
  rssi_threshold: number;
  min_focus_minutes: number;
  report_sessions: boolean;
}

export interface PomodoroPairing {
  enrolled: boolean;
  fingerprint: string;
  enrolled_at?: string | null;
  enroll_requested: boolean;
  enroll_expires_at?: string | null;
  clear_requested: boolean;
}

export interface PomodoroState {
  present: boolean;
  state: string;
  since?: string | null;
  last_seen_at?: string | null;
  rssi: number;
  updated_at?: string;
}

export interface PomodoroTodayStats {
  work_seconds: number;
  rest_seconds: number;
  pomodoros: number;
  breaks: number;
}

export interface PomodoroDayStats extends PomodoroTodayStats {
  date: string;
}

export interface PomodoroSession {
  session_id: string;
  kind: 'work' | 'rest';
  started_at: string;
  ended_at: string;
  duration_seconds: number;
  pomodoros: number;
  completed: boolean;
  source: string;
}

export interface PomodoroStats {
  today: PomodoroTodayStats;
  week: PomodoroDayStats[];
  recent: PomodoroSession[];
}

export interface PomodoroOverview {
  settings: PomodoroSettings;
  pairing: PomodoroPairing;
  state: PomodoroState;
  stats: PomodoroStats;
}

export interface Counts {
  subscriptions: number;
  devices: number;
  devices_online: number;
  items_today: number;
  ratings: number;
  nfc_opens: number;
}

export interface RecentItem {
  id: number;
  title: string;
  source: string;
  published_at?: string | null;
  created_at: string;
}

export interface InterestStatus {
  configured: boolean;
  model: string;
  paused: boolean;
  last_success_at?: string | null;
  last_error: string;
  pending: number;
  processing: number;
  succeeded: number;
  failed: number;
}

export interface Overview {
  user: User;
  counts: Counts;
  feeds: Feed[];
  devices: Device[];
  recent: RecentItem[];
  interest: InterestStatus;
  server_time: string;
}

export interface FeedItem {
  id: number;
  title: string;
  original_title: string;
  translated_title: string;
  url: string;
  published_at?: string | null;
  created_at: string;
  image_url: string;
  interest_score?: number | null;
  interest_status: string;
  interest_stale: boolean;
  interest_model: string;
  interest_confidence?: number | null;
  interest_scored_at?: string | null;
  interest_error: string;
}

export interface FeedItemList {
  items: FeedItem[];
  total: number;
  has_more: boolean;
  policy: string;
  threshold: number;
  interest_filter_enabled: boolean;
}

export interface PreviewItem {
  title: string;
  url: string;
  published_at?: string | null;
}

export interface FeedPreview {
  url: string;
  title: string;
  description: string;
  items: PreviewItem[];
  item_count: number;
}

export interface InterestView {
  preferences: string;
  threshold: number;
  configured: boolean;
  model: string;
  status: InterestStatus;
  filtered_feeds: number;
}
