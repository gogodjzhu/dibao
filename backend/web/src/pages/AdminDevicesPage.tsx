import { useEffect, useState } from 'react';
import { App as AntApp, Button, Card, Popconfirm, Space, Table, Tag, Typography } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { adminApi, AdminApiError } from '../admin-api';
import type { AdminDevice } from '../admin-api';

const { Text } = Typography;

export function AdminDevicesPage() {
  const { message } = AntApp.useApp();
  const [devices, setDevices] = useState<AdminDevice[]>([]);
  const [loading, setLoading] = useState(true);

  async function load() {
    setLoading(true);
    try {
      setDevices((await adminApi.devices()).devices);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载设备失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  const columns = [
    {
      title: '设备', dataIndex: 'name',
      render: (_: unknown, device: AdminDevice) => (
        <Space direction="vertical" size={0}>
          <Space><Text strong>{device.name || device.device_id}</Text>{device.online ? <Tag color="green">在线</Tag> : <Tag>离线</Tag>}</Space>
          <Text type="secondary" style={{ fontSize: 12 }}>{device.device_id} · {device.model}</Text>
        </Space>
      ),
    },
    { title: '用户', wrap: true, render: (_: unknown, device: AdminDevice) => device.user_email ? <Space direction="vertical" size={0}><Text>{device.user_name}</Text><Text type="secondary" style={{ fontSize: 12 }}>{device.user_email}</Text></Space> : <Tag color="orange">未绑定</Tag> },
    { title: '固件', dataIndex: 'firmware_version', width: 80 },
    { title: '最近在线', dataIndex: 'last_seen', width: 140, render: (v: string | null) => v ? dayjs(v).format('MM-DD HH:mm') : '—' },
    { title: '当前内容', dataIndex: 'current_title', ellipsis: true },
    {
      title: '操作', width: 100,
      render: (_: unknown, device: AdminDevice) => (
        <Popconfirm title="强制解绑？设备会立即失去访问权限。" onConfirm={async () => {
          try {
            await adminApi.unbindDevice(device.id);
            message.success('设备已解绑');
            await load();
          } catch (err) {
            message.error(err instanceof AdminApiError ? err.message : '解绑失败');
          }
        }}>
          <Button size="small" danger>解绑</Button>
        </Popconfirm>
      ),
    },
  ];

  return (
    <Card title="设备" extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}>
      <Table rowKey="id" size="small" loading={loading} dataSource={devices} columns={columns} scroll={{ x: 850 }} pagination={{ pageSize: 20 }} />
    </Card>
  );
}
