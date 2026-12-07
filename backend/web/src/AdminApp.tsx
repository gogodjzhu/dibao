import { useState } from 'react';
import {
  App as AntApp, Button, ConfigProvider, Grid, Layout, Menu, Segmented, Space, Tooltip, Typography, theme as antdTheme,
} from 'antd';
import {
  AuditOutlined, CloudServerOutlined, DashboardOutlined, DesktopOutlined, InboxOutlined,
  LogoutOutlined, MoonOutlined, SafetyOutlined, SettingOutlined, SunOutlined, TeamOutlined, WifiOutlined,
} from '@ant-design/icons';
import zhCN from 'antd/locale/zh_CN';
import { BrowserRouter, Navigate, Route, Routes, useLocation, useNavigate } from 'react-router-dom';
import { adminBase } from './admin-api';
import { AdminAuthProvider, RequireAdmin, useAdminAuth } from './admin-auth';
import { ThemeSurface } from './ThemeSurface';
import { useThemeMode } from './theme';
import type { ThemeMode } from './theme';
import { AdminLoginPage } from './pages/AdminLoginPage';
import { AdminOverviewPage } from './pages/AdminOverviewPage';
import { AdminUsersPage } from './pages/AdminUsersPage';
import { AdminInvitesPage } from './pages/AdminInvitesPage';
import { AdminSourcesPage } from './pages/AdminSourcesPage';
import { AdminDevicesPage } from './pages/AdminDevicesPage';
import { AdminConfigPage } from './pages/AdminConfigPage';
import { AdminProxiesPage } from './pages/AdminProxiesPage';
import { AdminAuditPage } from './pages/AdminAuditPage';

const { Text } = Typography;

const NAV = [
  { key: '/', label: '概览', icon: <DashboardOutlined /> },
  { key: '/users', label: '用户', icon: <TeamOutlined /> },
  { key: '/invites', label: '邀请码', icon: <InboxOutlined /> },
  { key: '/sources', label: '共享源', icon: <CloudServerOutlined /> },
  { key: '/devices', label: '设备', icon: <WifiOutlined /> },
  { key: '/config', label: '全局配置', icon: <SettingOutlined /> },
  { key: '/proxies', label: '代理节点', icon: <CloudServerOutlined /> },
  { key: '/audit', label: '审计日志', icon: <AuditOutlined /> },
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
  const { admin, logout } = useAdminAuth();
  const [collapsed, setCollapsed] = useState(false);
  const compact = !screens.lg;
  const selected = NAV.find((item) => item.key !== '/' && location.pathname.startsWith(item.key))?.key ?? '/';

  return (
    <Layout style={{ minHeight: '100vh' }}>
      <Layout.Sider
        theme="light"
        collapsible
        collapsed={compact ? false : collapsed}
        onCollapse={setCollapsed}
        breakpoint="lg"
        collapsedWidth={compact ? 0 : 64}
        width={210}
        style={{ borderRight: `1px solid ${token.colorBorderSecondary}` }}
      >
        <div style={{ height: 56, display: 'flex', alignItems: 'center', gap: 8, paddingInline: 16, borderBottom: `1px solid ${token.colorBorderSecondary}` }}>
          <SafetyOutlined style={{ fontSize: 20, color: token.colorPrimary }} />
          {!collapsed && <Text strong>dibao 管理台</Text>}
        </div>
        <Menu
          mode="inline"
          selectedKeys={[selected]}
          items={NAV}
          onClick={({ key }) => navigate(key)}
          style={{ borderInlineEnd: 'none' }}
        />
      </Layout.Sider>
      <Layout>
        <Layout.Header
          style={{
            position: 'sticky', top: 0, zIndex: 20, display: 'flex', alignItems: 'center', gap: 12,
            paddingInline: compact ? 12 : 24, background: token.colorBgContainer,
            borderBottom: `1px solid ${token.colorBorderSecondary}`, height: 56, lineHeight: 'normal',
          }}
        >
          <Text strong style={{ flex: 1, minWidth: 0 }}>{NAV.find((n) => n.key === selected)?.label ?? '概览'}</Text>
          <Space size={compact ? 6 : 12}>
            {!compact && <Text type="secondary">{admin?.username}</Text>}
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
            <Tooltip title="退出管理台">
              <Button icon={<LogoutOutlined />} onClick={async () => { await logout(); navigate('/login', { replace: true }); }} />
            </Tooltip>
          </Space>
        </Layout.Header>
        <Layout.Content style={{ padding: compact ? 12 : 24, maxWidth: 1500, width: '100%', margin: '0 auto' }}>
          <Routes>
            <Route path="/" element={<AdminOverviewPage />} />
            <Route path="/users" element={<AdminUsersPage />} />
            <Route path="/invites" element={<AdminInvitesPage />} />
            <Route path="/sources" element={<AdminSourcesPage />} />
            <Route path="/devices" element={<AdminDevicesPage />} />
            <Route path="/config" element={<AdminConfigPage />} />
            <Route path="/proxies" element={<AdminProxiesPage />} />
            <Route path="/audit" element={<AdminAuditPage />} />
            <Route path="*" element={<Navigate to="/" replace />} />
          </Routes>
        </Layout.Content>
      </Layout>
    </Layout>
  );
}

export default function AdminApp() {
  // 主题状态只在这里持有，避免 Shell 与 ConfigProvider 各自读写 localStorage 而不同步。
  const { mode, setMode, dark } = useThemeMode();
  const algorithm = dark ? antdTheme.darkAlgorithm : antdTheme.defaultAlgorithm;
  return (
    <ConfigProvider locale={zhCN} theme={{ algorithm, token: { colorPrimary: '#1677ff', borderRadius: 8, fontSize: 14 } }}>
      <ThemeSurface dark={dark} />
      <AntApp>
        <BrowserRouter basename={adminBase}>
          <AdminAuthProvider>
            <Routes>
              <Route path="/login" element={<AdminLoginPage />} />
              <Route path="/*" element={<RequireAdmin><Shell mode={mode} onModeChange={setMode} /></RequireAdmin>} />
            </Routes>
          </AdminAuthProvider>
        </BrowserRouter>
      </AntApp>
    </ConfigProvider>
  );
}
