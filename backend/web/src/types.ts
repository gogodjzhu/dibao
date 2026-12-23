// 共享类型：只保留管理端 bundle 使用的形状。用户端 Web 已随产品改版移除，
// 设备/用户侧交互全部迁移到 iOS App。

export interface UserSettings {
  interest_threshold: number;
  translation_display: boolean;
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
