import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Col, Empty, List, Row, Skeleton, Space, Statistic, Tag, Tooltip, Typography } from 'antd';
import { CopyOutlined, EyeOutlined, ReloadOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { api } from '../api';
import type { Overview } from '../types';

const { Text } = Typography;

function healthTag(feed: Overview['feeds'][number]) {
  if (!feed.enabled) return <Tag>已停用</Tag>;
  if (feed.fetch_state === 'failed') return <Tag color="red">采集失败</Tag>;
  if (feed.fetch_state === 'waiting') return <Tag color="orange">等待代理</Tag>;
  return <Tag color="green">正常</Tag>;
}

export function OverviewPage() {
  const { message } = AntApp.useApp();
  const [data, setData] = useState<Overview | null>(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');

  async function load() {
    setLoading(true);
    try {
      setData(await api.overview());
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : '加载失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    void load();
  }, []);

  async function copy(value: string) {
    try {
      await navigator.clipboard.writeText(value);
      message.success('已复制 NFC 链接');
    } catch {
      message.warning('复制失败，请手动选择文本');
    }
  }

  if (loading && !data) return <Skeleton active paragraph={{ rows: 8 }} />;

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} closable onClose={() => setError('')} />}
      <div style={{ display: 'flex', justifyContent: 'flex-end' }}>
        <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
      </div>
      <Row gutter={[12, 12]}>
        <Col xs={12} md={8} xl={4}><Card><Statistic title="订阅源" value={data?.counts.subscriptions ?? 0} /></Card></Col>
        <Col xs={12} md={8} xl={4}><Card><Statistic title="在线设备" value={data?.counts.devices_online ?? 0} suffix={`/ ${data?.counts.devices ?? 0}`} /></Card></Col>
        <Col xs={12} md={8} xl={4}><Card><Statistic title="今日新内容" value={data?.counts.items_today ?? 0} /></Card></Col>
        <Col xs={12} md={8} xl={4}><Card><Statistic title="评分" value={data?.counts.ratings ?? 0} /></Card></Col>
        <Col xs={12} md={8} xl={4}><Card><Statistic title="NFC 打开" value={data?.counts.nfc_opens ?? 0} /></Card></Col>
      </Row>

      <Row gutter={[16, 16]}>
        <Col xs={24} lg={12}>
          <Card title="订阅概览" extra={<Text type="secondary">{data?.feeds.length ?? 0} 个</Text>}>
            {data?.feeds.length ? (
              <List
                dataSource={data.feeds}
                renderItem={(feed) => (
                  <List.Item>
                    <List.Item.Meta
                      title={<Space size={6}>{healthTag(feed)}<Text strong>{feed.name}</Text></Space>}
                      description={<Text type="secondary" ellipsis style={{ maxWidth: 360 }}>{feed.url}</Text>}
                    />
                    <Text type="secondary">{feed.item_count} 条</Text>
                  </List.Item>
                )}
              />
            ) : <Empty description="还没有订阅，去「订阅」页添加第一个 RSS" />}
          </Card>
        </Col>
        <Col xs={24} lg={12}>
          <Card title="设备" extra={<Text type="secondary">{data?.devices.length ?? 0} 台</Text>}>
            {data?.devices.length ? (
              <List
                dataSource={data.devices}
                renderItem={(device) => (
                  <List.Item
                    actions={[
                      <Tooltip key="preview" title="预览 NFC 链接">
                        <Button
                          type="text"
                          size="small"
                          icon={<EyeOutlined />}
                          onClick={() => window.open(device.nfc_url, '_blank', 'noopener,noreferrer')}
                        />
                      </Tooltip>,
                      <Tooltip key="copy" title="复制 NFC 链接">
                        <Button type="text" size="small" icon={<CopyOutlined />} onClick={() => void copy(device.nfc_url)} />
                      </Tooltip>,
                    ]}
                  >
                    <List.Item.Meta
                      title={<Space size={6}>{device.online ? <Tag color="green">在线</Tag> : <Tag>离线</Tag>}<Text strong>{device.name || device.device_id}</Text></Space>}
                      description={
                        <Space direction="vertical" size={0}>
                          <Text>{device.current_title || '还没有展示内容'}</Text>
                          <Text type="secondary" style={{ fontSize: 12 }}>
                            {device.last_seen ? dayjs(device.last_seen).format('MM-DD HH:mm') : '从未连接'}
                          </Text>
                        </Space>
                      }
                    />
                  </List.Item>
                )}
              />
            ) : <Empty description="还没有绑定设备，去「设备」页输入配对码" />}
          </Card>
        </Col>
      </Row>

      <Card title="最近内容">
        {data?.recent.length ? (
          <List
            dataSource={data.recent}
            renderItem={(item) => (
              <List.Item>
                <List.Item.Meta
                  title={item.title}
                  description={<Space size={8}><Tag>{item.source}</Tag><Text type="secondary">{dayjs(item.published_at || item.created_at).format('MM-DD HH:mm')}</Text></Space>}
                />
              </List.Item>
            )}
          />
        ) : <Empty description="等待采集代理抓取第一条内容" />}
      </Card>
    </Space>
  );
}
