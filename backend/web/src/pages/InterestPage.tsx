import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Col, Form, Input, Row, Slider, Space, Statistic, Switch, Tag, Typography } from 'antd';
import { ReloadOutlined, ThunderboltOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { api, ApiError } from '../api';
import type { InterestView } from '../types';

const { Text, Paragraph } = Typography;

export function InterestPage() {
  const { message } = AntApp.useApp();
  const [data, setData] = useState<InterestView | null>(null);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState('');
  const [form] = Form.useForm<{ preferences: string; threshold: number }>();

  async function load() {
    setLoading(true);
    try {
      const view = await api.interest();
      setData(view);
      form.setFieldsValue({ preferences: view.preferences, threshold: view.threshold });
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : '加载兴趣配置失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  async function save() {
    const values = await form.validateFields();
    setSaving(true);
    try {
      const view = await api.updateInterest({ preferences: values.preferences, threshold: values.threshold });
      setData(view);
      message.success('兴趣配置已保存');
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '保存失败');
    } finally {
      setSaving(false);
    }
  }

  async function action(fn: () => Promise<unknown>, text: string) {
    try {
      await fn();
      message.success(text);
      await load();
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '操作失败');
    }
  }

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} closable onClose={() => setError('')} />}
      <Alert
        type={data?.configured ? 'info' : 'warning'}
        showIcon
        message={data?.configured ? `兴趣模型已配置：${data.model}` : '后端尚未配置兴趣模型 API Key'}
        description="兴趣评分按用户独立保存。改偏好会失效旧评分并自动重评；改阈值立即生效，不重新调用模型。订阅源需要单独开启「兴趣过滤」。"
      />
      <Row gutter={[12, 12]}>
        <Col xs={12} md={6}><Card><Statistic title="待评分" value={data?.status.pending ?? 0} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="评分中" value={data?.status.processing ?? 0} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="已成功" value={data?.status.succeeded ?? 0} /></Card></Col>
        <Col xs={12} md={6}><Card><Statistic title="失败" value={data?.status.failed ?? 0} valueStyle={{ color: (data?.status.failed ?? 0) > 0 ? '#cf1322' : undefined }} /></Card></Col>
      </Row>
      <Card
        title={<Space><ThunderboltOutlined />兴趣偏好</Space>}
        extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}
      >
        <Form form={form} layout="vertical">
          <Form.Item
            name="preferences"
            label="我关注什么"
            extra="最多 2000 字。示例：关注 AI 基础设施、编程语言、开源项目；不关注体育、娱乐八卦和加密货币。"
            rules={[{ max: 2000, message: '最多 2000 字' }]}
          >
            <Input.TextArea rows={5} maxLength={2000} showCount placeholder="描述你感兴趣和不感兴趣的主题" />
          </Form.Item>
          <Form.Item name="threshold" label={`推送阈值：${form.getFieldValue('threshold') ?? 3}`}>
            <Slider min={0} max={5} step={0.1} marks={{ 0: '全部', 3: '默认', 5: '严格' }} />
          </Form.Item>
          <Space wrap>
            <Button type="primary" loading={saving} onClick={() => void save()}>保存偏好</Button>
            <Button onClick={() => void action(() => api.rescoreInterest(), '已开始重新评分')}>重新评分全部</Button>
            <Button onClick={() => void action(() => api.retryInterest(), '已恢复失败任务')}>重试失败</Button>
            <Tag color={data?.status.paused ? 'red' : 'green'}>{data?.status.paused ? '服务暂停' : '服务正常'}</Tag>
          </Space>
        </Form>
      </Card>
      <Card title="评分服务状态">
        <Space direction="vertical" size={4}>
          <Text>模型：{data?.status.model || '—'}</Text>
          <Text>已开启过滤的订阅：{data?.filtered_feeds ?? 0}</Text>
          <Text>最近成功：{data?.status.last_success_at ? dayjs(data.status.last_success_at).format('YYYY-MM-DD HH:mm:ss') : '—'}</Text>
          {data?.status.last_error && <Paragraph type="danger" style={{ marginBottom: 0 }}>最近错误：{data.status.last_error}</Paragraph>}
        </Space>
      </Card>
    </Space>
  );
}
