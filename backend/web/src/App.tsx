import { App as AntApp, Button, ConfigProvider, Grid, Layout, Segmented, Space, Tabs, Tooltip, Typography, theme as antdTheme } from 'antd';
import {
  ApiOutlined,
  DashboardOutlined,
  DesktopOutlined,
  FieldTimeOutlined,
  LineChartOutlined,
  LogoutOutlined,
  MoonOutlined,
  ReadOutlined,
  SettingOutlined,
  SunOutlined,
  ThunderboltOutlined,
  WifiOutlined,
} from '@ant-design/icons';
import zhCN from 'antd/locale/zh_CN';
import { BrowserRouter, Navigate, Route, Routes, useLocation, useNavigate } from 'react-router-dom';
import { useAuth, AuthProvider, RequireAuth } from './auth';
import { ThemeSurface } from './ThemeSurface';
import { useThemeMode } from './theme';
import type { ThemeMode } from './theme';
import { LoginPage } from './pages/LoginPage';
import { RegisterPage } from './pages/RegisterPage';
import { OverviewPage } from './pages/OverviewPage';
import { FeedsPage } from './pages/FeedsPage';
import { DevicesPage } from './pages/DevicesPage';
import { InterestPage } from './pages/InterestPage';
import { StocksPage } from './pages/StocksPage';
import { SettingsPage } from './pages/SettingsPage';
import { PairPage } from './pages/PairPage';
import { FocusPage } from './pages/FocusPage';

const { Text } = Typography;

const NAV = [
  { key: '/', label: '概览', icon: <DashboardOutlined /> },
  { key: '/feeds', label: '订阅', icon: <ReadOutlined /> },
  { key: '/devices', label: '设备', icon: <WifiOutlined /> },
  { key: '/focus', label: '专注', icon: <FieldTimeOutlined /> },
  { key: '/interest', label: '兴趣', icon: <ThunderboltOutlined /> },
  { key: '/stocks', label: '行情', icon: <LineChartOutlined /> },
  { key: '/settings', label: '设置', icon: <SettingOutlined /> },
];

interface ShellProps {
  mode: ThemeMode;
  onModeChange: (mode: ThemeMode) => void;
}

function Shell({ mode, onModeChange }: ShellProps) {
  const { token } = antdTheme.useToken();
  const screens = Grid.useBreakpoint();
  const navigate = useNavigate();
  const location = useLocation();
  const { user, build, logout } = useAuth();
  const compact = !screens.md;
  const baseVersion = build?.version.split('-')[0];
  const versionLabel = baseVersion?.startsWith('v')
    ? `${baseVersion}${build?.version === baseVersion ? '' : ' · 开发版'}`
    : '开发版';
  const footerText = build ? `dibao · 多租户 RSS 显示平台 · ${versionLabel}` : 'dibao · 多租户 RSS 显示平台';
  const active = NAV.find((item) => item.key !== '/' && location.pathname.startsWith(item.key))?.key ?? '/';

  return (
    <Layout style={{ minHeight: '100vh' }}>
      <Layout.Header
        style={{
          position: 'sticky', top: 0, zIndex: 20, display: 'flex', alignItems: 'center',
          gap: 12, paddingInline: compact ? 12 : 24, background: token.colorBgContainer,
          borderBottom: `1px solid ${token.colorBorderSecondary}`, height: 56, lineHeight: 'normal',
        }}
      >
        <Space size={8} style={{ flex: 1, minWidth: 0 }}>
          <ApiOutlined style={{ fontSize: 20, color: token.colorPrimary }} />
          <Text strong style={{ fontSize: 16, whiteSpace: 'nowrap' }}>dibao</Text>
          {!compact && <Text type="secondary">我的订阅</Text>}
        </Space>
        <Space size={compact ? 6 : 12}>
          {!compact && <Text type="secondary">{user?.display_name}</Text>}
          <Segmented<ThemeMode>
            size="small"
            value={mode}
            onChange={onModeChange}
            options={[
              { value: 'auto', icon: <DesktopOutlined />, title: '跟随系统' },
              { value: 'light', icon: <SunOutlined />, title: '浅色' },
              { value: 'dark', icon: <MoonOutlined />, title: '深色' },
            ]}
          />
          <Tooltip title="退出登录">
            <Button
              icon={<LogoutOutlined />}
              onClick={async () => {
                await logout();
                navigate('/login', { replace: true });
              }}
            />
          </Tooltip>
        </Space>
      </Layout.Header>
      <Layout.Content style={{ padding: compact ? 12 : 24, maxWidth: 1280, width: '100%', margin: '0 auto' }}>
        <Tabs
          activeKey={active}
          onChange={(key) => navigate(key)}
          items={NAV.map((item) => ({ key: item.key, label: <Space size={4}>{item.icon}{item.label}</Space> }))}
          style={{ marginBottom: 4 }}
        />
        <Routes>
          <Route path="/" element={<OverviewPage />} />
          <Route path="/feeds" element={<FeedsPage />} />
          <Route path="/devices" element={<DevicesPage />} />
          <Route path="/focus" element={<FocusPage />} />
          <Route path="/interest" element={<InterestPage />} />
          <Route path="/stocks" element={<StocksPage />} />
          <Route path="/settings" element={<SettingsPage />} />
          <Route path="*" element={<Navigate to="/" replace />} />
        </Routes>
      </Layout.Content>
      <Layout.Footer style={{ textAlign: 'center', padding: '8px 16px 20px' }}>
        <Tooltip title={build ? `${build.version} · ${build.revision}` : undefined}>
          <Text type="secondary" style={{ fontSize: 12, overflowWrap: 'anywhere' }}>{footerText}</Text>
        </Tooltip>
      </Layout.Footer>
    </Layout>
  );
}

export default function App() {
  // 主题状态只在这里持有，避免 Shell 与 ConfigProvider 各自读写 localStorage 而不同步。
  const { mode, setMode, dark } = useThemeMode();
  const algorithm = dark ? antdTheme.darkAlgorithm : antdTheme.defaultAlgorithm;
  return (
    <ConfigProvider locale={zhCN} theme={{ algorithm, token: { colorPrimary: '#1677ff', borderRadius: 8, fontSize: 14 } }}>
      <ThemeSurface dark={dark} />
      <AntApp>
        <BrowserRouter>
          <AuthProvider>
            <Routes>
              <Route path="/login" element={<LoginPage />} />
              <Route path="/register" element={<RegisterPage />} />
              <Route path="/pair" element={<RequireAuth><PairPage /></RequireAuth>} />
              <Route path="/*" element={<RequireAuth><Shell mode={mode} onModeChange={setMode} /></RequireAuth>} />
            </Routes>
          </AuthProvider>
        </BrowserRouter>
      </AntApp>
    </ConfigProvider>
  );
}
