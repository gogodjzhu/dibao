import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Col, Divider, Form, Input, InputNumber, Row, Slider, Space, Switch, Tag, Typography } from 'antd';
import { MinusCircleOutlined, PlusOutlined, ReloadOutlined, SaveOutlined } from '@ant-design/icons';
import { adminApi, AdminApiError } from '../admin-api';
import type { AdminConfig } from '../admin-api';

const { Text } = Typography;

export function AdminConfigPage() {
  const { message } = AntApp.useApp();
  const [config, setConfig] = useState<AdminConfig | null>(null);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [form] = Form.useForm();

  async function load() {
    setLoading(true);
    try {
      const value = await adminApi.config();
      setConfig(value);
      form.setFieldsValue(value);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载配置失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  async function save() {
    const values = await form.validateFields();
    setSaving(true);
    try {
      const next = await adminApi.updateConfig(values);
      setConfig(next);
      form.setFieldsValue(next);
      message.success('全局配置已保存');
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '保存失败');
    } finally {
      setSaving(false);
    }
  }

  return (
    <Space direction="vertical" size={16} style={{ width: '100%', maxWidth: 900 }}>
      <Alert
        type="info"
        showIcon
        message="运行期配置"
        description="翻译开关、注册策略、抓取周期、保留时长与兴趣模型保存后立即写入数据库。行情源修改需要重启 server 后生效；兴趣模型修改会让旧评分策略失效并在后台重评。"
      />
      <Card
        title="全局配置"
        extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}
        loading={loading}
      >
        <Form form={form} layout="vertical">
          <Row gutter={16}>
            <Col xs={24} md={8}>
              <Form.Item name="translation_enabled" label="标题翻译" valuePropName="checked">
                <Switch />
              </Form.Item>
            </Col>
            <Col xs={24} md={8}>
              <Form.Item name="registration_open" label="开放注册" valuePropName="checked">
                <Switch />
              </Form.Item>
            </Col>
            <Col xs={24} md={8}>
              <Form.Item name="invite_required" label="必须邀请码" valuePropName="checked">
                <Switch />
              </Form.Item>
            </Col>
            <Col xs={24} md={8}>
              <Form.Item name="fetch_interval_minutes" label="抓取周期（分钟）" rules={[{ required: true }]}>
                <InputNumber min={1} max={10080} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={24} md={8}>
              <Form.Item name="max_age_hours" label="条目保留时长（小时）" rules={[{ required: true }]}>
                <InputNumber min={1} max={87600} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={24} md={8}>
              <Form.Item name="default_interest_threshold" label="新用户默认兴趣阈值">
                <InputNumber min={0} max={5} step={0.1} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={24} md={12}>
              <Form.Item name="interest_model" label="兴趣模型" extra="OpenRouter Decisions 模型；API Key 只在 config.yaml 中配置">
                <Input placeholder="~typesafe/jev-latest" />
              </Form.Item>
            </Col>
            <Col xs={24} md={12}>
              <Form.Item label="兴趣服务状态">
                <Space>
                  <Tag color={config?.interest_configured ? 'green' : 'default'}>{config?.interest_configured ? '已配置' : '未配置'}</Tag>
                  <Tag color={config?.api_key_configured ? 'green' : 'default'}>API Key {config?.api_key_configured ? '已设置' : '未设置'}</Tag>
                </Space>
              </Form.Item>
            </Col>
          </Row>

          <Divider orientation="left">行情</Divider>
          <Row gutter={16}>
            <Col xs={24} md={8}>
              <Form.Item name="stocks_enabled" label="启用行情条" valuePropName="checked"><Switch /></Form.Item>
            </Col>
            <Col xs={24} md={8}>
              <Form.Item name="stocks_refresh_seconds" label="刷新间隔（秒）">
                <InputNumber min={5} max={3600} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
          </Row>
          <Form.List name="stocks">
            {(fields, { add, remove }) => (
              <Space direction="vertical" style={{ width: '100%' }}>
                {fields.map((field) => (
                  <Space key={field.key} align="baseline" wrap>
                    <Form.Item name={[field.name, 'code']} rules={[{ required: true, message: '编号' }]} style={{ marginBottom: 8 }}>
                      <Input placeholder="sh000001" style={{ width: 160 }} />
                    </Form.Item>
                    <Form.Item name={[field.name, 'name']} style={{ marginBottom: 8 }}>
                      <Input placeholder="显示名（可选）" style={{ width: 180 }} />
                    </Form.Item>
                    <MinusCircleOutlined onClick={() => remove(field.name)} />
                  </Space>
                ))}
                <Button type="dashed" icon={<PlusOutlined />} onClick={() => add({ code: '', name: '' })}>添加行情</Button>
              </Space>
            )}
          </Form.List>

          <Divider />
          <Space>
            <Button type="primary" icon={<SaveOutlined />} loading={saving} onClick={() => void save()}>保存配置</Button>
            <Text type="secondary">行情修改重启后生效</Text>
          </Space>
        </Form>
      </Card>
    </Space>
  );
}
