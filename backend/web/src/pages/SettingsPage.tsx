import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Form, Input, Space, Switch, Typography } from 'antd';
import { LockOutlined } from '@ant-design/icons';
import { api, ApiError } from '../api';
import { useAuth } from '../auth';

const { Text } = Typography;

export function SettingsPage() {
  const { message } = AntApp.useApp();
  const { user } = useAuth();
  const [translation, setTranslation] = useState(true);
  const [globalTranslation, setGlobalTranslation] = useState(false);
  const [saving, setSaving] = useState(false);
  const [error, setError] = useState('');
  const [form] = Form.useForm<{ current_password: string; new_password: string; confirm_password: string }>();

  useEffect(() => {
    api.settings().then((value) => {
      setTranslation(value.translation_display);
      setGlobalTranslation(value.translation_enabled);
    }).catch(() => undefined);
  }, []);

  async function toggle(value: boolean) {
    setSaving(true);
    try {
      const next = await api.updateSettings(value);
      setTranslation(next.translation_display);
      setGlobalTranslation(next.translation_enabled);
      message.success('显示偏好已保存');
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '保存失败');
    } finally {
      setSaving(false);
    }
  }

  async function changePassword(values: { current_password: string; new_password: string; confirm_password: string }) {
    setError('');
    try {
      await api.changePassword(values.current_password, values.new_password);
      form.resetFields();
      message.success('密码已更新');
    } catch (err) {
      setError(err instanceof ApiError ? err.message : '修改密码失败');
    }
  }

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card title="账号">
        <Space direction="vertical" size={2}>
          <Text strong>{user?.display_name}</Text>
          <Text type="secondary">{user?.email}</Text>
        </Space>
      </Card>
      <Card title="内容显示">
        <Space direction="vertical" size={8}>
          <Space>
            <Switch checked={translation} loading={saving} onChange={(value) => void toggle(value)} />
            <Text>优先显示中文译文</Text>
          </Space>
          <Text type="secondary" style={{ fontSize: 12 }}>
            后台翻译开关：{globalTranslation ? '已开启' : '已关闭'}。关闭后台翻译后，设备与管理页都会显示原标题。
          </Text>
        </Space>
      </Card>
      <Card title="修改密码">
        {error && <Alert type="error" showIcon message={error} style={{ marginBottom: 12 }} closable onClose={() => setError('')} />}
        <Form form={form} layout="vertical" onFinish={changePassword}>
          <Form.Item name="current_password" label="当前密码" rules={[{ required: true, message: '请输入当前密码' }]}>
            <Input.Password prefix={<LockOutlined />} autoComplete="current-password" />
          </Form.Item>
          <Form.Item name="new_password" label="新密码" rules={[{ required: true, min: 8, message: '至少 8 位' }]}>
            <Input.Password prefix={<LockOutlined />} autoComplete="new-password" />
          </Form.Item>
          <Form.Item
            name="confirm_password"
            label="确认新密码"
            dependencies={['new_password']}
            rules={[
              { required: true, message: '请再次输入新密码' },
              ({ getFieldValue }) => ({
                validator(_, value) {
                  if (!value || getFieldValue('new_password') === value) return Promise.resolve();
                  return Promise.reject(new Error('两次输入的新密码不一致'));
                },
              }),
            ]}
          >
            <Input.Password prefix={<LockOutlined />} autoComplete="new-password" />
          </Form.Item>
          <Button type="primary" htmlType="submit">更新密码</Button>
        </Form>
      </Card>
    </Space>
  );
}
