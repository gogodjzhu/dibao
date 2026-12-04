import { useEffect, useState } from 'react';
import { App as AntApp, Button, Card, Input, Popconfirm, Space, Table, Tag, Typography } from 'antd';
import { ReloadOutlined, SearchOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { adminApi, AdminApiError } from '../admin-api';
import type { AdminUser } from '../admin-api';

const { Text } = Typography;

export function AdminUsersPage() {
  const { message, modal } = AntApp.useApp();
  const [users, setUsers] = useState<AdminUser[]>([]);
  const [loading, setLoading] = useState(true);
  const [query, setQuery] = useState('');

  async function load(q = query) {
    setLoading(true);
    try {
      setUsers((await adminApi.users(q)).users);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载用户失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(''); }, []);

  async function toggle(user: AdminUser) {
    try {
      await adminApi.updateUser(user.id, { status: user.status === 'active' ? 'disabled' : 'active' });
      message.success(user.status === 'active' ? '已停用' : '已启用');
      await load();
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '操作失败');
    }
  }

  async function resetPassword(user: AdminUser) {
    try {
      const result = await adminApi.updateUser(user.id, { password_reset: true });
      modal.success({
        title: '临时密码已生成',
        content: (
          <Space direction="vertical">
            <Text>请把临时密码安全地交给 {user.email}，并提醒用户登录后立即修改。</Text>
            <Text strong copyable style={{ fontSize: 18 }}>{result.temporary_password}</Text>
          </Space>
        ),
      });
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '重置失败');
    }
  }

  const columns = [
    { title: '用户', dataIndex: 'email', render: (email: string, user: AdminUser) => <Space direction="vertical" size={0}><Text strong>{user.display_name}</Text><Text type="secondary">{email}</Text></Space> },
    { title: '状态', dataIndex: 'status', width: 90, render: (status: string) => status === 'active' ? <Tag color="green">正常</Tag> : <Tag color="red">停用</Tag> },
    { title: '订阅', dataIndex: 'subscriptions', width: 70 },
    { title: '设备', dataIndex: 'devices', width: 70 },
    { title: '注册时间', dataIndex: 'created_at', width: 130, render: (v: string) => dayjs(v).format('YYYY-MM-DD') },
    { title: '最近登录', dataIndex: 'last_login_at', width: 140, render: (v: string | null) => v ? dayjs(v).format('MM-DD HH:mm') : '—' },
    {
      title: '操作', width: 180,
      render: (_: unknown, user: AdminUser) => (
        <Space>
          <Popconfirm title={user.status === 'active' ? '停用该用户？' : '恢复该用户？'} onConfirm={() => void toggle(user)}>
            <Button size="small">{user.status === 'active' ? '停用' : '启用'}</Button>
          </Popconfirm>
          <Popconfirm title="重置为随机临时密码？" onConfirm={() => void resetPassword(user)}>
            <Button size="small" danger>重置密码</Button>
          </Popconfirm>
        </Space>
      ),
    },
  ];

  return (
    <Card
      title="用户"
      extra={
        <Space>
          <Input.Search
            allowClear
            prefix={<SearchOutlined />}
            placeholder="搜索邮箱或昵称"
            onSearch={(value) => { setQuery(value); void load(value); }}
            style={{ width: 240 }}
          />
          <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
        </Space>
      }
    >
      <Table rowKey="id" size="small" loading={loading} dataSource={users} columns={columns} scroll={{ x: 800 }} pagination={{ pageSize: 20 }} />
    </Card>
  );
}
