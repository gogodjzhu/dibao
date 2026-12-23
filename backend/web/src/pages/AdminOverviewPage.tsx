import { useEffect, useState } from 'react';
import { Alert, Button, Card, Col, Row, Skeleton, Space, Statistic, Table, Tag, Typography } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import { Bar, BarChart, CartesianGrid, ResponsiveContainer, Tooltip, XAxis, YAxis } from 'recharts';
import dayjs from 'dayjs';
import { adminApi } from '../admin-api';
import type { AdminOverview, ProxyStatus } from '../admin-api';

const { Text } = Typography;

export function AdminOverviewPage() {
  const [data, setData] = useState<AdminOverview | null>(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');

  async function load() {
    setLoading(true);
    try {
      setData(await adminApi.overview());
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : '加载失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  if (loading && !data) return <Skeleton active paragraph={{ rows: 10 }} />;
  if (!data) return <Alert type="error" showIcon message={error || '无法加载管理概览'} />;

  const proxyColumns = [
    { title: '节点', dataIndex: 'id' },
    { title: '状态', dataIndex: 'online', render: (online: boolean) => online ? <Tag color="green">在线</Tag> : <Tag>离线</Tag> },
    { title: '并发', render: (_: unknown, p: ProxyStatus) => `${p.running} / ${p.capacity}` },
    { title: '最近心跳', dataIndex: 'last_seen', render: (v: string) => v ? dayjs(v).format('MM-DD HH:mm:ss') : '—' },
  ];

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} closable onClose={() => setError('')} />}
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
        <Space>
          <Text type="secondary">版本 {data.build.version} · {data.build.revision}</Text>
          <Text type="secondary">存储 {formatBytes(data.storage_bytes)}</Text>
        </Space>
        <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
      </div>
      <Row gutter={[12, 12]}>
        <Col xs={12} md={6}><Card><Statistic title="用户" value={data.counts.users} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="在线设备" value={data.counts.devices_online} suffix={`/ ${data.counts.devices}`} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="共享源" value={data.counts.sources_active} suffix={`/ ${data.counts.sources}`} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="订阅关系" value={data.counts.subscriptions} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="条目" value={data.counts.items} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="今日新增" value={data.counts.items_today} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="评价" value={data.counts.reactions} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="NFC 打开" value={data.counts.nfc_opens} /></Card></Col>
      </Row>
      <Row gutter={[16, 16]}>
        <Col xs={24} lg={16}>
          <Card title="近 14 天条目入库">
            <ResponsiveContainer width="100%" height={260}>
              <BarChart data={data.items_by_day}>
                <CartesianGrid strokeDasharray="3 3" opacity={0.3} />
                <XAxis dataKey="day" fontSize={12} />
                <YAxis allowDecimals={false} fontSize={12} />
                <Tooltip />
                <Bar dataKey="count" name="条目" fill="#1677ff" radius={[4, 4, 0, 0]} />
              </BarChart>
            </ResponsiveContainer>
          </Card>
        </Col>
        <Col xs={24} lg={8}>
          <Card title="后台队列">
            <Space direction="vertical" size={8} style={{ width: '100%' }}>
              <Space wrap><Text>翻译：</Text><Tag color={data.translation.enabled ? 'green' : 'default'}>{data.translation.enabled ? '开启' : '关闭'}</Tag><Text type="secondary">待 {data.translation.pending} · 失败 {data.translation.failed}</Text></Space>
              <Space wrap><Text>兴趣：</Text><Tag color={data.interest.paused ? 'red' : data.interest.configured ? 'green' : 'default'}>{data.interest.paused ? '暂停' : data.interest.configured ? '正常' : '未配置'}</Tag><Text type="secondary">待 {data.interest.pending} · 失败 {data.interest.failed}</Text></Space>
              <Text type="secondary">模型：{data.interest.model || data.settings.interest_model || '—'}</Text>
              {data.translation.last_error && <Text type="danger">翻译错误：{data.translation.last_error}</Text>}
              {data.interest.last_error && <Text type="danger">兴趣错误：{data.interest.last_error}</Text>}
            </Space>
          </Card>
        </Col>
      </Row>
      <Card title="采集代理">
        <Table rowKey="id" size="small" dataSource={data.proxies} columns={proxyColumns} pagination={false} locale={{ emptyText: '没有在线代理，采集会等待' }} />
      </Card>
    </Space>
  );
}

function formatBytes(bytes: number): string {
  if (!bytes) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB'];
  let value = bytes;
  let index = 0;
  while (value >= 1024 && index < units.length - 1) {
    value /= 1024;
    index++;
  }
  return `${value.toFixed(1)} ${units[index]}`;
}
