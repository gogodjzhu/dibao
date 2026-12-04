import { useEffect, useState } from 'react';
import { App as AntApp, Button, Card, Table, Tag } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { adminApi, AdminApiError } from '../admin-api';
import type { AuditLog } from '../admin-api';

export function AdminAuditPage() {
  const { message } = AntApp.useApp();
  const [logs, setLogs] = useState<AuditLog[]>([]);
  const [loading, setLoading] = useState(true);

  async function load() {
    setLoading(true);
    try {
      setLogs((await adminApi.audit()).logs);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载审计日志失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  const columns = [
    { title: '时间', dataIndex: 'created_at', width: 160, render: (v: string) => dayjs(v).format('YYYY-MM-DD HH:mm:ss') },
    { title: '管理员', dataIndex: 'admin', width: 100 },
    { title: '动作', dataIndex: 'action', width: 150, render: (v: string) => <Tag>{v}</Tag> },
    { title: '对象', dataIndex: 'target', width: 180 },
    { title: '来源 IP', dataIndex: 'ip', width: 130 },
    { title: '详情', dataIndex: 'detail', ellipsis: true },
  ];

  return (
    <Card title="审计日志" extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}>
      <Table rowKey="id" size="small" loading={loading} dataSource={logs} columns={columns} scroll={{ x: 800 }} pagination={{ pageSize: 20 }} />
    </Card>
  );
}
