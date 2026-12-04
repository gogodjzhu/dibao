import { useState } from 'react';
import { App as AntApp, Alert, Button, Card, Form, Input, Result, Space, Typography } from 'antd';
import { LinkOutlined } from '@ant-design/icons';
import { useNavigate, useSearchParams } from 'react-router-dom';
import { api, ApiError } from '../api';
import type { Device } from '../types';

const { Text, Paragraph } = Typography;

export function PairPage() {
  const { message } = AntApp.useApp();
  const [params] = useSearchParams();
  const navigate = useNavigate();
  const initialCode = (params.get('code') ?? '').toUpperCase();
  const [device, setDevice] = useState<Device | null>(null);
  const [loading, setLoading] = useState(false);
  const [form] = Form.useForm<{ code: string; name: string }>();

  async function claim(values: { code: string; name?: string }) {
    setLoading(true);
    try {
      const result = await api.claimDevice(values.code.trim(), values.name?.trim() ?? '');
      setDevice(result);
      message.success('设备绑定成功');
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '绑定失败');
    } finally {
      setLoading(false);
    }
  }

  return (
    <div style={{ minHeight: '100vh', display: 'grid', placeItems: 'center', padding: 16 }}>
      <Card style={{ width: '100%', maxWidth: 520 }}>
        {device ? (
          <Result
            status="success"
            title="设备绑定成功"
            subTitle={`${device.name || device.device_id} 已绑定到你的账号，设备会自动开始拉取内容。`}
            extra={[
              <Button type="primary" key="devices" onClick={() => navigate('/devices')}>查看设备</Button>,
              <Button key="home" onClick={() => navigate('/')}>返回首页</Button>,
            ]}
          />
        ) : (
          <>
            <div style={{ textAlign: 'center', marginBottom: 20 }}>
              <LinkOutlined style={{ fontSize: 34, color: '#1677ff' }} />
              <Typography.Title level={3} style={{ marginTop: 10, marginBottom: 4 }}>绑定 dibao 设备</Typography.Title>
              <Paragraph type="secondary" style={{ marginBottom: 0 }}>
                设备屏幕会显示 6 位配对码。确认手机已连回正常 WiFi，再在这里完成绑定。
              </Paragraph>
            </div>
            <Form
              form={form}
              layout="vertical"
              initialValues={{ code: initialCode }}
              onFinish={claim}
            >
              <Form.Item name="code" label="配对码" rules={[{ required: true, len: 6, message: '请输入 6 位配对码' }]}>
                <Input size="large" maxLength={6} placeholder="6 位数字" style={{ letterSpacing: 8, fontSize: 22 }} />
              </Form.Item>
              <Form.Item name="name" label="设备名称（可选）">
                <Input size="large" maxLength={32} placeholder="例如：书桌屏" />
              </Form.Item>
              <Space direction="vertical" style={{ width: '100%' }}>
                <Button type="primary" htmlType="submit" block size="large" loading={loading}>绑定设备</Button>
                <Button block onClick={() => navigate('/devices')}>返回设备列表</Button>
              </Space>
            </Form>
            <Alert
              style={{ marginTop: 20 }}
              type="info"
              showIcon
              message="没有配对码？"
              description="在设备配网页的「绑定」页可以查看和刷新配对码；配对码 10 分钟内有效。"
            />
          </>
        )}
      </Card>
    </div>
  );
}
