import { useState } from 'react';
import { App as AntApp, Alert, Button, Card, Result, Space, Spin, Tag, Typography } from 'antd';
import { CheckCircleFilled, LinkOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { useNavigate, useSearchParams } from 'react-router-dom';
import { api, ApiError } from '../api';
import { useAuth } from '../auth';
import type { Device } from '../types';

const { Text, Paragraph } = Typography;

export function PairPage() {
  const { message } = AntApp.useApp();
  const { user } = useAuth();
  const [params] = useSearchParams();
  const navigate = useNavigate();
  const code = (params.get('code') ?? '').trim().toUpperCase();
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState('');
  const [device, setDevice] = useState<Device | null>(null);

  async function confirm() {
    if (!/^\d{6}$/.test(code)) {
      setError('配对码应为 6 位数字');
      return;
    }
    setLoading(true);
    setError('');
    try {
      const result = await api.claimDevice(code, '');
      setDevice(result);
      message.success('设备绑定成功');
    } catch (err) {
      setError(err instanceof ApiError ? err.message : '绑定失败，请稍后重试');
    } finally {
      setLoading(false);
    }
  }

  if (device) {
    return (
      <div className="pair-shell">
        <Card className="pair-card">
          <Result
            status="success"
            title="绑定成功"
            subTitle={`${device.name || device.device_id} 已加入你的账号，设备会自动开始拉取内容。`}
            extra={[
              <Button type="primary" key="devices" onClick={() => navigate('/devices')}>查看设备</Button>,
              <Button key="home" onClick={() => navigate('/')}>返回首页</Button>,
            ]}
          />
        </Card>
      </div>
    );
  }

  return (
    <div className="pair-shell">
      <Card className="pair-card">
        <div className="pair-mark"><SafetyCertificateOutlined /></div>
        <Paragraph type="secondary" className="pair-kicker">dibao</Paragraph>
        <Typography.Title level={3} className="pair-title">绑定这台设备？</Typography.Title>
        <Paragraph type="secondary" className="pair-lede">
          确认后，设备内容会显示在你的账号下。
        </Paragraph>

        <div className="pair-device">
          <div className="pair-device-icon"><LinkOutlined /></div>
          <div>
            <Text strong>ESP32-S3 显示设备</Text>
            <div className="pair-device-sub">配对码 {code || '—'}</div>
          </div>
          <Tag color="orange">待绑定</Tag>
        </div>

        <div className="pair-bound-user">
          已登录 <Text strong>{user?.email}</Text>
        </div>

        {error && <Alert type="error" showIcon message={error} style={{ marginTop: 16 }} />}

        {loading ? (
          <div className="pair-loading"><Spin /><Text type="secondary">正在绑定设备…</Text></div>
        ) : (
          <Space direction="vertical" size={10} style={{ width: '100%', marginTop: 18 }}>
            <Button type="primary" size="large" block onClick={() => void confirm()}>
              确认绑定
            </Button>
            <Button size="large" block onClick={() => navigate('/devices')}>
              取消
            </Button>
          </Space>
        )}

        <div className="pair-footnote">
          <CheckCircleFilled style={{ color: '#52c41a' }} /> 配对码由设备屏幕显示，10 分钟内有效
        </div>
      </Card>
    </div>
  );
}
