import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Form, Input, Typography } from 'antd';
import { ReadOutlined } from '@ant-design/icons';
import { Link, useNavigate } from 'react-router-dom';
import { api, ApiError } from '../api';
import { useAuth } from '../auth';

const { Title, Text } = Typography;

export function RegisterPage() {
  const { message } = AntApp.useApp();
  const { setAuth } = useAuth();
  const navigate = useNavigate();
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState('');
  const [cfg, setCfg] = useState({ registration_open: true, invite_required: true });

  useEffect(() => {
    api.authConfig().then(setCfg).catch(() => undefined);
  }, []);

  async function submit(values: { invite_code?: string; email: string; password: string; display_name: string }) {
    setLoading(true);
    setError('');
    try {
      const payload = await api.register({
        invite_code: values.invite_code ?? '',
        email: values.email.trim(),
        password: values.password,
        display_name: values.display_name.trim(),
      });
      setAuth(payload);
      message.success('注册成功');
      navigate('/', { replace: true });
    } catch (err) {
      setError(err instanceof ApiError ? err.message : '注册失败，请稍后重试');
    } finally {
      setLoading(false);
    }
  }

  return (
    <div style={{ minHeight: '100vh', display: 'grid', placeItems: 'center', padding: 16 }}>
      <Card style={{ width: '100%', maxWidth: 460 }}>
        <div style={{ textAlign: 'center', marginBottom: 24 }}>
          <ReadOutlined style={{ fontSize: 36, color: '#1677ff' }} />
          <Title level={3} style={{ marginTop: 12, marginBottom: 4 }}>
            创建账号
          </Title>
          <Text type="secondary">注册需要管理员发放的邀请码</Text>
        </div>
        {!cfg.registration_open && <Alert type="warning" showIcon message="当前未开放注册" style={{ marginBottom: 16 }} />}
        {error && <Alert type="error" showIcon message={error} style={{ marginBottom: 16 }} />}
        <Form layout="vertical" onFinish={submit} requiredMark={false}>
          {cfg.invite_required && (
            <Form.Item name="invite_code" label="邀请码" rules={[{ required: true, message: '请输入邀请码' }]}>
              <Input placeholder="例如 GBFTCYZS" size="large" style={{ textTransform: 'uppercase' }} />
            </Form.Item>
          )}
          <Form.Item name="display_name" label="昵称" rules={[{ required: true, message: '请输入昵称' }]}>
            <Input placeholder="显示在设备和管理页" size="large" maxLength={32} />
          </Form.Item>
          <Form.Item name="email" label="邮箱" rules={[{ required: true, type: 'email', message: '请输入邮箱' }]}>
            <Input autoComplete="email" placeholder="you@example.com" size="large" />
          </Form.Item>
          <Form.Item name="password" label="密码" rules={[{ required: true, min: 8, message: '密码至少 8 位' }]}>
            <Input.Password autoComplete="new-password" placeholder="至少 8 位" size="large" />
          </Form.Item>
          <Button type="primary" htmlType="submit" loading={loading} block size="large" disabled={!cfg.registration_open}>
            注册
          </Button>
        </Form>
        <div style={{ marginTop: 16, textAlign: 'center' }}>
          <Text type="secondary">已有账号？</Text> <Link to="/login">返回登录</Link>
        </div>
      </Card>
    </div>
  );
}
