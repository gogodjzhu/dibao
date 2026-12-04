import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Form, Input, Typography } from 'antd';
import { LockOutlined, MailOutlined, ReadOutlined } from '@ant-design/icons';
import { Link, useLocation, useNavigate } from 'react-router-dom';
import { api, ApiError } from '../api';
import { useAuth } from '../auth';

const { Title, Text } = Typography;

export function LoginPage() {
  const { message } = AntApp.useApp();
  const { setAuth } = useAuth();
  const navigate = useNavigate();
  const location = useLocation();
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState('');
  const [registrationOpen, setRegistrationOpen] = useState(true);

  useEffect(() => {
    api.authConfig().then((cfg) => setRegistrationOpen(cfg.registration_open)).catch(() => undefined);
  }, []);

  async function submit(values: { email: string; password: string }) {
    setLoading(true);
    setError('');
    try {
      const payload = await api.login(values.email.trim(), values.password);
      setAuth(payload);
      message.success('登录成功');
      const from = (location.state as { from?: string } | null)?.from;
      navigate(from && from !== '/login' ? from : '/', { replace: true });
    } catch (err) {
      setError(err instanceof ApiError ? err.message : '登录失败，请稍后重试');
    } finally {
      setLoading(false);
    }
  }

  return (
    <div style={{ minHeight: '100vh', display: 'grid', placeItems: 'center', padding: 16 }}>
      <Card style={{ width: '100%', maxWidth: 420 }}>
        <div style={{ textAlign: 'center', marginBottom: 28 }}>
          <ReadOutlined style={{ fontSize: 36, color: '#1677ff' }} />
          <Title level={3} style={{ marginTop: 12, marginBottom: 4 }}>
            dibao
          </Title>
          <Text type="secondary">你的多租户 RSS 显示平台</Text>
        </div>
        {error && <Alert type="error" showIcon message={error} style={{ marginBottom: 16 }} />}
        <Form layout="vertical" onFinish={submit} requiredMark={false}>
          <Form.Item name="email" label="邮箱" rules={[{ required: true, type: 'email', message: '请输入邮箱' }]}>
            <Input prefix={<MailOutlined />} autoComplete="email" placeholder="you@example.com" size="large" />
          </Form.Item>
          <Form.Item name="password" label="密码" rules={[{ required: true, message: '请输入密码' }]}>
            <Input.Password prefix={<LockOutlined />} autoComplete="current-password" placeholder="密码" size="large" />
          </Form.Item>
          <Button type="primary" htmlType="submit" loading={loading} block size="large">
            登录
          </Button>
        </Form>
        {registrationOpen && (
          <div style={{ marginTop: 16, textAlign: 'center' }}>
            <Text type="secondary">还没有账号？</Text> <Link to="/register">使用邀请码注册</Link>
          </div>
        )}
      </Card>
    </div>
  );
}
