import { useEffect, useState } from 'react';
import { App as AntApp, Button, Card, Space, Table, Tag } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { adminApi, AdminApiError } from '../admin-api';
import type { ProxyStatus } from '../admin-api';

export function AdminProxiesPage() {
  const { message } = AntApp.useApp();
  const [proxies, setProxies] = useState<ProxyStatus[]>([]);
  const [loading, setLoading] = useState(true);

  async function load() {
    setLoading(true);
    try {
      setProxies((await adminApi.proxies()).proxies);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载代理失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  const columns = [
    { title: '节点', dataIndex: 'id' },
    { title: '状态', dataIndex: 'online', render: (online: boolean) => online ? <Tag color="green">在线</Tag> : <Tag>离线</Tag> },
    { title: '运行中', dataIndex: 'running', width: 90 },
    { title: '并发上限', dataIndex: 'capacity', width: 90 },
    { title: '最近心跳', dataIndex: 'last_seen', render: (v: string) => v ? dayjs(v).format('YYYY-MM-DD HH:mm:ss') : '—' },
  ];

  return (
    <Card title="采集代理" extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}>
      <Table rowKey="id" size="small" loading={loading} dataSource={proxies} columns={columns} pagination={false} locale={{ emptyText: '没有已配置或在线代理' }} />
    </Card>
  );
}
